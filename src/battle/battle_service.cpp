#include "battle_service.h"

#include <random>
#include <string>

#include "common/validation.h"

namespace game
{
namespace
{
// 解析 JSON 参数。
bool ParseJson(const std::string &args, nlohmann::json &request)
{
    try
    {
        // 解析字符串。
        request = nlohmann::json::parse(args);
        // 必须是对象。
        return request.is_object();
    }
    catch (const std::exception &)
    {
        // 解析失败。
        return false;
    }
}
} // namespace

// RPC 分发入口。
bool BattleService::HandleRequest(const std::string &method, const std::string &args,
                                  std::string &result)
{
    // 默认失败响应。
    nlohmann::json response;
    // ok 默认 false。
    response["ok"] = false;

    // 解析参数。
    nlohmann::json request;
    if (!ParseJson(args, request))
    {
        // 参数不合法。
        response["error"] = "invalid json request";
        result = response.dump();
        return true;
    }

    // 只提供 Fight 方法。
    if (method == "Fight")
        HandleFight(request, response);
    else
        // 未知方法。
        response["error"] = "unknown method: " + method;

    // 序列化响应。
    result = response.dump();
    return true;
}

// 随机战斗：生成 0~1000 的分数，并写一条战斗日志。
void BattleService::HandleFight(const nlohmann::json &request, nlohmann::json &response)
{
    // 取玩家名。
    const std::string name = request.value("name", std::string());
    // 校验玩家名。
    if (!ValidPlayerName(name))
    {
        response["error"] = "invalid player name";
        return;
    }

    // 每个线程一份随机数引擎，避免多线程共享一个引擎。
    static thread_local std::mt19937 rng(std::random_device{}());
    // 分数范围 0~1000（闭区间）。
    std::uniform_int_distribution<int> distribution(0, 1000);
    // 生成本次战斗分数。
    const int score = distribution(rng);

    try
    {
        // 借 MySQL 连接。
        auto lease = mysql_.Acquire();
        // 转义玩家名。
        const std::string escaped = lease.Escape(name);
        // 插入一条战斗记录。
        const std::string sql =
            "INSERT INTO battle_log(player, score) VALUES('" + escaped + "', " +
            std::to_string(score) + ")";
        // 执行插入；失败也返回分数，但把错误告诉网关，方便观察数据库问题。
        if (!lease.Execute(sql))
        {
            response["error"] = "mysql insert battle_log failed";
            return;
        }
    }
    catch (const std::exception &e)
    {
        // 数据库异常。
        response["error"] = e.what();
        return;
    }

    // 返回战斗结果。
    response["ok"] = true;
    // 本次获得的分数。
    response["score"] = score;
}
} // namespace game
