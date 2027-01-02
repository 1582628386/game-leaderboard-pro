#include "battle_sim.h"

#include <algorithm>
#include <chrono>
#include <limits>

namespace game
{
namespace
{
// 简单稳定的 64 位混合函数，避免依赖平台 std::hash 的实现差异。
std::uint64_t Mix(std::uint64_t value)
{
    value += 0x9e3779b97f4a7c15ULL;
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

std::uint64_t NextRandom(std::uint64_t &state)
{
    state = Mix(state + 0x9e3779b97f4a7c15ULL);
    return state;
}
} // namespace

nlohmann::json MakeFrameJson(const BattleFrame &frame)
{
    nlohmann::json out = nlohmann::json{
        {"battle_id", std::to_string(frame.battleId)},
        {"frame_id", frame.frameId},
        {"tick", frame.tick},
        {"score_a", frame.scoreA},
        {"score_b", frame.scoreB},
        {"checksum", frame.checksum},
        {"inputs", nlohmann::json::array()},
    };
    for (const auto &input : frame.inputs)
    {
        out["inputs"].push_back(
            {{"player", input.player}, {"action", input.action}, {"target", input.target}});
    }
    return out;
}

BattleSession::BattleSession(std::string playerA, std::string playerB, std::uint64_t seed)
    : playerA_(std::move(playerA)),
      playerB_(std::move(playerB)),
      battleId_(seed ^ 0xA5A5A5A5A5A5A5A5ULL),
      seed_(seed),
      startedAt_(static_cast<std::uint32_t>(
          std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::steady_clock::now().time_since_epoch())
              .count())),
      checksum_(seed)
{
}

bool BattleSession::SubmitInput(std::uint32_t frameId, const BattleInput &input,
                                std::string &error)
{
    if (frameId < nextFrameId_)
    {
        error = "frame already processed, use FRAME_REQ to resend";
        return false;
    }
    if (frameId > nextFrameId_ + kMaxPendingFrames)
    {
        error = "frame is outside the reorder window";
        return false;
    }
    if (input.player != playerA_ && input.player != playerB_)
    {
        error = "player does not belong to this battle";
        return false;
    }
    if (input.action < 0 || input.action > 2)
    {
        error = "action must be 0, 1 or 2";
        return false;
    }
    if (input.target != playerA_ && input.target != playerB_ && input.target != "both")
    {
        error = "invalid target";
        return false;
    }

    auto &bucket = pending_[frameId];
    const auto duplicate = std::find_if(
        bucket.begin(), bucket.end(),
        [&](const BattleInput &existing) { return existing.player == input.player; });
    if (duplicate != bucket.end())
    {
        error = "duplicate input for player in this frame";
        return false;
    }
    bucket.push_back(input);
    return true;
}

bool BattleSession::Advance(std::vector<BattleFrame> &frames, std::string &error)
{
    error.clear();
    while (true)
    {
        auto it = pending_.find(nextFrameId_);
        if (it == pending_.end())
            break;

        const std::vector<BattleInput> inputs = it->second;
        ExecuteFrame(inputs);
        pending_.erase(it);

        BattleFrame frame;
        frame.battleId = battleId_;
        frame.frameId = nextFrameId_;
        frame.tick = startedAt_ + nextFrameId_;
        frame.inputs = inputs;
        frame.scoreA = scoreA_;
        frame.scoreB = scoreB_;
        frame.checksum = checksum_;
        AppendRecent(frame);
        frames.push_back(frame);
        ++nextFrameId_;

        if (scoreA_ <= 0 || scoreB_ <= 0)
        {
            finished_ = true;
            break;
        }
    }
    return finished_ || !frames.empty();
}

bool BattleSession::FindFrame(std::uint32_t frameId, BattleFrame &frame) const
{
    for (const auto &candidate : recent_)
    {
        if (candidate.frameId == frameId)
        {
            frame = candidate;
            return true;
        }
    }
    return false;
}

void BattleSession::ExecuteFrame(const std::vector<BattleInput> &inputs)
{
    std::vector<BattleInput> ordered = inputs;
    std::sort(ordered.begin(), ordered.end(),
              [](const BattleInput &left, const BattleInput &right)
              {
                  if (left.player != right.player)
                      return left.player < right.player;
                  return left.action < right.action;
              });

    std::uint64_t frameState = checksum_;
    for (const auto &input : ordered)
    {
        const bool fromA = input.player == playerA_;
        std::uint64_t randomState = seed_ ^
                                    (static_cast<std::uint64_t>(nextFrameId_) << 32) ^
                                    Mix(static_cast<std::uint64_t>(input.action));
        const std::uint64_t roll = NextRandom(randomState);
        const int damage = 40 + static_cast<int>(roll % 61) + input.action * 25;
        if (input.action == 2)
            continue;
        if (fromA)
            scoreB_ = std::max<std::int64_t>(0, scoreB_ - damage);
        else
            scoreA_ = std::max<std::int64_t>(0, scoreA_ - damage);
        frameState = Mix(frameState ^ (static_cast<std::uint64_t>(damage) << 8) ^
                         static_cast<std::uint64_t>(input.action));
    }
    checksum_ = frameState;
}

void BattleSession::AppendRecent(const BattleFrame &frame)
{
    recent_.push_back(frame);
    while (recent_.size() > kRedundantFrames)
        recent_.pop_front();
}

nlohmann::json BattleSession::ToJson() const
{
    nlohmann::json out;
    out["battle_id"] = std::to_string(battleId_);
    out["player_a"] = playerA_;
    out["player_b"] = playerB_;
    out["next_frame"] = nextFrameId_;
    out["score_a"] = scoreA_;
    out["score_b"] = scoreB_;
    out["checksum"] = checksum_;
    out["finished"] = finished_;
    out["pending_frames"] = pending_.size();
    out["recent_frames"] = nlohmann::json::array();
    for (const auto &frame : recent_)
        out["recent_frames"].push_back(MakeFrameJson(frame));
    return out;
}

} // namespace game
