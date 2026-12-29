# game-leaderboard-pro

基于 **muduo + 自研 RPC 框架 + Redis / MySQL + ZooKeeper** 的多进程游戏排行榜学习项目。

项目把单进程的排行榜服务拆成接入层、登录服务、排行榜服务和战斗服务，用来练习长连接网络编程、RPC 调服务、服务注册发现、连接池、数据库持久化，以及不中断玩家连接的**业务服务滚动更新**。

> 代码中的注释写得比较详细，适合按调用链逐步阅读。第一次看建议先读 [READING_ORDER.md](READING_ORDER.md)，再对照本文件理解整体结构。

## 特性

- 基于 muduo 的 TCP 网关，支持多客户端长连接和按行文本协议
- 登录、排行榜、战斗三个独立 RPC 服务，通过 ZooKeeper 注册和发现
- Redis 保存排行榜 ZSET 和在线玩家集合，MySQL 持久化玩家、成绩和战斗日志
- Redis / MySQL 连接池封装
- 支持 `HELLO`、`SUBMIT`、`TOP`、`RANK`、`BATTLE`、`WHO`、`INFO`、`PING`、`HELP`、`QUIT`
- 支持排行榜服务滚动更新：网关和玩家连接不需要断开
- 包含基础冒烟测试和不断连接滚动更新演示脚本

## 系统架构

```text
玩家客户端
   │ TCP 长连接（换行分隔文本协议）
   ▼
game_gateway（muduo，端口 9001）
   │ 通过 cookrpc 发起 RPC
   ├──▶ login_server（端口 9101，login_service）
   │        ├─ Redis：online_players
   │        └─ MySQL：players
   ├──▶ rank_server（端口 9102，rank_service）
   │        ├─ Redis：leaderboard ZSET
   │        └─ MySQL：player_scores
   └──▶ battle_server（端口 9103，battle_service）
            └─ MySQL：battle_log
```

ZooKeeper 地址默认为 `127.0.0.1:2181`，三个业务服务注册在 `/cookrpc/<service_name>` 下，网关通过服务发现找到后端实例。

各部分职责：

- **game_gateway**：维护 TCP 长连接、拆行、解析指令、校验参数并转发 RPC
- **login_server**：处理玩家登录、在线状态和退出
- **rank_server**：处理成绩提交、排行榜查询、名次和统计
- **battle_server**：生成一次随机战斗分数并记录战斗日志
- **Redis / MySQL 连接池**：位于 `src/common/`，每个服务进程独立持有

## 快速开始

建议在 Linux 环境（例如 Ubuntu / WSL）中构建和运行。

### 1. 准备依赖

```bash
bash scripts/setup_deps.sh
```

脚本会在项目目录的 `.deps/` 下准备 Redis、hiredis 和 MariaDB 等依赖，不需要 `sudo`。系统还需要有 gcc/g++、make、Java 和 ZooKeeper。

### 2. 启动 ZooKeeper

确认 ZooKeeper 已监听 2181 端口，例如：

```bash
/usr/share/zookeeper/bin/zkServer.sh start
```

### 3. 启动 Redis 和 MariaDB

```bash
bash scripts/env_up.sh
```

该脚本会检查 ZooKeeper 连接、启动基础设施，并执行 `sql/init.sql` 建库建表。

### 4. 编译

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
```

默认从 `$HOME/muduo-core` 和 `$HOME/rpc-tutorial` 读取依赖源码。如果路径不同，可以覆盖：

```bash
cmake -S . -B build \
  -DMUDUO_CORE_DIR=/path/to/muduo-core \
  -DRPC_TUTORIAL_DIR=/path/to/rpc-tutorial
```

### 5. 启动服务

```bash
bash scripts/start_all.sh
```

会启动 `login_server`、`rank_server`、`battle_server` 和 `game_gateway`。日志写入 `runtime/*.out`，PID 写入 `runtime/pids/*.pid`。

### 6. 测试

```bash
python3 tests/smoke.py
```

也可以手动连接：

```bash
nc 127.0.0.1 9001
```

支持的指令：

```text
HELLO 玩家名       绑定玩家到当前连接
BATTLE             随机战斗一次，并自动提交成绩
SUBMIT 分数        手动提交成绩（只保留历史最高分）
TOP [N]            查看前 N 名
RANK [玩家名]      查看名次（不填名字查自己）
WHO                查看在线玩家
INFO               查看统计
PING / HELP / QUIT
```

## 非闪断滚动更新

项目的重点是：**接入层不断，替换后面的业务服务**。

- 玩家的 TCP 长连接只连到 `game_gateway`
- 登录 / 排行榜 / 战斗服务是独立 RPC 进程，注册在 ZooKeeper
- 更新业务服务时，先启动新实例注册到同一个服务路径，再让旧实例优雅退出
- 网关调用失败时会重连并从 ZooKeeper 获取最新实例列表
- 网关进程和玩家连接保持不变

自动演示：

```bash
python3 tests/live_update.py
```

手动演示：

```bash
bash scripts/rolling_update_rank.sh
```

脚本启动新版本后停止旧版本，再用同一连接验证后续查询和战斗请求仍然可用。

> 当前实现覆盖业务服务的滚动更新。网关本身的高可用、连接迁移和客户端重连令牌没有作为本项目重点，相关思路见 [TODO.md](TODO.md)。

## 目录结构

```text
game-leaderboard-pro/
├── CMakeLists.txt                 # 构建脚本，接入 muduo-core 和 rpc-tutorial
├── README.md
├── READING_ORDER.md               # 建议的阅读和运行顺序
├── TODO.md                        # 后续练习方向
├── config/                        # 服务和 RPC 配置文件
├── scripts/
│   ├── setup_deps.sh              # 安装 Redis / hiredis / MariaDB 依赖
│   ├── env_up.sh                  # 启动 Redis / MariaDB 并初始化表
│   ├── env_down.sh                # 停止基础设施
│   ├── start_all.sh               # 启动四个业务进程
│   ├── stop_all.sh                # 停止四个业务进程
│   └── rolling_update_rank.sh     # 排行榜服务滚动更新演示
├── sql/init.sql                   # MySQL 建库建表
├── src/
│   ├── common/                    # 连接池、RPC 服务启动器、配置和校验
│   ├── gateway/                   # muduo TCP 网关
│   ├── login/                     # 登录 RPC 服务
│   ├── rank/                      # 排行榜 RPC 服务
│   └── battle/                    # 战斗 RPC 服务
└── tests/
    ├── smoke.py                   # 基础指令测试
    └── live_update.py             # 不中断连接的滚动更新演示
```

## 数据模型

### MySQL

```sql
players(id, name UNIQUE, created_at, last_login_at)
player_scores(name PK, best_score, updated_at)
battle_log(id PK, player, score, created_at)
```

### Redis

- `leaderboard`：ZSET，member 为玩家名，score 为历史最高分
- `online_players`：SET，保存当前在线玩家名

排行榜服务启动时会执行 `SyncFromMysql()`，把 MySQL 中的 `player_scores` 补写进 Redis，避免 Redis 数据丢失后榜单为空。

## 已知简化与学习点

1. 当前 RPC 调用是同步的，可能阻塞网关 IO 线程；生产环境建议移到工作线程池
2. MySQL 写 Redis 不是分布式事务，当前以 MySQL 为准
3. 网关异常退出时，Redis 在线集合可能残留记录
4. 网关自身仍是单点，项目重点是业务层滚动更新
5. SQL 目前使用 `mysql_real_escape_string` 转义，生产环境建议使用预编译语句
6. RPC 服务名、ZooKeeper 路径和客户端配置需要保持一致

更完整的实现说明和后续练习见 [TODO.md](TODO.md)。

## 相关项目

- [rpc-tutorial](https://github.com/1582628386/rpc-tutorial)：本项目使用的 C++17 教学型 RPC 框架
- [muduo-core](https://github.com/1582628386/muduo-core)：本项目使用的 muduo 核心网络库

## 许可证

本仓库目前未指定开源许可证。使用、修改或分发代码前请联系作者确认。
