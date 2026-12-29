#!/usr/bin/env bash
# ============================================================================
# 一次性安装本项目需要的第三方运行/开发依赖（全部装在项目自己的 .deps 里，
# 不需要 sudo）：
#   1. Redis 7.4.1（服务器 + redis-cli）；
#   2. hiredis（Redis C 客户端，编进 Redis 源码包）；
#   3. MariaDB 11.4.14 二进制包（服务器 + 客户端 + libmariadb）。
# 需要系统里已经有：gcc/g++/make、Java/ZooKeeper（本脚本不负责 ZooKeeper）。
# ============================================================================
set -euo pipefail

# 项目根目录（脚本位于 scripts/ 下）。
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# 第三方依赖目录。
DEPS="$ROOT/.deps"
# 创建目录。
mkdir -p "$DEPS"

# ---------------- Redis + hiredis ----------------
# 进入依赖目录。
cd "$DEPS"
# 没有 Redis 源码包就下载。
if [ ! -f redis-7.4.1.tar.gz ]; then
  curl -L --retry 3 -o redis-7.4.1.tar.gz https://download.redis.io/releases/redis-7.4.1.tar.gz
fi
# 重新解压，保证目录干净。
rm -rf redis-7.4.1
# 解压。
tar xzf redis-7.4.1.tar.gz
# 编译 Redis。
cd redis-7.4.1
make -j"$(nproc)" BUILD_TLS=no >/tmp/redis-build.log 2>&1
# 安装到 .deps/local。
make PREFIX="$DEPS/local" install >/tmp/redis-install.log 2>&1
# 编译 hiredis（Redis 源码自带 deps/hiredis）。
make -C deps/hiredis -j"$(nproc)" >/tmp/hiredis-build.log 2>&1
# 安装 hiredis 头文件和库到 .deps/local。
make -C deps/hiredis PREFIX="$DEPS/local" install >/tmp/hiredis-install.log 2>&1
echo "[完成] Redis + hiredis 已安装到 $DEPS/local"

# ---------------- MariaDB ----------------
# 回到依赖目录。
cd "$DEPS"
# 没有 MariaDB 压缩包就下载（清华镜像）。
if [ ! -f mariadb-11.4.14-linux-systemd-x86_64.tar.gz ]; then
  curl -L --retry 3 -o mariadb-11.4.14-linux-systemd-x86_64.tar.gz \
    https://mirrors.tuna.tsinghua.edu.cn/mariadb/mariadb-11.4.14/bintar-linux-systemd-x86_64/mariadb-11.4.14-linux-systemd-x86_64.tar.gz
fi
# 重新解压。
rm -rf mariadb-11.4.14-linux-systemd-x86_64
# 解压。
tar xzf mariadb-11.4.14-linux-systemd-x86_64.tar.gz
# MariaDB 目录。
MDB="$DEPS/mariadb-11.4.14-linux-systemd-x86_64"
# 数据目录。
DATA="$ROOT/runtime/mysql-data"
# 重新初始化数据库。
rm -rf "$DATA"
mkdir -p "$DATA"
# 初始化数据目录：root 使用普通密码认证（空密码），方便本地学习。
"$MDB/scripts/mariadb-install-db" \
  --basedir="$MDB" \
  --datadir="$DATA" \
  --auth-root-authentication-method=normal \
  --skip-test-db >/tmp/mariadb-init.log 2>&1
echo "[完成] MariaDB 已解压并初始化到 $DATA"

# 最终提示。
echo "依赖安装完成。下一步：bash scripts/env_up.sh && bash scripts/start_all.sh"
