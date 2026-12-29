#pragma once

#include <string>

#include <nlohmann/json.hpp>

#include "common/mysql_pool.h"
#include "common/redis_pool.h"
#include "service/service.h"

// ============================================================================
// 登录服：只负责“玩家身份/在线状态”，不处理排行榜和战斗。
// 提供三个 RPC 方法：
//   Login  : 检查是否重复在线，写在线集合和 MySQL 登录时间；
//   Logout : 从在线集合删除玩家；
//   Who    : 返回当前在线玩家列表。
// ============================================================================

namespace game
{
class LoginService : public cookrpc::Service
{
public:
    // 构造时注入连接池，Service 自己不创建连接。
    LoginService(RedisPool &redis, MysqlPool &mysql)
        : redis_(redis), mysql_(mysql) {}

    // 返回服务名；网关调用 RPC 时使用的 service_name 必须与此一致。
    std::string GetServiceName() const override { return "login_service"; }

    // 分发 RPC 请求；method 是方法名，args 是 JSON 字符串，result 是返回的 JSON。
    bool HandleRequest(const std::string &method, const std::string &args,
                       std::string &result) override;

private:
    // 处理 Login 方法。
    void HandleLogin(const nlohmann::json &request, nlohmann::json &response);
    // 处理 Logout 方法。
    void HandleLogout(const nlohmann::json &request, nlohmann::json &response);
    // 处理 Who 方法。
    void HandleWho(const nlohmann::json &request, nlohmann::json &response);

    // 登录服使用的 Redis 连接池。
    RedisPool &redis_;
    // 登录服使用的 MySQL 连接池。
    MysqlPool &mysql_;
};
} // namespace game
