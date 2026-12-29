#include "login_service.h"

#include <algorithm>
#include <string>
#include <vector>

#include "common/db_config.h"
#include "common/validation.h"

namespace game
{
namespace
{
// 把 RPC 参数解析成 JSON 对象；失败返回 false。
bool ParseJson(const std::string &args, nlohmann::json &request)
{
    try
    {
        // 解析字符串。
        request = nlohmann::json::parse(args);
        // 只接受 JSON 对象。
        return request.is_object();
    }
    catch (const std::exception &)
    {
        // 解析异常或不是对象。
        return false;
    }
}

// 从 Redis 在线集合里删除一个玩家（用于登录失败时回滚）。
void RemoveOnline(RedisPool &redis, const std::string &name)
{
    // 借一条连接。
    auto lease = redis.Acquire();
    // 执行 SREM。
    redisReply *reply = static_cast<redisReply *>(
        redisCommand(lease.get(), "SREM %s %s", kRedisOnlineKey, name.c_str()));
    // 释放回复。
    if (reply != nullptr)
        freeReplyObject(reply);
}
} // namespace

// RPC 入口：按方法名分发。
bool LoginService::HandleRequest(const std::string &method, const std::string &args,
                                 std::string &result)
{
    // 准备响应对象，默认失败。
    nlohmann::json response;
    // 默认 ok=false。
    response["ok"] = false;

    // 解析参数。
    nlohmann::json request;
    if (!ParseJson(args, request))
    {
        // 参数不是合法 JSON 对象。
        response["error"] = "invalid json request";
        result = response.dump();
        return true;
    }

    // 根据方法名分发。
    if (method == "Login")
        HandleLogin(request, response);
    else if (method == "Logout")
        HandleLogout(request, response);
    else if (method == "Who")
        HandleWho(request, response);
    else
        // 未知方法。
        response["error"] = "unknown method: " + method;

    // 把响应序列化成字符串返回给框架。
    result = response.dump();
    return true;
}

// 登录：先用 Redis SADD 原子地占坑，再写 MySQL。
void LoginService::HandleLogin(const nlohmann::json &request, nlohmann::json &response)
{
    // 取出玩家名。
    const std::string name = request.value("name", std::string());
    // 校验名字。
    if (!ValidPlayerName(name))
    {
        response["error"] = "invalid player name";
        return;
    }

    // 第一步：在 Redis 在线集合里占一个位置。
    {
        // 借 Redis 连接。
        auto lease = redis_.Acquire();
        // SADD 返回新增数量：1 表示之前不在线，0 表示已经在线。
        redisReply *reply = static_cast<redisReply *>(
            redisCommand(lease.get(), "SADD %s %s", kRedisOnlineKey, name.c_str()));
        // 命令失败。
        if (reply == nullptr)
        {
            response["error"] = "redis sadd failed";
            return;
        }
        // 判断是否新增成功。
        const bool added = reply->type == REDIS_REPLY_INTEGER && reply->integer == 1;
        // 释放回复。
        freeReplyObject(reply);
        // 已经在线，拒绝重复登录。
        if (!added)
        {
            response["error"] = "player already online";
            return;
        }
    }

    // 第二步：写 MySQL，确保玩家记录存在并更新最近登录时间。
    try
    {
        // 借 MySQL 连接。
        auto lease = mysql_.Acquire();
        // 转义玩家名。
        const std::string escaped = lease.Escape(name);
        // INSERT ... ON DUPLICATE KEY UPDATE：不存在则插入，存在则更新登录时间。
        const std::string sql =
            "INSERT INTO players(name) VALUES('" + escaped + "') "
            "ON DUPLICATE KEY UPDATE last_login_at = CURRENT_TIMESTAMP";
        // 执行 SQL。
        if (!lease.Execute(sql))
        {
            // 数据库失败，回滚 Redis 占坑。
            RemoveOnline(redis_, name);
            // 返回错误。
            response["error"] = "mysql upsert failed";
            return;
        }
    }
    catch (const std::exception &e)
    {
        // 获取连接或执行异常，同样回滚。
        RemoveOnline(redis_, name);
        // 返回错误信息。
        response["error"] = e.what();
        return;
    }

    // 登录成功。
    response["ok"] = true;
    // 返回玩家名。
    response["name"] = name;
}

// 登出：从在线集合删除即可。
void LoginService::HandleLogout(const nlohmann::json &request, nlohmann::json &response)
{
    // 取出玩家名。
    const std::string name = request.value("name", std::string());
    // 名字不合法直接返回。
    if (!ValidPlayerName(name))
    {
        response["error"] = "invalid player name";
        return;
    }

    // 借 Redis 连接执行 SREM。
    auto lease = redis_.Acquire();
    // 删除在线记录。
    redisReply *reply = static_cast<redisReply *>(
        redisCommand(lease.get(), "SREM %s %s", kRedisOnlineKey, name.c_str()));
    // 命令失败。
    if (reply == nullptr)
    {
        response["error"] = "redis srem failed";
        return;
    }
    // 释放回复。
    freeReplyObject(reply);
    // 返回成功。
    response["ok"] = true;
}

// 查询在线玩家列表。
void LoginService::HandleWho(const nlohmann::json &, nlohmann::json &response)
{
    // 借 Redis 连接。
    auto lease = redis_.Acquire();
    // SMEMBERS 返回集合所有成员。
    redisReply *reply = static_cast<redisReply *>(
        redisCommand(lease.get(), "SMEMBERS %s", kRedisOnlineKey));
    // 命令失败。
    if (reply == nullptr)
    {
        response["error"] = "redis smembers failed";
        return;
    }
    // 不是数组类型说明出错。
    if (reply->type != REDIS_REPLY_ARRAY)
    {
        // 释放回复。
        freeReplyObject(reply);
        // 返回错误。
        response["error"] = "redis smembers bad reply";
        return;
    }

    // 收集玩家名。
    std::vector<std::string> players;
    players.reserve(reply->elements);
    // 遍历数组元素。
    for (size_t i = 0; i < reply->elements; ++i)
    {
        // 每个元素是字符串。
        if (reply->element[i]->type == REDIS_REPLY_STRING)
            players.emplace_back(reply->element[i]->str);
    }
    // 释放回复。
    freeReplyObject(reply);
    // 排序让输出稳定。
    std::sort(players.begin(), players.end());

    // 填充响应。
    response["ok"] = true;
    // 转成 JSON 数组。
    response["players"] = players;
}
} // namespace game
