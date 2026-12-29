#pragma once

#include <condition_variable>
#include <mutex>
#include <queue>
#include <string>
#include <vector>

#include <hiredis/hiredis.h>

// ============================================================================
// Redis 连接池。
//
// 设计目标：
//   1. 启动时先建立好固定数量的连接，业务线程不用每次 redisConnect；
//   2. 用 Lease（借约）对象管理借用/归还，离开作用域自动归还；
//   3. 每个线程同时最多借走一条连接，避免多个线程共用同一个 redisContext。
// ============================================================================

namespace game
{
class RedisPool
{
public:
    // 构造函数：创建 poolSize 条 Redis 连接。
    // 连接失败会抛 std::runtime_error，让进程启动阶段就报错。
    RedisPool(const std::string &host, int port, int poolSize);

    // 析构函数：关闭池里所有连接。
    ~RedisPool();

    // 借约对象：代表从池里借到的一条 Redis 连接。
    // 它的析构函数会把连接还回池里，所以不需要手动 Release。
    class Lease
    {
    public:
        // 保存连接池指针和借到的连接。
        Lease(RedisPool *pool, redisContext *ctx) : pool_(pool), ctx_(ctx) {}

        // 离开作用域时自动归还。
        ~Lease();

        // 禁止拷贝，避免同一连接被归还两次。
        Lease(const Lease &) = delete;
        Lease &operator=(const Lease &) = delete;

        // 取出底层 redisContext，供 redisCommand 使用。
        redisContext *get() const { return ctx_; }

        // 支持 lease-> 的形式。
        redisContext *operator->() const { return ctx_; }

    private:
        // 所属连接池。
        RedisPool *pool_;
        // 借到的 Redis 连接。
        redisContext *ctx_;
    };

    // 从池里借一条连接；如果池为空会阻塞等待，直到别的线程归还。
    Lease Acquire();

private:
    // 允许 Lease 访问 Release。
    friend class Lease;

    // 创建一条新连接；失败会抛异常。
    redisContext *Create();

    // 把连接还回池里（仅供 Lease 调用）。
    void Release(redisContext *ctx);

    // Redis 地址。
    std::string host_;
    // Redis 端口。
    int port_;
    // 池大小。
    size_t poolSize_;

    // 保护空闲队列和连接列表。
    std::mutex mutex_;
    // 通知等待线程有连接可用。
    std::condition_variable cv_;
    // 空闲连接队列。
    std::queue<redisContext *> free_;
    // 池里创建过的全部连接，便于析构时统一关闭。
    std::vector<redisContext *> all_;
};
} // namespace game
