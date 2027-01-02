#pragma once

#include <atomic>
#include <string>
#include <thread>

#include <nlohmann/json.hpp>

#include "common/mysql_pool.h"
#include "common/redis_pool.h"
#include "service/service.h"

// ============================================================================
// 排行榜服：
//   - 提交成绩 Submit：MySQL 保存历史最高分，Redis ZSET 维护实时排行；
//   - 查询前 N 名 Top；
//   - 查询某个玩家的名次 Rank。
//
// 数据分工：
//   MySQL 是“持久化/源头”，Redis 是“查询/排序”的加速结构。
// ============================================================================

namespace game
{
class RankService : public cookrpc::Service
{
public:
    // 注入连接池。
    RankService(RedisPool &redis, MysqlPool &mysql, int shardCount = 1);

    // 析构时停止后台补偿线程。
    ~RankService() override;

    // 服务名，必须与 ZK 注册名和网关配置一致。
    std::string GetServiceName() const override { return "rank_service"; }

    // RPC 分发入口。
    bool HandleRequest(const std::string &method, const std::string &args,
                       std::string &result) override;

    // 启动时把 MySQL 里已有的成绩补写进 Redis，防止 Redis 重启后榜单为空。
    void SyncFromMysql();

    // 启动/停止 MySQL 成功、Redis 失败后的补偿任务。
    void StartCompensation();
    void StopCompensation();

private:
    // 处理 Submit 方法。
    void HandleSubmit(const nlohmann::json &request, nlohmann::json &response);
    // 处理 Top 方法。
    void HandleTop(const nlohmann::json &request, nlohmann::json &response);
    // 处理 Rank 方法。
    void HandleRank(const nlohmann::json &request, nlohmann::json &response);

    // 补偿线程主循环和单轮扫描。
    void CompensationLoop();
    void DrainDirtyPlayers();

    // 排行榜使用的 Redis 连接池。
    RedisPool &redis_;
    // 排行榜使用的 MySQL 连接池。
    MysqlPool &mysql_;
    // 分片数量。
    int shardCount_;

    // 控制补偿线程退出。
    std::atomic<bool> stopCompensation_{false};
    // 后台补偿线程。
    std::thread compensationThread_;
};
} // namespace game
