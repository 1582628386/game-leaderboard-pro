#include <iostream>
#include <memory>
#include <string>

#include "common/db_config.h"
#include "common/mysql_pool.h"
#include "common/redis_pool.h"
#include "common/rpc_server_runner.h"
#include "rank/rank_service.h"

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
        // 创建排行榜 Service。
        auto service = std::make_shared<game::RankService>(redis, mysql);
        // 启动时用 MySQL 里的历史成绩恢复 Redis ZSET（顺序不影响结果）。
        service->SyncFromMysql();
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
