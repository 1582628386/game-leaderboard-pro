#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "battle/battle_sim.h"
#include "common/mysql_pool.h"
#include "service/service.h"

// ============================================================================
// 战斗服：一个独立的 RPC 服务，专门模拟“打一局随机战斗拿分数”。
// 它不管理连接、不维护排行榜，只负责：
//   1. 创建战斗会话并保存双方玩家；
//   2. 按帧号接收输入，处理乱序窗口；
//   3. 生成服务端权威帧，并缓存最近三帧供补发；
//   4. 战斗结束后把结果写入 battle_log，由网关提交排行榜。
// 旧版 Fight 方法保留兼容。
// ============================================================================
// 战斗服：一个独立的 RPC 服务，专门模拟“打一局随机战斗拿分数”。
// 新的帧同步战斗流程支持：
//   1. 创建战斗会话并保存双方玩家；
//   2. 按帧号接收输入，处理乱序窗口；
//   3. 生成服务端权威帧，并缓存最近三帧供补发；
//   4. 战斗结束后把结果写入 battle_log，由网关提交排行榜。
// 旧版随机生成分数、记录 battle_log 并返回给网关的 Fight 方法保留兼容。
// ============================================================================
namespace game
{
class BattleService : public cookrpc::Service
{
public:
    // 注入 MySQL 连接池（战斗记录需要落库）。
    explicit BattleService(MysqlPool &mysql);

    // 服务名。
    std::string GetServiceName() const override { return "battle_service"; }

    // RPC 分发入口。
    bool HandleRequest(const std::string &method, const std::string &args,
                       std::string &result) override;

private:
    // 处理 Start 方法：创建一场帧同步战斗。
    void HandleStart(const nlohmann::json &request, nlohmann::json &response);

    // 处理 Input 方法：提交一帧玩家输入并推进连续帧。
    void HandleInput(const nlohmann::json &request, nlohmann::json &response);

    // 处理 FrameRequest 方法：从最近三帧缓存补发指定帧。
    void HandleFrameRequest(const nlohmann::json &request, nlohmann::json &response);

    // 处理 State 方法：返回当前战斗状态和最近缓存帧。
    void HandleState(const nlohmann::json &request, nlohmann::json &response);

    // 处理 Fight 方法（旧版兼容）。
    void HandleFight(const nlohmann::json &request, nlohmann::json &response);

    // 解析并校验 battle_id。
    bool ParseBattleId(const nlohmann::json &request, std::uint64_t &battleId,
                       nlohmann::json &response) const;

    // 按 battle_id 查找战斗会话。
    std::shared_ptr<BattleSession> FindBattle(std::uint64_t battleId) const;

    // 战斗服使用的 MySQL 连接池。
    MysqlPool &mysql_;

    // 保护 battles_ 的生命周期和多线程访问。
    mutable std::mutex battlesMutex_;

    // battle_id -> 战斗会话。
    std::unordered_map<std::uint64_t, std::shared_ptr<BattleSession>> battles_;

    // 下一场战斗的 ID 生成器。
    std::uint64_t nextBattleId_;
};
} // namespace game
