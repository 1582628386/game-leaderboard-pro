#include <iostream>
#include <memory>
#include <string>

#include "battle/battle_service.h"
#include "common/db_config.h"
#include "common/mysql_pool.h"
#include "common/rpc_server_runner.h"

// ============================================================================
// 战斗服进程入口。
// 职责：建立 MySQL 连接池，把 BattleService 注册成独立的 RPC 服务。
// ============================================================================

int main(int argc, char *argv[])
{
    // 默认配置文件；命令行第一个参数可以覆盖。
    const std::string configPath = argc > 1 ? argv[1] : "config/battle_server.json";
    try
    {
        // 战斗服只用 MySQL（记录战斗日志）。
        game::MysqlPool mysql(game::kMysqlHost, game::kMysqlPort, game::kMysqlUser,
                              game::kMysqlPassword, game::kMysqlDatabase, game::kMysqlPoolSize);
        // 创建战斗 Service。
        auto service = std::make_shared<game::BattleService>(mysql);
        // 进入通用 RPC 服务启动流程。
        return game::RunRpcServer(configPath, "logs/battle", service);
    }
    catch (const std::exception &e)
    {
        // 启动失败。
        std::cerr << "battle_server 启动失败: " << e.what() << std::endl;
        return 1;
    }
}
