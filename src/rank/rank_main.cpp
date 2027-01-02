#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>

#include "common/db_config.h"
#include "common/mysql_pool.h"
#include "common/redis_pool.h"
#include "common/rpc_server_runner.h"
#include "rank/rank_service.h"
#include "rank/rank_sharding.h"

// ============================================================================
// 排行榜服进程入口。
// 职责：建立连接池，创建 RankService，启动时把 MySQL 数据同步到 Redis。
// ============================================================================

int main(int argc, char *argv[])
{
    // 默认配置文件；命令行第一个参数可以覆盖（滚动更新时会传 v2 配置）。
    const std::string configPath = argc > 1 ? argv[1] : "config/rank_server.json";
    try
    {
        // 创建 Redis 连接池。
        game::RedisPool redis(game::kRedisHost, game::kRedisPort, game::kRedisPoolSize);
        // 创建 MySQL 连接池。
        game::MysqlPool mysql(game::kMysqlHost, game::kMysqlPort, game::kMysqlUser,
                              game::kMysqlPassword, game::kMysqlDatabase, game::kMysqlPoolSize);
        // 排行榜分片数：通过环境变量 RANK_SHARD_COUNT 配置，默认单 ZSet。
        int shardCount = game::kDefaultRankShardCount;
        if (const char *value = std::getenv("RANK_SHARD_COUNT"))
        {
            try
            {
                shardCount = std::max(1, std::stoi(value));
            }
            catch (const std::exception &)
            {
                shardCount = game::kDefaultRankShardCount;
            }
        }
        // 创建排行榜 Service。
        // 并启用补偿线程，处理 Redis 写入失败的玩家。
        auto service = std::make_shared<game::RankService>(redis, mysql, shardCount);
        // 启动时用 MySQL 里的历史成绩恢复 Redis ZSET（顺序不影响结果）。
        service->SyncFromMysql();
        // 保存 MySQL 成功、Redis 失败后的补偿任务。
        service->StartCompensation();
        // 进入通用 RPC 服务启动流程。
        return game::RunRpcServer(configPath, "logs/rank", service);
    }
    catch (const std::exception &e)
    {
        // 启动失败。
        std::cerr << "rank_server 启动失败: " << e.what() << std::endl;
        return 1;
    }
}
