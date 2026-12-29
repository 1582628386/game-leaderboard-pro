#!/usr/bin/env bash
# ============================================================================
# 排行榜服的“非闪断更新”演示（手动版）：
#   1. 在 9112 端口启动 rank v2（注册到同一个 ZooKeeper 服务路径）；
#   2. 等 v2 注册完成并开始监听；
#   3. 给 v1 发 SIGTERM，让它优雅关闭（ZooKeeper 临时节点会消失）；
#   4. 网关保持与玩家的长连接，后续 RPC 自动重连到 v2。
# 注意：本脚本只做一次 v1 -> v2 的滚动；想恢复 v1 请执行 scripts/start_all.sh。
# ============================================================================
set -euo pipefail

# 项目根目录。
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# 切到项目根目录。
cd "$ROOT"

# 创建运行目录。
mkdir -p runtime/pids

# 检查 v1 是否在运行。
if [ ! -f runtime/pids/rank.pid ] || ! kill -0 "$(cat runtime/pids/rank.pid)" 2>/dev/null; then
  echo "rank v1 未在运行，请先执行 scripts/start_all.sh"
  exit 1
fi

# 启动 v2，日志写到 rank_v2.out。
nohup ./build/bin/rank_server config/rank_server_v2.json > runtime/rank_v2.out 2>&1 &
# 记录 v2 的 pid。
V2_PID=$!
echo "$V2_PID" > runtime/pids/rank_v2.pid

# 等待 v2 真正启动成功（日志里出现“RPC 服务启动”）。
for _ in $(seq 1 60); do
  if grep -q "RPC 服务启动" runtime/rank_v2.out 2>/dev/null; then
    break
  fi
  sleep 0.5
done

# 再检查 v2 进程还活着。
if ! kill -0 "$V2_PID" 2>/dev/null; then
  echo "rank v2 启动失败，请查看 runtime/rank_v2.out"
  exit 1
fi

# 优雅停止 v1。
V1_PID="$(cat runtime/pids/rank.pid)"
kill -TERM "$V1_PID" 2>/dev/null || true
echo "已通知 rank v1 退出（pid=$V1_PID），新请求将由 rank v2 处理"

# 把当前 rank pid 更新为 v2，方便后续 stop 脚本。
echo "$V2_PID" > runtime/pids/rank.pid
