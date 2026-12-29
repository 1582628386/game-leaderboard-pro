# 阅读顺序（先跑，再读）

这个项目文件不少，别从 CMakeLists 或 RPC 框架源码开始啃。按下面这个顺序看，主线最清楚。

## 0. 先跑一遍（约 10 分钟）

```bash
cd ~/game-leaderboard-pro
bash scripts/env_up.sh        # Redis + MariaDB + 建库建表
bash scripts/start_all.sh     # 启动 login/rank/battle/gateway
python3 tests/smoke.py        # 基础指令：HELLO/BATTLE/TOP/RANK...
python3 tests/live_update.py  # 滚动更新 rank，连接不断
```

注意：`live_update.py` 跑完会留下 rank v2 在跑；想恢复正常 v1：

```bash
bash scripts/start_all.sh
```

先观察输出，尤其是 `live_update.py` 里 `RANK` 后面括号里的耗时。

---

## 1. 第一遍：只看主流程（建议 1~2 小时）

按这个顺序：

| 顺序 | 文件 | 只看什么 |
|---|---|---|
| 1 | `README.md` | 架构图、进程职责、指令表、非闪断更新原理 |
| 2 | `src/gateway/gateway_main.cpp` | 连接、拆行、指令分发（对应原来的 `step_10_final.cc`） |
| 3 | `src/login/login_service.cpp` | 登录服：Redis 在线集合 + MySQL 玩家表 |
| 4 | `src/rank/rank_service.cpp` | 排行榜：Submit/Top/Rank，MySQL + Redis ZSET |
| 5 | `src/battle/battle_service.cpp` | 战斗服：随机分数 + 写战斗日志 |

### 1.1 网关文件怎么读

`src/gateway/gateway_main.cpp` 从上到下：

1. 顶部注释：网关是什么、为什么不闪断；
2. 匿名 namespace：`ToUpper`、`SplitWords`、`ParseLongLong` 这些工具；
3. `RpcProxy`：怎么调后端、失败怎么重连（**这是非闪断的关键之一**）；
4. `GatewayServer::Session` / `LineResult`；
5. `OnConnection`：连接建立/断开，以及下线时调用 `Logout`；
6. `OnMessage`：按换行拆包、粘包/半包处理；
7. `HandleLine`：每个指令一个分支，逐个看；
8. `main`：解析端口、启动 muduo。

读的时候盯住三个问题：

- 连接名 `conn->name()` 为什么能当下标？
- 玩家名为什么不能当 `sessions_` 的 key？
- 一个 `BATTLE` 指令到底跨了哪几个进程？

### 1.2 再看三个 RPC 服务

每个服务都很短，重点看 `HandleRequest` 和业务 `HandleXxx`：

- **Login**：`SADD online_players name` 先占坑，成功后再写 MySQL；失败会回滚 `SREM`。
- **Rank**：
  - `Submit`：先 MySQL `GREATEST` 取最高分，再 Redis `ZADD ... GT`；
  - `Top`：`ZREVRANGE ... WITHSCORES` + `ZCARD`；
  - `Rank`：`ZREVRANK` + `ZSCORE`；
  - `SyncFromMysql`：服务启动时恢复 Redis 榜单。
- **Battle**：随机分数 + `INSERT INTO battle_log`，不碰排行榜。

---

## 2. 一条指令的完整调用链

建议拿纸把这几条链画出来：

### HELLO 张三

```
gateway OnMessage → HandleLine("HELLO")
  → RpcProxy::Call("Login")
    → login_server HandleLogin
      → Redis SADD online_players 张三
      → MySQL INSERT/UPDATE players
  → 返回 OK LOGIN 张三
```

### BATTLE

```
gateway HandleLine("BATTLE")
  → battle_server Fight（随机分数 + 写 battle_log）
  → rank_server Submit（MySQL 最高分 + Redis ZADD）
→ 返回 OK BATTLE 分数 最高分
```

### TOP 3

```
gateway HandleLine("TOP 3")
  → rank_server HandleTop
    → Redis ZREVRANGE leaderboard 0 2 WITHSCORES
    → Redis ZCARD leaderboard
→ 返回榜单文本
```

### QUIT 或断线

```
gateway OnConnection(connected()==false)
  → 从 sessions_ 取出玩家名并删除会话
  → RpcProxy::Call("Logout")
    → login_server SREM online_players 玩家名
```

---

## 3. 第二遍：再看支撑模块

第一遍跑通后，再看这些：

| 顺序 | 文件 | 看什么 |
|---|---|---|
| 1 | `src/common/rpc_server_runner.cpp` | 三个 RPC 服务共用的启动流程：配置→线程池→监听→注册 Service→注册 ZK→事件循环→优雅退出 |
| 2 | `src/common/redis_pool.cpp` | 预建连接、Lease 借还、出错重连 |
| 3 | `src/common/mysql_pool.cpp` | `mysql_thread_init`、ping、Lease、`Execute/Query/Escape` |
| 4 | `src/common/validation.h` | 玩家名和分数校验 |
| 5 | `config/*.json` | 服务名、端口、ZK 路径怎么对应 |
| 6 | `scripts/rolling_update_rank.sh` | 手动滚动更新流程 |
| 7 | `tests/live_update.py` | 自动验证“连接不断” |
| 8 | `CMakeLists.txt` | RPC 框架源码怎么编进来、muduo 的 Logger 为什么改名 |

### 3.1 配置对应关系（很容易看晕）

```
服务端注册：
  config/rank_registry.json 的 service_name = rank_service
  → ZooKeeper 路径 /cookrpc/rank_service

网关发现：
  config/rank_client.json 的 zk_namespace = /cookrpc/rank_service

RPC 调用：
  RpcClient::Call 的 service_name = "rank_service"
  RankService::GetServiceName() 也返回 "rank_service"
```

这三处必须一致，不一致就会 “service not found” 或 “No available servers”。

---

## 4. 遇到问题先看哪里

| 现象 | 先看 |
|---|---|
| 网关起不来 | `runtime/gateway.out`、`config/*.json`、ZooKeeper 是否在 2181 |
| 登录失败 | `runtime/login.out`、Redis 是否在 6379、MySQL `players` 表 |
| 排行榜查不到 | `runtime/rank.out`、Redis `leaderboard`、MySQL `player_scores` |
| 战斗失败 | `runtime/battle.out`、MySQL `battle_log` |
| 更新时刷屏 `No available servers` | ZooKeeper `/cookrpc/rank_service` 下有没有节点、v2 是否真的启动 |
| 更新时连接断了 | `tests/live_update.py` 哪一行报错、`runtime/gateway.out` |

查看 ZooKeeper 节点：

```bash
/usr/share/zookeeper/bin/zkCli.sh -server 127.0.0.1:2181 ls /cookrpc/rank_service
```

查看 Redis：

```bash
$HOME/game-leaderboard-pro/.deps/local/bin/redis-cli -h 127.0.0.1 -p 6379 \
  zrevrange leaderboard 0 -1 withscores
```

查看 MySQL：

```bash
$HOME/game-leaderboard-pro/.deps/mariadb-11.4.14-linux-systemd-x86_64/bin/mariadb \
  -h127.0.0.1 -P3306 -uroot game_leaderboard \
  -e "SELECT * FROM player_scores;"
```

---

## 5. 看完后可以做的练习（按难度）

1. 加一个 `RESET` 指令，只允许管理员（固定玩家名）清空 Redis 榜单。
2. 给 `TOP` 加分页，比如 `TOP 20 40`。
3. 把 `Submit` 改成“低分不写 MySQL”，减少无意义写入。
4. 按我们讨论的方案，把 `player_scores` 拆成 16 张哈希分表。
5. 给在线集合加 TTL，处理网关崩溃后的在线残留。
6. 把网关的同步 RPC 改成工作线程池异步调用。
7. 试着修 `rpc-tutorial` 里 `RpcClient` 的重连死锁（README 第 7 节有说明）。

---

## 6. 不需要一开始就看的部分

- `~/rpc-tutorial` 的全部源码：先把它当黑盒，会用 `RpcClient::Call` 和 `Service::HandleRequest` 即可；
- `~/muduo-core` 的全部源码：先把它当黑盒，会用 `TcpServer`、`EventLoop`、`TcpConnection` 即可；
- `CMakeLists.txt` 的公共依赖细节：等你要改编译方式时再看。
