#!/usr/bin/env bash
# ============================================================================
# 停止本项目启动的 Redis 和 MariaDB（ZooKeeper 不处理，避免影响别的东西）。
# ============================================================================
set -euo pipefail

# 项目根目录。
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# 依赖目录。
DEPS="$ROOT/.deps"
# Redis 客户端。
REDIS_CLI="$DEPS/local/bin/redis-cli"
# MariaDB 目录。
MDB="$DEPS/mariadb-11.4.14-linux-systemd-x86_64"

# 关闭 Redis。
if "$REDIS_CLI" -h 127.0.0.1 -p 6379 ping >/dev/null 2>&1; then
  "$REDIS_CLI" -h 127.0.0.1 -p 6379 shutdown nosave >/dev/null 2>&1 || true
  echo "[OK] Redis 已关闭"
fi

# 通过 socket 关闭 MariaDB。
if "$MDB/bin/mariadb-admin" --socket="$ROOT/runtime/mysql.sock" -uroot ping >/dev/null 2>&1; then
  "$MDB/bin/mariadb-admin" --socket="$ROOT/runtime/mysql.sock" -uroot shutdown >/dev/null 2>&1 || true
  echo "[OK] MariaDB 已关闭"
fi
