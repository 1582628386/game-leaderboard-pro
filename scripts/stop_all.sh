#!/usr/bin/env bash
# ============================================================================
# 停止全部业务进程（不停止 Redis / MariaDB / ZooKeeper）。
# ============================================================================
set -euo pipefail

# 逐个按进程名停止。
for name in game_gateway login_server rank_server battle_server; do
  # pkill -x 精确匹配进程名，不存在时忽略错误。
  pkill -x "$name" 2>/dev/null || true
done

# 等进程退出。
sleep 1

# 显示是否还有残留。
echo "剩余业务进程："
ps -eo pid,cmd | grep "build/bin" | grep -v grep || true
