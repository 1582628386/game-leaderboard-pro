#!/usr/bin/env bash
# ============================================================================
# 启动全部业务进程（先确保基础设施已通过 scripts/env_up.sh 启动）：
#   login_server / rank_server / battle_server / game_gateway。
# 每个进程的日志放在 runtime/*.out，pid 放在 runtime/pids/*.pid。
# ============================================================================
set -euo pipefail

# 项目根目录。
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# 切到项目根目录，配置里的相对路径才能找到。
cd "$ROOT"

# 创建运行目录。
mkdir -p runtime/pids logs

# 先停掉可能残留的同名进程（pkill -x 只按进程名匹配，不会误杀本脚本）。
for name in login_server rank_server battle_server game_gateway; do
  pkill -x "$name" 2>/dev/null || true
done
# 等旧进程退出。
sleep 1

# 启动登录服，记录 pid。
nohup ./build/bin/login_server config/login_server.json > runtime/login.out 2>&1 &
echo $! > runtime/pids/login.pid

# 启动排行榜服（v1），记录 pid。
nohup ./build/bin/rank_server config/rank_server.json > runtime/rank.out 2>&1 &
echo $! > runtime/pids/rank.pid

# 启动战斗服，记录 pid。
nohup ./build/bin/battle_server config/battle_server.json > runtime/battle.out 2>&1 &
echo $! > runtime/pids/battle.pid

# 等三个 RPC 服务向 ZooKeeper 注册完成。
sleep 3

# 启动网关（端口 9001，4 个 IO 线程）。
nohup ./build/bin/game_gateway 9001 4 > runtime/gateway.out 2>&1 &
echo $! > runtime/pids/gateway.pid

# 等网关开始监听。
sleep 2

# 打印当前进程。
echo "已启动："
ps -eo pid,cmd | grep "build/bin" | grep -v grep
