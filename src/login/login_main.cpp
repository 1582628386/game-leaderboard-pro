#include <iostream>
#include <memory>
#include <string>

#include "common/db_config.h"
#include "common/mysql_pool.h"
#include "common/redis_pool.h"
#include "common/rpc_server_runner.h"
#include "login/login_service.h"

// ============================================================================
// 登录服进程入口。
// 职责：创建 Redis/MySQL 连接池，把 LoginService 注册成 RPC 服务。
// ============================================================================

int main(int argc, char *argv[])
{
    // 默认配置文件；命令行第一个参数可以覆盖（滚动更新时会传 v2 配置）。
    const std::string configPath = argc > 1 ? argv[1] : "config/login_server.json";
    try
    {
        // 建立登录服使用的 Redis 连接池。
        game::RedisPool redis(game::kRedisHost, game::kRedisPort, game::kRedisPoolSize);
        // 建立登录服使用的 MySQL 连接池。
        game::MysqlPool mysql(game::kMysqlHost, game::kMysqlPort, game::kMysqlUser,
                              game::kMysqlPassword, game::kMysqlDatabase, game::kMysqlPoolSize);
        // 创建业务 Service；它只持有连接池引用，不自己建连接。
        auto service = std::make_shared<game::LoginService>(redis, mysql);
        // 进入通用 RPC 服务启动流程（会阻塞直到收到退出信号）。
        return game::RunRpcServer(configPath, "logs/login", service);
    }
    catch (const std::exception &e)
    {
        // 连接池初始化失败等致命错误。
        std::cerr << "login_server 启动失败: " << e.what() << std::endl;
        return 1;
    }
}
