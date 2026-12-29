#pragma once

#include <condition_variable>
#include <mutex>
#include <queue>
#include <string>
#include <vector>

#include <mysql/mysql.h>

// ============================================================================
// MySQL 连接池。
//
// 每个连接都是独立的 MYSQL*，同一时刻只会被一个线程借走；
// 业务代码通过 Lease 的 Execute()/Query()/Escape() 使用它。
// ============================================================================

namespace game
{
class MysqlPool
{
public:
    // 构造函数：建立 poolSize 条 MySQL 连接。
    // 连接失败会抛 std::runtime_error。
    MysqlPool(const std::string &host, int port, const std::string &user,
              const std::string &password, const std::string &database,
              int poolSize);

    // 析构函数：关闭所有连接。
    ~MysqlPool();

    // 借约对象：自动归还连接。
    class Lease
    {
    public:
        // 保存所属连接池和底层 MYSQL 句柄。
        Lease(MysqlPool *pool, MYSQL *conn) : pool_(pool), conn_(conn) {}

        // 析构时归还连接。
        ~Lease();

        // 禁止拷贝，避免重复归还。
        Lease(const Lease &) = delete;
        Lease &operator=(const Lease &) = delete;

        // 取出底层 MYSQL 句柄。
        MYSQL *get() const { return conn_; }

        // 执行 INSERT/UPDATE/DELETE 等不需要读取结果集的 SQL。
        bool Execute(const std::string &sql) const;

        // 执行 SELECT 并把每一行读成字符串数组。
        // 返回值 rows[i][j] 表示第 i 行第 j 列；NULL 字段读成空字符串。
        bool Query(const std::string &sql,
                   std::vector<std::vector<std::string>> &rows) const;

        // 对字符串做 SQL 转义，拼接 SQL 前必须调用，防止注入。
        std::string Escape(const std::string &text) const;

    private:
        // 所属连接池。
        MysqlPool *pool_;
        // 借到的 MySQL 连接。
        MYSQL *conn_;
    };

    // 从池里借一条连接。
    Lease Acquire();

private:
    // 允许 Lease 访问 Release。
    friend class Lease;

    // 创建一条新连接。
    MYSQL *Create();

    // 归还连接。
    void Release(MYSQL *conn);

    // MySQL 地址。
    std::string host_;
    // MySQL 端口。
    int port_;
    // 用户名。
    std::string user_;
    // 密码。
    std::string password_;
    // 数据库名。
    std::string database_;

    // 保护空闲队列。
    std::mutex mutex_;
    // 通知等待线程。
    std::condition_variable cv_;
    // 空闲连接队列。
    std::queue<MYSQL *> free_;
    // 全部连接，析构时统一关闭。
    std::vector<MYSQL *> all_;
};
} // namespace game
