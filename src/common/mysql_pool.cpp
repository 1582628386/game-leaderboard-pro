#include "mysql_pool.h"

#include <stdexcept>

namespace game
{
namespace
{
// 整个进程只调用一次 mysql_library_init。
std::once_flag gMysqlLibraryOnce;

// 初始化 MySQL 客户端库。
void EnsureMysqlLibraryInitialized()
{
    // call_once 保证多线程下也只执行一次。
    std::call_once(gMysqlLibraryOnce, [] {
        // 0 表示自动初始化，返回非 0 表示失败。
        if (mysql_library_init(0, nullptr, nullptr) != 0)
            throw std::runtime_error("mysql_library_init failed");
    });
}
} // namespace

// 构造函数：建好连接池。
MysqlPool::MysqlPool(const std::string &host, int port, const std::string &user,
                     const std::string &password, const std::string &database,
                     int poolSize)
    : host_(host), port_(port), user_(user), password_(password),
      database_(database)
{
    // 先初始化客户端库。
    EnsureMysqlLibraryInitialized();
    // 池大小必须大于 0。
    if (poolSize <= 0)
        throw std::runtime_error("mysql pool size must be > 0");
    // 逐条创建连接。
    for (int i = 0; i < poolSize; ++i)
    {
        // Create() 失败会抛异常。
        MYSQL *conn = Create();
        // 记录到 all_，析构时统一关闭。
        all_.push_back(conn);
        // 放进空闲队列。
        free_.push(conn);
    }
}

// 析构函数。
MysqlPool::~MysqlPool()
{
    // 逐条关闭连接。
    for (MYSQL *conn : all_)
    {
        // 跳过可能存在的空指针。
        if (conn != nullptr)
            mysql_close(conn);
    }
}

// 创建一条 MySQL 连接。
MYSQL *MysqlPool::Create()
{
    // mysql_init 分配并初始化一个 MYSQL 对象。
    MYSQL *conn = mysql_init(nullptr);
    // 分配失败。
    if (conn == nullptr)
        throw std::runtime_error("mysql_init failed");

    // 设置连接使用的字符集。
    mysql_options(conn, MYSQL_SET_CHARSET_NAME, "utf8mb4");

    // 真正建立连接。
    if (mysql_real_connect(conn, host_.c_str(), user_.c_str(), password_.c_str(),
                           database_.c_str(), port_, nullptr, 0) == nullptr)
    {
        // 保存错误信息。
        const std::string error = mysql_error(conn);
        // 关闭失败的连接。
        mysql_close(conn);
        // 抛出错误。
        throw std::runtime_error("mysql connect failed: " + error);
    }

    // 连接成功后再次指定字符集，确保会话字符集正确。
    mysql_set_character_set(conn, "utf8mb4");
    // 返回连接。
    return conn;
}

// 借一条连接。
MysqlPool::Lease MysqlPool::Acquire()
{
    // MySQL C API 要求使用连接的线程先调用 mysql_thread_init。
    // thread_local 保证每个线程只初始化一次。
    static thread_local bool threadInitialized = false;
    if (!threadInitialized)
    {
        mysql_thread_init();
        threadInitialized = true;
    }

    // 等待空闲连接。
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait(lock, [this] { return !free_.empty(); });
    MYSQL *conn = free_.front();
    free_.pop();

    // 空连接或 ping 失败，说明连接不可用，需要重建。
    if (conn == nullptr || mysql_ping(conn) != 0)
    {
        // 关闭旧连接。
        if (conn != nullptr)
            mysql_close(conn);

        // 尝试重建；失败时把位置补一个空指针并抛出异常，避免池容量缩小。
        try
        {
            conn = Create();
        }
        catch (...)
        {
            // 归还一个占位空指针，保持队列数量不变。
            free_.push(nullptr);
            // 唤醒其他等待者。
            cv_.notify_one();
            // 释放锁后再抛异常。
            lock.unlock();
            throw;
        }
    }

    // 返回借约对象。
    return Lease(this, conn);
}

// 归还连接。
void MysqlPool::Release(MYSQL *conn)
{
    // 先检查连接是否还活着。
    if (conn != nullptr && mysql_ping(conn) != 0)
    {
        // 连接断了，关闭后尝试重建。
        mysql_close(conn);
        try
        {
            conn = Create();
        }
        catch (...)
        {
            // 重建失败就放空指针，下次 Acquire 会再尝试。
            conn = nullptr;
        }
    }

    // 加锁放回队列。
    std::lock_guard<std::mutex> lock(mutex_);
    free_.push(conn);
    // 唤醒一个等待线程。
    cv_.notify_one();
}

// 执行非查询 SQL。
bool MysqlPool::Lease::Execute(const std::string &sql) const
{
    // mysql_query 返回 0 表示执行成功。
    return mysql_query(conn_, sql.c_str()) == 0;
}

// 执行查询 SQL。
bool MysqlPool::Lease::Query(const std::string &sql,
                             std::vector<std::vector<std::string>> &rows) const
{
    // 清空调用方传入的结果容器。
    rows.clear();
    // 执行 SQL。
    if (mysql_query(conn_, sql.c_str()) != 0)
        return false;

    // 取回结果集。
    MYSQL_RES *result = mysql_store_result(conn_);
    // 结果集为空可能是查询失败，也可能确实没有结果。
    if (result == nullptr)
        return mysql_field_count(conn_) == 0;

    // 获取列数。
    const unsigned int columns = mysql_num_fields(result);
    // 逐行读取。
    MYSQL_ROW row;
    while ((row = mysql_fetch_row(result)) != nullptr)
    {
        // 当前行转换成字符串数组。
        std::vector<std::string> values;
        values.reserve(columns);
        // 遍历每一列。
        for (unsigned int i = 0; i < columns; ++i)
        {
            // NULL 字段用空字符串表示。
            values.emplace_back(row[i] == nullptr ? "" : row[i]);
        }
        // 保存这一行。
        rows.push_back(std::move(values));
    }

    // 释放结果集。
    mysql_free_result(result);
    // 读取成功。
    return true;
}

// 转义字符串。
std::string MysqlPool::Lease::Escape(const std::string &text) const
{
    // 最坏情况下每个字符都要转义，缓冲区需要 2 倍长度 + 1 个结束符。
    std::vector<char> buffer(text.size() * 2 + 1);
    // mysql_real_escape_string 返回转义后的长度。
    const unsigned long length = mysql_real_escape_string(
        conn_, buffer.data(), text.c_str(), static_cast<unsigned long>(text.size()));
    // 用长度构造返回字符串。
    return std::string(buffer.data(), length);
}

// Lease 析构：归还连接。
MysqlPool::Lease::~Lease()
{
    // 把连接还给池。
    pool_->Release(conn_);
}
} // namespace game
