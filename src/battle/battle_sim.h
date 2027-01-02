#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace game
{
// 一个逻辑帧里某个玩家的操作。
struct BattleInput
{
    // 服务端校验后使用玩家名作为稳定标识。
    std::string player;
    // 0 表示攻击，1 表示技能，2 表示防御。
    int action = 0;
    // 技能或攻击目标。
    std::string target;
};

// 服务端生成并广播的权威逻辑帧。
struct BattleFrame
{
    std::uint64_t battleId = 0;
    std::uint32_t frameId = 0;
    std::uint32_t tick = 0;
    std::vector<BattleInput> inputs;
    std::int64_t scoreA = 0;
    std::int64_t scoreB = 0;
    std::uint64_t checksum = 0;
};

nlohmann::json MakeFrameJson(const BattleFrame &frame);

// 按帧号排序的输入窗口，同时保存最近三个已生成帧，供客户端补发。
class BattleSession
{
public:
    static constexpr size_t kRedundantFrames = 3;
    static constexpr std::uint32_t kMaxPendingFrames = 16;

    BattleSession(std::string playerA, std::string playerB, std::uint64_t seed);

    std::string playerA() const { return playerA_; }
    std::string playerB() const { return playerB_; }
    std::uint64_t battleId() const { return battleId_; }
    std::uint32_t nextFrameId() const { return nextFrameId_; }
    std::uint32_t startedAt() const { return startedAt_; }
    std::int64_t scoreA() const { return scoreA_; }
    std::int64_t scoreB() const { return scoreB_; }
    std::uint64_t checksum() const { return checksum_; }
    bool Finished() const { return finished_; }

    // 接受一帧输入；帧号不连续时先缓存。
    bool SubmitInput(std::uint32_t frameId, const BattleInput &input, std::string &error);

    // 推进所有已经连续的帧，并为每个新帧生成回包。
    bool Advance(std::vector<BattleFrame> &frames, std::string &error);

    // 查询最近缓存中的某一帧，用于 FRAME_REQ 补发。
    bool FindFrame(std::uint32_t frameId, BattleFrame &frame) const;

    // 最近缓存帧的 JSON 表示。
    nlohmann::json ToJson() const;

private:
    void ExecuteFrame(const std::vector<BattleInput> &inputs);
    void AppendRecent(const BattleFrame &frame);

    std::string playerA_;
    std::string playerB_;
    std::uint64_t battleId_;
    std::uint64_t seed_;
    std::uint32_t startedAt_;
    std::uint32_t nextFrameId_ = 0;
    std::int64_t scoreA_ = 1000;
    std::int64_t scoreB_ = 1000;
    std::uint64_t checksum_;
    bool finished_ = false;
    std::map<std::uint32_t, std::vector<BattleInput>> pending_;
    std::deque<BattleFrame> recent_;
};
} // namespace game
