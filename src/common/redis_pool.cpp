#include "redis_pool.h"

#include <stdexcept>

namespace game
{
// 构造函数：按 poolSize 预先建好连接，并放进空闲队列。
RedisPool::RedisPool(const std::string &host, int port, int poolSize)
    : host_(host), port_(port), poolSize_(static_cast<size_t>(poolSize))
{
    // 至少要有 1 条连接，否则 Acquire 永远等不到。
    if (poolSize_ == 0)
        throw std::runtime_error("redis pool size must be > 0");

    // 逐条创建连接。
    for (size_t i = 0; i < poolSize_; ++i)
    {
        // Create() 失败会抛异常，构造函数直接失败。
        redisContext *ctx = Create();
        // 记录下来，析构时统一释放。
        all_.push_back(ctx);
        // 刚创建的空闲连接放进队列。
        free_.push(ctx);
    }
}

// 析构函数：关闭所有连接。
RedisPool::~RedisPool()
{
    // 逐个释放 redisContext。
    for (redisContext *ctx : all_)
    {
        // 防止空指针。
        if (ctx != nullptr)
            redisFree(ctx);
    }
}

// 创建一条 Redis 连接。
redisContext *RedisPool::Create()
{
    // redisConnect 会同时完成 TCP 连接和协议握手。
    redisContext *ctx = redisConnect(host_.c_str(), port_);
    // 返回空或 err 非 0 都表示连接失败。
    if (ctx == nullptr)
        throw std::runtime_error("redisConnect failed: out of memory");
    // err 非 0 表示连接出错。
    if (ctx->err != 0)
    {
        // 保存错误信息后再释放。
        const std::string error = ctx->errstr;
        // 释放失败的上下文。
        redisFree(ctx);
        // 抛出带错误信息的异常。
        throw std::runtime_error("redis connect failed: " + error);
    }
    // 连接成功，返回上下文。
    return ctx;
}

// 借一条连接（可能阻塞等待）。
RedisPool::Lease RedisPool::Acquire()
{
    // 先拿锁再检查空闲队列。
    std::unique_lock<std::mutex> lock(mutex_);
    // 队列为空就一直等，直到有人归还。
    cv_.wait(lock, [this] { return !free_.empty(); });
    // 取出队首连接。
    redisContext *ctx = free_.front();
    // 从队列删除。
    free_.pop();
    // 如果之前出错导致连接断开，尝试重连。
    if (ctx != nullptr && ctx->err != 0)
        redisReconnect(ctx);
    // 释放锁，把连接交给调用方。
    return Lease(this, ctx);
}

// 把连接还回池里。
void RedisPool::Release(redisContext *ctx)
{
    // 拿锁保护空闲队列。
    std::lock_guard<std::mutex> lock(mutex_);
    // 如果连接已出错，尝试重连，避免下次借到坏连接。
    if (ctx != nullptr && ctx->err != 0)
        redisReconnect(ctx);
    // 放回空闲队列。
    free_.push(ctx);
    // 唤醒一个正在等待的线程。
    cv_.notify_one();
}

// Lease 析构：把连接还给连接池。
RedisPool::Lease::~Lease()
{
    // 归还连接。
    pool_->Release(ctx_);
}
} // namespace game
