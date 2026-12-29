#pragma once

#include <string>

#include <nlohmann/json.hpp>

#include "common/mysql_pool.h"
#include "service/service.h"

// ============================================================================
// 战斗服：一个独立的 RPC 服务，专门模拟“打一局随机战斗拿分数”。
// 它不管理连接、不维护排行榜，只负责：
//   1. 随机生成一个分数；
//   2. 把这场战斗记录写入 MySQL 的 battle_log；
//   3. 把分数返回给网关，由网关再决定要不要提交排行榜。
// ============================================================================

namespace game
{
class BattleService : public cookrpc::Service
{
public:
    // 注入 MySQL 连接池（战斗记录需要落库）。
    explicit BattleService(MysqlPool &mysql) : mysql_(mysql) {}

    // 服务名。
    std::string GetServiceName() const override { return "battle_service"; }

    // RPC 分发入口。
    bool HandleRequest(const std::string &method, const std::string &args,
                       std::string &result) override;

private:
    // 处理 Fight 方法。
    void HandleFight(const nlohmann::json &request, nlohmann::json &response);

    // 战斗服使用的 MySQL 连接池。
    MysqlPool &mysql_;
};
} // namespace game
