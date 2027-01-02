#pragma once

#include <cstdint>
#include <string>

namespace game
{
// 排行榜分片数量。没有改配置时默认使用单 ZSet 兼容旧数据和旧接口。
constexpr int kDefaultRankShardCount = 1;

// 根据玩家名生成稳定的分片编号。
// 不能用 std::hash，因为不同平台和进程版本的哈希实现不保证一致。
inline int RankShardIndex(const std::string &player, int shardCount = kDefaultRankShardCount)
{
    if (shardCount <= 1)
        return 0;
    std::uint64_t hash = 1469598103934665603ULL;
    for (const char ch : player)
    {
        hash ^= static_cast<unsigned char>(ch);
        hash *= 1099511628211ULL;
    }
    return static_cast<int>(hash % static_cast<std::uint64_t>(shardCount));
}

// 分片榜单 key 统一采用 leaderboard:shard:N；
// 单分片模式仍使用原来的 leaderboard，避免破坏已有数据。
inline std::string RankShardKey(const std::string &baseKey, int shardIndex, int shardCount)
{
    if (shardCount <= 1)
        return baseKey;
    return baseKey + ":shard:" + std::to_string(shardIndex);
}

// 为玩家选择榜单 key。
inline std::string RankKeyForPlayer(const std::string &baseKey, const std::string &player,
                                    int shardCount)
{
    return RankShardKey(baseKey, RankShardIndex(player, shardCount), shardCount);
}
} // namespace game
