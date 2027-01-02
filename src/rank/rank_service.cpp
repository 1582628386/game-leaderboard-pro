#include "rank_service.h"

#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

#include "common/db_config.h"
#include "common/validation.h"
#include "log_manager.h"
#include "rank/rank_sharding.h"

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

// 从 Redis 的字符串回复里解析排行榜行。
// 返回格式是 [name0, score0, name1, score1, ...]，每两个元素组成一行。
bool ParseRankRows(redisReply *reply, std::vector<nlohmann::json> &rows)
{
    // 只有数组类型才有效。
    if (reply == nullptr || reply->type != REDIS_REPLY_ARRAY)
        return false;
    // 每两个元素组成一行。
    for (size_t i = 0; i + 1 < reply->elements; i += 2)
    {
        nlohmann::json row;
        row["name"] = reply->element[i]->str;
        row["score"] = std::stoll(reply->element[i + 1]->str);
        rows.push_back(std::move(row));
    }
    return true;
}

// Top N 归并排序：分数从高到低，同分按玩家名字典序。
bool ScoreGreater(const nlohmann::json &left, const nlohmann::json &right)
{
    const long long leftScore = left.value("score", 0LL);
    const long long rightScore = right.value("score", 0LL);
    if (leftScore != rightScore)
        return leftScore > rightScore;
    return left.value("name", std::string()) < right.value("name", std::string());
}
} // namespace

// 构造函数：保存连接池和分片数。
RankService::RankService(RedisPool &redis, MysqlPool &mysql, int shardCount)
    : redis_(redis), mysql_(mysql), shardCount_(std::max(1, shardCount))
{
}

// 析构函数：停止补偿线程。
RankService::~RankService()
{
    StopCompensation();
}

// 启动后台补偿线程。
void RankService::StartCompensation()
{
    stopCompensation_ = false;
    if (!compensationThread_.joinable())
        compensationThread_ = std::thread(&RankService::CompensationLoop, this);
}

// 停止后台补偿线程。
void RankService::StopCompensation()
{
    stopCompensation_ = true;
    if (compensationThread_.joinable())
        compensationThread_.join();
}

// 补偿线程主循环：每轮扫描 dirty 表，然后分段睡眠，方便服务快速退出。
void RankService::CompensationLoop()
{
    while (!stopCompensation_)
    {
        DrainDirtyPlayers();
        for (int i = 0; i < 10 && !stopCompensation_; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}

// 扫描 player_scores_dirty，把 MySQL 的事实数据重新补写进 Redis。
void RankService::DrainDirtyPlayers()
{
    try
    {
        auto mysqlLease = mysql_.Acquire();
        std::vector<std::vector<std::string>> dirtyRows;
        if (!mysqlLease.Query("SELECT name FROM player_scores_dirty ORDER BY updated_at LIMIT 100",
                              dirtyRows))
            return;
        if (dirtyRows.empty())
            return;

        for (const auto &row : dirtyRows)
        {
            if (row.empty())
                continue;
            const std::string name = row[0];

            // 从 MySQL 读取玩家的最终最高分。
            std::vector<std::vector<std::string>> scoreRows;
            if (!mysqlLease.Query("SELECT best_score FROM player_scores WHERE name='" +
                                      mysqlLease.Escape(name) + "'",
                                  scoreRows) ||
                    scoreRows.empty() || scoreRows[0].empty())
                continue;
            const long long score = std::stoll(scoreRows[0][0]);

            auto redisLease = redis_.Acquire();
            const std::string key = RankKeyForPlayer(kRedisLeaderboardKey, name, shardCount_);
            redisReply *reply = static_cast<redisReply *>(
                redisCommand(redisLease.get(), "ZADD %s GT %lld %s", key.c_str(), score, name.c_str()));
            const bool ok = reply != nullptr && reply->type != REDIS_REPLY_ERROR;
            if (reply != nullptr)
                freeReplyObject(reply);

            // Redis 写入成功后才删除 dirty 记录；失败则下一轮继续重试。
            if (ok)
                mysqlLease.Execute("DELETE FROM player_scores_dirty WHERE name='" +
                                   mysqlLease.Escape(name) + "'");
        }
    }
    catch (const std::exception &e)
    {
        LOG_WARN("排行榜补偿任务异常: {}", e.what());
    }
}

// RPC 分发入口。
bool RankService::HandleRequest(const std::string &method, const std::string &args,
                                std::string &result)
{
    // 默认失败响应。
    // ok 默认为 false。
    nlohmann::json response{{"ok", false}};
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

// 提交成绩：MySQL 保存最高分，Redis 用 GT 更新 ZSET。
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
        if (!mysqlLease.Query("SELECT best_score FROM player_scores WHERE name='" + escaped + "'",
                              rows) ||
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
    bool redisOk = false;
    try
    {
        // 借 Redis 连接。
        auto redisLease = redis_.Acquire();
        const std::string key = RankKeyForPlayer(kRedisLeaderboardKey, name, shardCount_);
        // ZADD key GT score member：
        //   - GT 表示只有新分数比旧分数大才更新；
        //   - 元素不存在时会直接加入。
        redisReply *reply = static_cast<redisReply *>(
            redisCommand(redisLease.get(), "ZADD %s GT %lld %s", key.c_str(), best, name.c_str()));
        // 命令失败。
        redisOk = reply != nullptr && reply->type != REDIS_REPLY_ERROR;
        // 释放回复。
        if (reply != nullptr)
            freeReplyObject(reply);
    }
    catch (const std::exception &e)
    {
        LOG_WARN("写 Redis 排行榜失败 player={} error={}", name, e.what());
    }

    // Redis 写失败时，把玩家写入补偿表，后台线程会重新同步。
    if (!redisOk)
    {
        try
        {
            auto mysqlLease = mysql_.Acquire();
            const std::string sql =
                "INSERT INTO player_scores_dirty(name) VALUES('" + mysqlLease.Escape(name) +
                "') ON DUPLICATE KEY UPDATE retry_count = retry_count + 1, "
                "updated_at = CURRENT_TIMESTAMP";
            mysqlLease.Execute(sql);
        }
        catch (const std::exception &e)
        {
            LOG_WARN("写入排行榜补偿表失败 player={} error={}", name, e.what());
        }
    }

    // 返回成功和最终最高分；MySQL 是事实来源，Redis 暂时失败也不会丢失成绩。
    response["ok"] = true;
    // 最高分字段。
    response["best"] = best;
    response["redis_synced"] = redisOk;
    response["compensation_queued"] = !redisOk;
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

    std::vector<nlohmann::json> candidates;
    // 总人数默认 0。
    long long total = 0;
    try
    {
        // 借 Redis 连接。
        auto redisLease = redis_.Acquire();
        for (int shard = 0; shard < shardCount_; ++shard)
        {
            const std::string key = RankShardKey(kRedisLeaderboardKey, shard, shardCount_);
            // ZREVRANGE：按分数从高到低取 [0, count-1]，WITHSCORES 同时返回分数。
            redisReply *reply = static_cast<redisReply *>(
                redisCommand(redisLease.get(), "ZREVRANGE %s 0 %lld WITHSCORES", key.c_str(),
                             count - 1));
            std::vector<nlohmann::json> rows;
            if (ParseRankRows(reply, rows))
                candidates.insert(candidates.end(), rows.begin(), rows.end());
            // 释放回复。
            if (reply != nullptr)
                freeReplyObject(reply);

            // 再查一次每个分片的总人数。
            redisReply *card = static_cast<redisReply *>(
                redisCommand(redisLease.get(), "ZCARD %s", key.c_str()));
            // 解析整数回复。
            if (card != nullptr && card->type == REDIS_REPLY_INTEGER)
                total += card->integer;
            // 释放回复。
            if (card != nullptr)
                freeReplyObject(card);
        }
    }
    catch (const std::exception &e)
    {
        response["error"] = e.what();
        return;
    }

    std::sort(candidates.begin(), candidates.end(), ScoreGreater);
    nlohmann::json rows = nlohmann::json::array();
    for (size_t i = 0; i < candidates.size() && static_cast<long long>(i) < count; ++i)
    {
        nlohmann::json row = candidates[i];
        // 名次从 1 开始。
        row["rank"] = static_cast<int>(i + 1);
        rows.push_back(std::move(row));
    }

    // 返回结果。
    response["ok"] = true;
    // 榜单行。
    response["rows"] = rows;
    // 上榜总人数。
    response["total"] = total;
    response["shards"] = shardCount_;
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

    try
    {
        // 借 Redis 连接。
        auto redisLease = redis_.Acquire();
        const int playerShard = RankShardIndex(name, shardCount_);
        const std::string playerKey = RankKeyForPlayer(kRedisLeaderboardKey, name, shardCount_);

        // ZREVRANK 返回从 0 开始的排名；不存在时返回 nil。
        redisReply *rankReply = static_cast<redisReply *>(
            redisCommand(redisLease.get(), "ZREVRANK %s %s", playerKey.c_str(), name.c_str()));
        // 命令失败。
        if (rankReply == nullptr || rankReply->type != REDIS_REPLY_INTEGER)
        {
            // 释放回复。
            if (rankReply != nullptr)
                freeReplyObject(rankReply);
            // 返回“未上榜”。
            response["error"] = "player not ranked";
            return;
        }
        // Redis 的 0-based 排名。
        long long zeroBasedRank = rankReply->integer;
        // 释放回复。
        freeReplyObject(rankReply);

        // 查询该玩家的分数。
        redisReply *scoreReply = static_cast<redisReply *>(
            redisCommand(redisLease.get(), "ZSCORE %s %s", playerKey.c_str(), name.c_str()));
        // 分数不存在或命令失败。
        if (scoreReply == nullptr || scoreReply->type != REDIS_REPLY_STRING)
        {
            if (scoreReply != nullptr)
                freeReplyObject(scoreReply);
            response["error"] = "redis zscore failed";
            return;
        }
        // 字符串转整数。
        const long long score = std::stoll(scoreReply->str);
        freeReplyObject(scoreReply);

        // 当前分片内比自己分数高的人数。
        long long higher = zeroBasedRank;
        // 其他分片中严格高于当前玩家分数的人数。
        for (int shard = 0; shard < shardCount_; ++shard)
        {
            if (shard == playerShard)
                continue;
            const std::string key = RankShardKey(kRedisLeaderboardKey, shard, shardCount_);
            redisReply *countReply = static_cast<redisReply *>(
                redisCommand(redisLease.get(), "ZCOUNT %s (%lld +inf", key.c_str(), score));
            if (countReply != nullptr && countReply->type == REDIS_REPLY_INTEGER)
                higher += countReply->integer;
            if (countReply != nullptr)
                freeReplyObject(countReply);
        }

        // 返回 1-based 名次、名字和分数。
        response["ok"] = true;
        // 名次加 1。
        response["rank"] = higher + 1;
        // 玩家名。
        response["name"] = name;
        // 最高分。
        response["score"] = score;
        response["shards"] = shardCount_;
    }
    catch (const std::exception &e)
    {
        response["error"] = e.what();
    }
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
            const std::string key = RankKeyForPlayer(kRedisLeaderboardKey, name, shardCount_);
            // 用 GT 写入，已存在且更大的值不会被覆盖。
            redisReply *reply = static_cast<redisReply *>(
                redisCommand(redisLease.get(), "ZADD %s GT %lld %s", key.c_str(), score, name.c_str()));
            // 释放回复。
            if (reply != nullptr)
                freeReplyObject(reply);
        }
        // 记录同步条数。
        LOG_INFO("Redis 排行榜同步完成，共 {} 条，分片数={}", rows.size(), shardCount_);
    }
    catch (const std::exception &e)
    {
        // 同步失败不影响服务继续启动。
        LOG_WARN("同步 Redis 排行榜异常: {}", e.what());
    }
}
} // namespace game
