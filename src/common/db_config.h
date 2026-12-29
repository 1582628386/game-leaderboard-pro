#pragma once

// ============================================================================
// 数据库和 Redis 的连接参数集中放在这里。
// 学习时改这一处就能让所有服务使用新的地址/端口/库名。
// 真实项目更推荐放在配置文件或环境变量里。
// ============================================================================

namespace game
{
// ---------------- MySQL / MariaDB ----------------

// MySQL 监听的主机地址。
inline constexpr const char *kMysqlHost = "127.0.0.1";
// MySQL 端口。
inline constexpr int kMysqlPort = 3306;
// MySQL 用户名（本学习项目用 root、空密码，方便本地启动）。
inline constexpr const char *kMysqlUser = "root";
// MySQL 密码（空字符串表示没有密码）。
inline constexpr const char *kMysqlPassword = "";
// 要使用的数据库名。
inline constexpr const char *kMysqlDatabase = "game_leaderboard";
// MySQL 连接池里预先建立的连接数量。
inline constexpr int kMysqlPoolSize = 4;

// ---------------- Redis ----------------

// Redis 监听的主机地址。
inline constexpr const char *kRedisHost = "127.0.0.1";
// Redis 端口。
inline constexpr int kRedisPort = 6379;
// Redis 连接池里预先建立的连接数量。
inline constexpr int kRedisPoolSize = 4;

// 排行榜在 Redis 中的有序集合（ZSET）键名。
inline constexpr const char *kRedisLeaderboardKey = "leaderboard";
// 在线玩家在 Redis 中的集合（SET）键名。
inline constexpr const char *kRedisOnlineKey = "online_players";
} // namespace game
