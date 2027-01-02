-- 创建项目使用的数据库。
CREATE DATABASE IF NOT EXISTS game_leaderboard
  DEFAULT CHARACTER SET utf8mb4
  COLLATE utf8mb4_general_ci;

-- 切换到该项目数据库。
USE game_leaderboard;

-- 玩家表：登录服使用。
-- 只保存身份和登录时间；排行榜成绩放在 player_scores。
CREATE TABLE IF NOT EXISTS players (
  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
  name VARCHAR(64) NOT NULL,
  created_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP,
  last_login_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP,
  PRIMARY KEY (id),
  UNIQUE KEY uk_players_name (name)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- 玩家最高分表：排行榜服的持久化数据。
-- best_score 是历史最高分，只增不减。
CREATE TABLE IF NOT EXISTS player_scores (
  name VARCHAR(64) NOT NULL,
  best_score BIGINT NOT NULL DEFAULT 0,
  updated_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
  PRIMARY KEY (name)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- 排行榜补偿表：MySQL 写成功但 Redis 写失败时记录玩家，后台任务重试。
CREATE TABLE IF NOT EXISTS player_scores_dirty (
  name VARCHAR(64) NOT NULL,
  retry_count INT NOT NULL DEFAULT 0,
  created_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP,
  updated_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP,
  PRIMARY KEY (name),
  KEY idx_rank_dirty_updated (updated_at)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

-- 战斗日志表：战斗服使用。
-- 每次 Fight 写一条，用于演示 MySQL 写入和连接池。
CREATE TABLE IF NOT EXISTS battle_log (
  id BIGINT UNSIGNED NOT NULL AUTO_INCREMENT,
  player VARCHAR(64) NOT NULL,
  score INT NOT NULL,
  created_at TIMESTAMP NOT NULL DEFAULT CURRENT_TIMESTAMP,
  PRIMARY KEY (id),
  KEY idx_battle_player (player)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
