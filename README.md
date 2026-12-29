# game-leaderboard-pro

这是一个从 `~/muduo-core/learn/step_10_final.cc`（一个单进程 muduo 排行榜服务）拆出来的**学习型多进程项目**，用来练习：

- TCP 长连接接入层（muduo）与业务逻辑分离；
- 用你自己的 RPC 框架（`~/rpc-tutorial`）做服务调用和 ZooKeeper 服务发现；
- Redis + MySQL 两套数据库，并封装连接池；
- 登录网关、登录服、排行榜服、战斗服四类进程；
- **非闪断更新**：网关不断开玩家连接，只滚动更新后面的业务服务。

> 代码注释按“每一段有意义的语句都有解释”来写，方便逐行读。

**不知道从哪看起？先看 [READING_ORDER.md](READING_ORDER.md)，里面给了“先跑再读”的顺序和每条指令的调用链。**

**后续要补的功能和优先级见 [TODO.md](TODO.md)。**

## 1. 进程和调用关系

```
玩家客户端
   │  TCP 长连接（换行分隔的文本协议）
   ▼
game_gateway（muduo，端口 9001）
   │  用 cookrpc::RpcClient 发 RPC
   ├──▶ login_server（端口 9101，服务名 login_service）
   │        ├─ Redis：在线集合 online_players
   │        └─ MySQL：players
   ├──▶ rank_server（端口 9102，服务名 rank_service）
   │        ├─ Redis：排行榜 ZSET leaderboard
   │        └─ MySQL：player_scores
   └──▶ battle_server（端口 9103，服务名 battle_service）
            └─ MySQL：battle_log
```

- **网关**只做三件事：保持长连接、拆行、把指令路由到 RPC 服务。
- **登录服**只负责玩家身份和在线状态。
- **排行榜服**负责成绩写入和排名查询。
- **战斗服**独立运行，随机产生一次战斗分数并写战斗日志。
- **ZooKeeper** 负责服务注册与发现：三个服务各自注册到 `/cookrpc/<service_name>`。
- **Redis / MySQL 连接池**在 `src/common/` 里，每个服务进程自己持有。

## 2. 和原始 step_10_final.cc 的对应关系

| 原始单进程代码 | 本项目中的位置 |
|---|---|
| muduo 的 TcpServer/连接回调 | `src/gateway/gateway_main.cpp` |
| `sessions_`（连接名 → 玩家名 + 输入缓冲） | 网关的 `GatewayServer::sessions_` |
| 按行拆包、超长行处理、`\r\n` | 网关的 `OnMessage` |
| `online_` 在线集合 | 移到登录服，用 Redis `online_players` 集合 |
| 跳表排行榜 | 改为 Redis ZSET `leaderboard` + MySQL `player_scores` |
| `HELLO / SUBMIT / TOP / RANK / WHO / INFO / PING / HELP / QUIT` | 网关解析后通过 RPC 调后端 |
| 登录校验、分数校验 | 网关和 RPC 服务各校验一次 |
| 断线只下线、保留成绩 | 网关断线时调用 `Login/Logout`，成绩本来就在 MySQL/Redis |

新增了 `BATTLE` 指令：网关先调战斗服拿随机分数，再调排行榜服提交。

## 3. 目录结构

```
game-leaderboard-pro/
├── CMakeLists.txt          # 构建脚本：把 rpc-tutorial 和 muduo-core 作为依赖接入
├── README.md
├── config/                 # 网关客户端配置、RPC 服务配置、注册配置
├── scripts/
│   ├── setup_deps.sh       # 无 sudo 安装 Redis/hiredis/MariaDB 到 .deps
│   ├── env_up.sh           # 启动 Redis/MariaDB，建库建表（ZooKeeper 需已运行）
│   ├── env_down.sh         # 停 Redis/MariaDB
│   ├── start_all.sh        # 启动 login/rank/battle/gateway
│   ├── stop_all.sh         # 停止四个业务进程
│   └── rolling_update_rank.sh  # 手动演示排行榜服滚动更新
├── sql/init.sql            # MySQL 建库建表
├── src/
│   ├── common/             # Redis/Mysql 连接池、RPC 服务启动器、配置与校验
│   ├── gateway/            # 网关（muduo）
│   ├── login/              # 登录服（cookrpc Service）
│   ├── rank/               # 排行榜服（cookrpc Service）
│   └── battle/             # 战斗服（cookrpc Service）
├── tests/
│   ├── smoke.py            # 基础指令测试
│   └── live_update.py      # 不断连接地滚动更新 rank 服务的演示
└── .deps/                  # setup_deps.sh 下载的依赖（可重建）
```

## 4. 准备与运行

### 4.1 安装依赖

```bash
bash scripts/setup_deps.sh
```

它会在项目目录的 `.deps/` 里编译 Redis + hiredis，并解压 MariaDB 二进制包、初始化数据目录，**不需要 sudo**。
前提：系统里已有 gcc/g++/make、Java 和 ZooKeeper。

### 4.2 启动 ZooKeeper

本项目使用 2181 端口的 ZooKeeper。确认它已运行，例如：

```bash
# 如果还没有运行，可以手动启动（需要根据你的安装方式调整）
/usr/share/zookeeper/bin/zkServer.sh start
```

`env_up.sh` 会检查 2181 是否能连上。

### 4.3 启动基础设施

```bash
bash scripts/env_up.sh
```

会启动 Redis(6379)、MariaDB(3306)，并执行 `sql/init.sql`。

### 4.4 编译

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
```

如果 `muduo-core` 或 `rpc-tutorial` 不在 `$HOME` 下，可以覆盖路径：

```bash
cmake -S . -B build -DMUDUO_CORE_DIR=/path/to/muduo-core -DRPC_TUTORIAL_DIR=/path/to/rpc-tutorial
```

### 4.5 启动服务

```bash
bash scripts/start_all.sh
```

进程：`login_server`、`rank_server`、`battle_server`、`game_gateway`。
日志：`runtime/*.out`。PID：`runtime/pids/*.pid`。

### 4.6 手动测试

用任意 TCP 客户端（`nc 127.0.0.1 9001`）或运行：

```bash
python3 tests/smoke.py
```

指令：

```
HELLO 玩家名       绑定玩家到当前连接
BATTLE             随机战斗一次，并自动把分数提交到排行榜
SUBMIT 分数        手动提交成绩（只保留历史最高分）
TOP [N]            查看前 N 名
RANK [玩家名]      查看名次（不填名字查自己）
WHO                查看在线玩家
INFO               查看统计
PING / HELP / QUIT
```

## 5. 非闪断更新是怎么做的

核心思想就是面试里常说的那句：**接入层不断，换逻辑层。**

- 玩家的 TCP 长连接只连在 `game_gateway`；网关更新时才需要重启它。
- 登录/排行榜/战斗是独立 RPC 服务，注册在 ZooKeeper 上。
- 更新业务服务时，先启动新实例注册到同一个服务路径下，再让旧实例优雅退出。
- 网关的 `RpcProxy` 在 RPC 失败时会断开并按 ZooKeeper 里的最新实例列表重连；
  由于网关进程和玩家连接都没动，玩家只会感觉某条指令慢了一点，连接不会断开。

### 5.1 自动演示

```bash
python3 tests/live_update.py
```

流程：

1. 连接网关，登录 `update_test`，先打一局；
2. 启动 `rank v2`（9112 端口，注册到同一个 `rank_service`）；
3. 给 `rank v1` 发 SIGTERM，让它优雅退出；
4. 连续发 20 次 `RANK`，再发 `BATTLE`、`TOP`；
5. 全程使用同一个 socket，如果连接断开或请求失败会直接报错。

脚本会打印每次 `RANK` 的耗时。切换瞬间可能有大约几百毫秒到 1 秒的延迟，但连接不会断、业务不会失败。

### 5.2 手动滚动更新

```bash
bash scripts/rolling_update_rank.sh
```

然后用 `nc`/`tests/smoke.py` 验证。想恢复 v1 就重新执行：

```bash
bash scripts/start_all.sh
```

### 5.3 为什么网关自己的更新没做？

本项目把“非闪断”的重点放在**业务层滚动更新**上，因为教程里讲解连接层/逻辑层分离最清楚。
如果网关本身要更新，常见方案有：

- 网关只做转发、尽量少改（推荐）；
- 两套网关 + 连接迁移（Linux 下用 Unix socket 传 fd，把已建立连接交给新进程）；
- 客户端支持断线重连令牌（属于“有短暂闪断但玩家无感”的方案）。

README 不实现 fd 传递，留作进一步练习。

## 6. 数据模型

### MySQL

```sql
players(id, name UNIQUE, created_at, last_login_at)
player_scores(name PK, best_score, updated_at)
battle_log(id PK, player, score, created_at)
```

### Redis

- `leaderboard`：ZSET，member=玩家名，score=历史最高分；
  相同分数按 Redis 的字典序规则排序（**和原始跳表版“先达成者在前”的规则不同**）。
- `online_players`：SET，保存当前在线玩家名。

排行榜服启动时会执行 `SyncFromMysql()`：把 MySQL 的 `player_scores` 用 `ZADD ... GT` 补写进 Redis，
防止 Redis 丢数据后榜单为空。

## 7. 学习时值得注意的点和已知简化

1. **RPC 框架 `RpcClient::Call` 的重连死锁**：`Call` 已经持有 `mutex_`，发现断线时又调用
   `Reconnect()` → `Disconnect()` 再次锁同一个 mutex。本项目在 `RpcProxy` 里先调用
   `IsConnected()`/`Connect()` 再 `Call()`，规避这个问题；如果你要修框架，可以把
   `Disconnect()`/`Reconnect()` 改成内部不加锁的版本，由 `Call` 统一加锁。
2. **在线集合可能残留**：网关进程被强杀时没机会调用 `Logout`，Redis 里可能留下在线记录。
   真实项目可以给在线记录加 TTL + 心跳，或在登录时校验连接存活。
3. **同步 RPC 会阻塞网关 IO 线程**：这是为了学习时流程直观。生产里可以把 RPC 放到工作线程池，
   收到结果后再用 `conn->getLoop()->runInLoop` 回发，或者使用框架的异步接口。
4. **数据库写和 Redis 写不是分布式事务**：先写 MySQL，再写 Redis；失败时以 MySQL 为准。
5. **SQL 字符串拼接**：项目用 `mysql_real_escape_string` 转义；生产建议改成预编译语句。
6. **网关是单点**：非闪断只覆盖了业务层滚动更新，网关自身的高可用是另一个话题。
7. **RPC 服务名/路径必须一致**：
   - 服务端注册配置 `service_name`（如 `rank_service`）→ ZooKeeper 路径 `/cookrpc/rank_service`；
   - 网关客户端配置 `zk_namespace` 必须也是 `/cookrpc/rank_service`；
   - `RpcClient::Call` 的 `service_name` 参数必须等于 `Service::GetServiceName()`。
8. **muduo 与 RPC 框架都有名为 Logger 的全局类**：CMake 用 `Logger=MuduoLogger`
   只对 muduo 静态库改名，避免 ODR 冲突。

## 8. 进一步练习

- 把 `BATTLE` 改成“战斗服自己有状态（对局进程）”，练习对局内不迁移、对局边界更新。
- 给登录服加心跳/TTL，解决网关崩溃后的在线残留。
- 用 Redis 事务/管道优化一次提交里的多次命令。
- 给 RPC 框架写单元测试，复现并修复上面提到的重连死锁。
- 增加网关的优雅关闭：监听 SIGTERM → 停止接收新连接 → 处理完在途请求。
