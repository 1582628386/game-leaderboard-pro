#include "battle_service.h"

#include <chrono>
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

// 从 JSON 字段读取 uint64，兼容字符串和数字两种形式。
bool ParseUint64(const nlohmann::json &request, const char *field, std::uint64_t &value)
{
    try
    {
        if (request.contains(field) && request[field].is_string())
            value = std::stoull(request[field].get<std::string>());
        else if (request.contains(field) && request[field].is_number_unsigned())
            value = request[field].get<std::uint64_t>();
        else
            return false;
    }
    catch (const std::exception &)
    {
        return false;
    }
    return true;
}
} // namespace

// 构造函数：初始化 MySQL 连接池和战斗 ID 生成器。
BattleService::BattleService(MysqlPool &mysql) : mysql_(mysql)
{
    nextBattleId_ = static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count()) ^ 0x55AA55AAULL;
}

// RPC 分发入口。
bool BattleService::HandleRequest(const std::string &method, const std::string &args,
                                  std::string &result)
{
    // 默认失败响应。
    // ok 默认 false。
    nlohmann::json response{{"ok", false}};
    // 解析参数。
    nlohmann::json request;
    if (!ParseJson(args, request))
    {
        // 参数不合法。
        response["error"] = "invalid json request";
        result = response.dump();
        return true;
    }

    // 根据方法名分发。
    // Start/Input/FrameRequest/State 是帧同步接口，Fight 是旧版兼容接口。
    if (method == "Start")
        HandleStart(request, response);
    else if (method == "Input")
        HandleInput(request, response);
    else if (method == "FrameRequest")
        HandleFrameRequest(request, response);
    else if (method == "State")
        HandleState(request, response);
    else if (method == "Fight")
        HandleFight(request, response);
    else
        // 未知方法。
        response["error"] = "unknown method: " + method;

    // 序列化响应。
    result = response.dump();
    return true;
}

// 创建帧同步战斗：保存双方玩家，并分配 battle_id。
void BattleService::HandleStart(const nlohmann::json &request, nlohmann::json &response)
{
    // 取双方玩家名。
    const std::string playerA = request.value("player_a", std::string());
    const std::string playerB = request.value("player_b", std::string());
    // 玩家名必须合法，且不能自己和自己战斗。
    if (!ValidPlayerName(playerA) || !ValidPlayerName(playerB) || playerA == playerB)
    {
        response["error"] = "player_a and player_b must be different valid player names";
        return;
    }

    std::uint64_t battleId = 0;
    {
        // 加锁保护战斗会话表。
        std::lock_guard<std::mutex> lock(battlesMutex_);
        battleId = nextBattleId_++;
        auto session = std::make_shared<BattleSession>(playerA, playerB, battleId);
        battles_[battleId] = session;
        // 返回 battle_id 和双方玩家，供客户端建立战斗上下文。
        response["battle_id"] = std::to_string(battleId);
        response["player_a"] = playerA;
        response["player_b"] = playerB;
        response["redundant_frames"] = BattleSession::kRedundantFrames;
        response["ok"] = true;
    }
}

// 处理一帧输入：接受玩家操作，按帧号推进连续帧。
void BattleService::HandleInput(const nlohmann::json &request, nlohmann::json &response)
{
    // 解析 battle_id。
    std::uint64_t battleId = 0;
    if (!ParseBattleId(request, battleId, response))
        return;

    std::shared_ptr<BattleSession> session;
    {
        // 查找战斗会话，复制 shared_ptr 后释放锁。
        std::lock_guard<std::mutex> lock(battlesMutex_);
        auto it = battles_.find(battleId);
        if (it != battles_.end())
            session = it->second;
    }
    if (!session)
    {
        response["error"] = "battle not found";
        return;
    }

    // 解析帧号，兼容 JSON 数字和字符串。
    std::uint32_t frameId = 0;
    if (!request.contains("frame_id") ||
        (!request["frame_id"].is_number_unsigned() && !request["frame_id"].is_number_integer()))
    {
        response["error"] = "invalid frame_id";
        return;
    }
    const long long parsedFrameId = request["frame_id"].get<long long>();
    if (parsedFrameId < 0 || parsedFrameId > 1000000000LL)
    {
        response["error"] = "frame_id is out of range";
        return;
    }
    frameId = static_cast<std::uint32_t>(parsedFrameId);

    // 组装输入。
    BattleInput input;
    input.player = request.value("player", std::string());
    input.action = request.value("action", 0);
    input.target = request.value("target", std::string());

    std::string error;
    std::vector<BattleFrame> frames;
    bool changed = false;
    {
        // 输入提交、乱序缓存和连续帧推进需要在同一把锁内完成。
        std::lock_guard<std::mutex> lock(battlesMutex_);
        if (!session->SubmitInput(frameId, input, error))
        {
            response["error"] = error;
            return;
        }

        // 如果缺失的前置帧已经到达，这次会把连续帧一起推进。
        changed = session->Advance(frames, error);
        if (!error.empty())
        {
            response["error"] = error;
            return;
        }

        // 返回推进后的状态、最近三帧和本次新生成的帧。
        response["ok"] = true;
        response["battle_id"] = std::to_string(battleId);
        response["next_frame"] = session->nextFrameId();
        response["advanced"] = changed;
        response["finished"] = session->Finished();
        response["score_a"] = session->scoreA();
        response["score_b"] = session->scoreB();
        response["frames"] = nlohmann::json::array();
        for (const auto &frame : frames)
            response["frames"].push_back(MakeFrameJson(frame));
        response["recent_frames"] = session->ToJson()["recent_frames"];
    }
}

// 处理补帧请求：客户端请求最近三帧中丢失的帧。
void BattleService::HandleFrameRequest(const nlohmann::json &request, nlohmann::json &response)
{
    std::uint64_t battleId = 0;
    if (!ParseBattleId(request, battleId, response))
        return;

    if (!request.contains("frame_id") ||
        (!request["frame_id"].is_number_unsigned() && !request["frame_id"].is_number_integer()))
    {
        response["error"] = "invalid frame_id";
        return;
    }
    const long long parsedFrameId = request["frame_id"].get<long long>();
    if (parsedFrameId < 0 || parsedFrameId > 1000000000LL)
    {
        response["error"] = "frame_id is out of range";
        return;
    }
    const std::uint32_t frameId = static_cast<std::uint32_t>(parsedFrameId);

    std::shared_ptr<BattleSession> session;
    {
        std::lock_guard<std::mutex> lock(battlesMutex_);
        auto it = battles_.find(battleId);
        if (it != battles_.end())
            session = it->second;
    }
    if (!session)
    {
        response["error"] = "battle not found";
        return;
    }

    BattleFrame frame;
    if (!session->FindFrame(frameId, frame))
    {
        response["error"] = "frame is outside the 3-frame redundancy window";
        return;
    }

    // 返回请求的帧和当前缓存中的所有帧。
    response["ok"] = true;
    response["frame"] = MakeFrameJson(frame);
    response["recent_frames"] = session->ToJson()["recent_frames"];
}

// 查询战斗状态。
void BattleService::HandleState(const nlohmann::json &request, nlohmann::json &response)
{
    std::uint64_t battleId = 0;
    if (!ParseBattleId(request, battleId, response))
        return;

    std::shared_ptr<BattleSession> session;
    {
        std::lock_guard<std::mutex> lock(battlesMutex_);
        auto it = battles_.find(battleId);
        if (it != battles_.end())
            session = it->second;
    }
    if (!session)
    {
        response["error"] = "battle not found";
        return;
    }

    response["ok"] = true;
    response["state"] = session->ToJson();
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

// 解析 battle_id：接受非零的字符串或数字。
bool BattleService::ParseBattleId(const nlohmann::json &request, std::uint64_t &battleId,
                                  nlohmann::json &response) const
{
    if (!ParseUint64(request, "battle_id", battleId) || battleId == 0)
    {
        response["error"] = "invalid battle_id";
        return false;
    }
    return true;
}

std::shared_ptr<BattleSession> BattleService::FindBattle(std::uint64_t battleId) const
{
    std::lock_guard<std::mutex> lock(battlesMutex_);
    auto it = battles_.find(battleId);
    if (it == battles_.end())
        return nullptr;
    return it->second;
}
} // namespace game
