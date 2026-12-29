#include "rank_service.h"

#include <string>
#include <vector>

#include "common/db_config.h"
#include "common/validation.h"
#include "log_manager.h"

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

// 从 Redis 的字符串回复里取整数。
bool ParseRedisInteger(redisReply *reply, long long &value)
{
    // 只有整数类型才有效。
    if (reply == nullptr || reply->type != REDIS_REPLY_INTEGER)
        return false;
    // 取出整数值。
    value = reply->integer;
    // 成功。
    return true;
}
} // namespace

// RPC 分发入口。
bool RankService::HandleRequest(const std::string &method, const std::string &args,
                                std::string &result)
{
    // 默认失败响应。
    nlohmann::json response;
    // ok 默认为 false。
    response["ok"] = false;

    // 解析参数。
    nlohmann::json request;
    if (!ParseJson(args, request))
    {
        // 参数不是合法 JSON。
        response["error"] = "invalid json request";
        result = response.dump();
        return true;
    }

    // 根据方法名分发。
    if (method == "Submit")
        HandleSubmit(request, response);
    else if (method == "Top")
        HandleTop(request, response);
    else if (method == "Rank")
        HandleRank(request, response);
    else
        // 未知方法。
        response["error"] = "unknown method: " + method;

    // 序列化响应。
    result = response.dump();
    return true;
}

// 提交成绩：MySQL 取最大值，Redis 用 GT 更新 ZSET。
void RankService::HandleSubmit(const nlohmann::json &request, nlohmann::json &response)
{
    // 取玩家名。
    const std::string name = request.value("name", std::string());
    // 取分数（默认 -1 便于被下面的校验拒绝）。
    const long long score = request.value("score", -1LL);
    // 校验玩家名和分数。
    if (!ValidPlayerName(name) || !ValidScore(score))
    {
        response["error"] = "invalid name or score";
        return;
    }

    // 最终的历史最高分。
    long long best = 0;
    try
    {
        // ---------- 第一步：写 MySQL ----------
        // 借 MySQL 连接。
        auto mysqlLease = mysql_.Acquire();
        // 转义玩家名。
        const std::string escaped = mysqlLease.Escape(name);
        // 把分数转成字符串拼进 SQL（score 已经校验过是整数）。
        const std::string scoreText = std::to_string(score);
        // 不存在就插入，存在就只在新分数更大时更新。
        const std::string upsert =
            "INSERT INTO player_scores(name, best_score) VALUES('" + escaped + "', " + scoreText + ") "
            "ON DUPLICATE KEY UPDATE best_score = GREATEST(best_score, " + scoreText + ")";
        // 执行写操作。
        if (!mysqlLease.Execute(upsert))
        {
            response["error"] = "mysql upsert failed";
            return;
        }

        // 查询数据库里的最终最高分。
        std::vector<std::vector<std::string>> rows;
        // SELECT 出最高分。
        if (!mysqlLease.Query(
                "SELECT best_score FROM player_scores WHERE name='" + escaped + "'", rows) ||
            rows.empty())
        {
            response["error"] = "mysql select failed";
            return;
        }
        // 字符串转 long long。
        best = std::stoll(rows[0][0]);
    }
    catch (const std::exception &e)
    {
        // 数据库异常。
        response["error"] = e.what();
        return;
    }

    // ---------- 第二步：写 Redis ZSET ----------
    // 借 Redis 连接。
    auto redisLease = redis_.Acquire();
    // ZADD key GT score member：
    //   - GT 表示只有新分数比旧分数大才更新；
    //   - 元素不存在时会直接加入。
    redisReply *reply = static_cast<redisReply *>(
        redisCommand(redisLease.get(), "ZADD %s GT %lld %s",
                     kRedisLeaderboardKey, best, name.c_str()));
    // 命令失败。
    if (reply == nullptr)
    {
        response["error"] = "redis zadd failed";
        return;
    }
    // 释放回复。
    freeReplyObject(reply);

    // 返回成功和最终最高分。
    response["ok"] = true;
    // 最高分字段。
    response["best"] = best;
}

// 查询前 N 名。
void RankService::HandleTop(const nlohmann::json &request, nlohmann::json &response)
{
    // 取请求的条数，默认 10。
    const long long count = request.value("count", 10LL);
    // 只允许 1~100。
    if (count < 1 || count > 100)
    {
        response["error"] = "count must be 1~100";
        return;
    }

    // 借 Redis 连接。
    auto redisLease = redis_.Acquire();
    // ZREVRANGE：按分数从高到低取 [0, count-1]，WITHSCORES 同时返回分数。
    redisReply *reply = static_cast<redisReply *>(
        redisCommand(redisLease.get(), "ZREVRANGE %s 0 %lld WITHSCORES",
                     kRedisLeaderboardKey, count - 1));
    // 命令失败或类型不对。
    if (reply == nullptr || reply->type != REDIS_REPLY_ARRAY)
    {
        // 释放可能的回复。
        if (reply != nullptr)
            freeReplyObject(reply);
        // 返回错误。
        response["error"] = "redis zrevrange failed";
        return;
    }

    // 结果数组：依次是 名字, 分数, 名字, 分数...
    nlohmann::json rows = nlohmann::json::array();
    // 每两个元素是一行。
    for (size_t i = 0; i + 1 < reply->elements; i += 2)
    {
        // 构造一行。
        nlohmann::json row;
        // 名次从 1 开始。
        row["rank"] = static_cast<int>(i / 2 + 1);
        // 玩家名。
        row["name"] = reply->element[i]->str;
        // 分数转成整数。
        row["score"] = std::stoll(reply->element[i + 1]->str);
        // 加入结果。
        rows.push_back(std::move(row));
    }
    // 释放回复。
    freeReplyObject(reply);

    // 再查一次总人数。
    redisReply *cardReply = static_cast<redisReply *>(
        redisCommand(redisLease.get(), "ZCARD %s", kRedisLeaderboardKey));
    // 总人数默认 0。
    long long total = 0;
    // 解析整数回复。
    if (cardReply != nullptr && cardReply->type == REDIS_REPLY_INTEGER)
        total = cardReply->integer;
    // 释放回复。
    if (cardReply != nullptr)
        freeReplyObject(cardReply);

    // 返回结果。
    response["ok"] = true;
    // 榜单行。
    response["rows"] = rows;
    // 上榜总人数。
    response["total"] = total;
}

// 查询某个玩家的名次和分数。
void RankService::HandleRank(const nlohmann::json &request, nlohmann::json &response)
{
    // 取玩家名。
    const std::string name = request.value("name", std::string());
    // 校验名字。
    if (!ValidPlayerName(name))
    {
        response["error"] = "invalid player name";
        return;
    }

    // 借 Redis 连接。
    auto redisLease = redis_.Acquire();
    // ZREVRANK 返回从 0 开始的排名；不存在时返回 nil。
    redisReply *rankReply = static_cast<redisReply *>(
        redisCommand(redisLease.get(), "ZREVRANK %s %s",
                     kRedisLeaderboardKey, name.c_str()));
    // 命令失败。
    if (rankReply == nullptr)
    {
        response["error"] = "redis zrevrank failed";
        return;
    }
    // 不是整数，说明该玩家不在榜单上。
    if (rankReply->type != REDIS_REPLY_INTEGER)
    {
        // 释放回复。
        freeReplyObject(rankReply);
        // 返回“未上榜”。
        response["error"] = "player not ranked";
        return;
    }
    // Redis 的 0-based 排名。
    const long long zeroBasedRank = rankReply->integer;
    // 释放回复。
    freeReplyObject(rankReply);

    // 查询该玩家的分数。
    redisReply *scoreReply = static_cast<redisReply *>(
        redisCommand(redisLease.get(), "ZSCORE %s %s",
                     kRedisLeaderboardKey, name.c_str()));
    // 分数不存在或命令失败。
    if (scoreReply == nullptr || scoreReply->type != REDIS_REPLY_STRING)
    {
        // 释放可能的回复。
        if (scoreReply != nullptr)
            freeReplyObject(scoreReply);
        // 返回错误。
        response["error"] = "redis zscore failed";
        return;
    }
    // 字符串转整数。
    const long long score = std::stoll(scoreReply->str);
    // 释放回复。
    freeReplyObject(scoreReply);

    // 返回 1-based 名次、名字和分数。
    response["ok"] = true;
    // 名次加 1。
    response["rank"] = zeroBasedRank + 1;
    // 玩家名。
    response["name"] = name;
    // 最高分。
    response["score"] = score;
}

// 启动时从 MySQL 恢复 Redis 排行榜。
void RankService::SyncFromMysql()
{
    try
    {
        // 借 MySQL 连接，读出全部成绩。
        auto mysqlLease = mysql_.Acquire();
        // 结果行。
        std::vector<std::vector<std::string>> rows;
        // 查询所有玩家的最高分。
        if (!mysqlLease.Query("SELECT name, best_score FROM player_scores", rows))
        {
            LOG_WARN("从 MySQL 读取 player_scores 失败，跳过 Redis 同步");
            return;
        }

        // 借 Redis 连接。
        auto redisLease = redis_.Acquire();
        // 逐行写回 ZSET。
        for (const auto &row : rows)
        {
            // 需要两列都完整。
            if (row.size() < 2)
                continue;
            // 名字和分数。
            const std::string &name = row[0];
            // 分数转整数。
            const long long score = std::stoll(row[1]);
            // 用 GT 写入，已存在且更大的值不会被覆盖。
            redisReply *reply = static_cast<redisReply *>(
                redisCommand(redisLease.get(), "ZADD %s GT %lld %s",
                             kRedisLeaderboardKey, score, name.c_str()));
            // 释放回复。
            if (reply != nullptr)
                freeReplyObject(reply);
        }
        // 记录同步条数。
        LOG_INFO("Redis 排行榜同步完成，共 {} 条", rows.size());
    }
    catch (const std::exception &e)
    {
        // 同步失败不影响服务继续启动。
        LOG_WARN("同步 Redis 排行榜异常: {}", e.what());
    }
}
} // namespace game
