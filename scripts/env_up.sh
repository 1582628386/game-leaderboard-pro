#!/usr/bin/env bash
# ============================================================================
# 启动基础设施：
#   - 检查 ZooKeeper 是否已运行；
#   - 启动 Redis（.deps/local/bin/redis-server）；
#   - 启动 MariaDB（.deps 里的二进制包）；
#   - 执行 sql/init.sql 建库建表。
# 使用前请先执行 scripts/setup_deps.sh 准备好 .deps。
# ============================================================================
set -euo pipefail

# 项目根目录。
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# 依赖目录。
DEPS="$ROOT/.deps"
# Redis 可执行文件。
REDIS="$DEPS/local/bin/redis-server"
# Redis 客户端。
REDIS_CLI="$DEPS/local/bin/redis-cli"
# MariaDB 目录。
MDB="$DEPS/mariadb-11.4.14-linux-systemd-x86_64"
# MariaDB 数据目录。
DATA="$ROOT/runtime/mysql-data"

# 创建运行目录。
mkdir -p "$ROOT/runtime/redis" "$ROOT/runtime/mysql-data" "$ROOT/runtime/pids"

# 检查依赖是否已安装。
if [ ! -x "$REDIS" ] || [ ! -x "$MDB/bin/mariadbd" ]; then
  echo "缺少依赖，请先执行：bash scripts/setup_deps.sh"
  exit 1
fi

# 检查 ZooKeeper 端口 2181 是否可连接。
if ! timeout 2 bash -c 'echo > /dev/tcp/127.0.0.1/2181' 2>/dev/null; then
  echo "ZooKeeper 未运行。请先启动一个 ZooKeeper（端口 2181），例如："
  echo "  sudo /usr/share/zookeeper/bin/zkServer.sh start"
  exit 1
fi
echo "[OK] ZooKeeper 2181 可连接"

# 如果 Redis 没在跑，就启动它。
if ! "$REDIS_CLI" -h 127.0.0.1 -p 6379 ping >/dev/null 2>&1; then
  "$REDIS" --daemonize yes --port 6379 --bind 127.0.0.1 \
    --dir "$ROOT/runtime/redis" --appendonly no \
    --logfile "$ROOT/runtime/redis.log"
  # 等 Redis 起来。
  sleep 1
fi
echo "[OK] Redis 6379 可连接"

# 如果 MariaDB 没在跑，就启动它。
if ! "$MDB/bin/mariadb-admin" --socket="$ROOT/runtime/mysql.sock" -uroot ping >/dev/null 2>&1; then
  # 后台启动 mariadbd。
  nohup "$MDB/bin/mariadbd" \
    --basedir="$MDB" \
    --datadir="$DATA" \
    --socket="$ROOT/runtime/mysql.sock" \
    --pid-file="$ROOT/runtime/mysql.pid" \
    --port=3306 \
    --bind-address=127.0.0.1 \
    > "$ROOT/runtime/mysql.log" 2>&1 &

  # 最多等 30 秒，直到 ping 成功。
  for _ in $(seq 1 60); do
    if "$MDB/bin/mariadb-admin" --socket="$ROOT/runtime/mysql.sock" -uroot ping >/dev/null 2>&1; then
      break
    fi
    sleep 0.5
  done
fi

# 再确认一次 MariaDB 可用。
if ! "$MDB/bin/mariadb-admin" --socket="$ROOT/runtime/mysql.sock" -uroot ping >/dev/null 2>&1; then
  echo "MariaDB 启动失败，请查看 $ROOT/runtime/mysql.log"
  exit 1
fi
echo "[OK] MariaDB 3306 可连接"

# 建库建表（幂等，可以重复执行）。
"$MDB/bin/mariadb" --batch -h127.0.0.1 -P3306 -uroot < "$ROOT/sql/init.sql" 2>/dev/null
echo "[OK] 数据库 game_leaderboard 已初始化"
