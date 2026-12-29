# 待完善列表

> 排序原则：先做 P0（正确性 / 面试能讲清楚），再从 P1 里选 1~2 个做深，不要一次全开。

## P0：优先补

- [ ] **排行榜分页 `TOP N NEXT`**
  - 现状：`rank_service.cpp` 的 `HandleTop` 固定 `ZREVRANGE key 0 count-1`，只能查第一页。
  - 目标：支持 `offset`（第几页 / 跳过多少名），返回 `ranked`、`total`、`hasMore`。
  - 进阶：做稳定游标（上一页最后一名的 score/member），避免翻页期间有人提交新分数导致重复/漏人。
  - 验收：`TOP 10`、`TOP 10 10`、`TOP 10 20` 三页连续，`rank` 正确递增，空页返回空数组。

- [ ] **RPC 参数兼容 Protobuf**
  - 现状：网关和 RPC 服务之间全部使用 `SerializeType::JSON`；业务 proto 只有示例 `HelloRequest/HelloResponse`。
  - 目标：新增业务 proto（Login / Rank / Battle 的请求响应），定义 IDL 和字段号；服务端同时兼容 JSON 与 Protobuf，或提供配置切换。
  - 注意：字段只增不复用 tag；处理 `oneof`/默认值/未知字段；保留 JSON 作为调试通道。
  - 验收：同一套 Login/Rank/Battle 调用，分别用 JSON 和 Protobuf 都能跑通；转发参数和返回值一致。

- [ ] **修复 RPC 框架断线重连死锁**
  - 现状：`RpcClient::Call` 持锁时调用 `Reconnect()`，`Reconnect()` 又调用 `Disconnect()` 重复锁同一 `mutex_`。网关用 `RpcProxy` 先 `Connect()` 规避。
  - 目标：修框架本身，或写清为什么必须这样规避；补一个复现/回归测试。

- [ ] **在线状态一致性**
  - 现状：`online_players` 只存玩家名，网关崩溃会残留；旧连接延迟 `Logout` 可能误删新连接的在线记录。
  - 目标：在线记录带 sessionId/连接 ID，使用 Lua 比较后删除；TTL + 心跳；登录时验证旧会话是否存活。
  - 验收：并发重复登录、断线重连、旧连接晚到 Logout 都不误删。

- [ ] **提交/结算幂等**
  - 现状：`SUBMIT`/`BATTLE` 依赖 RPC 单次调用；重试时可能重复执行。
  - 目标：请求 ID + 幂等表/唯一键；返回相同结果；结算和奖励不能重复发。
  - 验收：同一请求重复发送 N 次，MySQL/Redis 结果一致。

- [ ] **统一错误码**
  - 现状：错误信息是字符串（`player already online` 等）。
  - 目标：定义错误码枚举 + 可读消息；网关按错误码映射回客户端；RPC 失败和业务失败分开表示。

- [ ] **补测试**
  - 单元测试：校验、登录、登出、Top/Rank、分页。
  - 集成测试：网关 → RPC → Redis/MySQL；滚动更新时连接不断。
  - 回归测试：RPC 重连、重复登录、重复提交。

## P1：生产化和性能

- [ ] **MySQL 分表**
  - 按 `player_id` 做稳定哈希，拆 `player_scores_00~15`；`players` 可按同一分片键拆。
  - 每张表加 `PRIMARY KEY(player_id)`、`KEY(best_score DESC, updated_at ASC)`。
  - `SyncFromMysql` 遍历所有分片恢复 Redis。
  - 注意：`player_id` 不能再用玩家名；扩容用一致性哈希/双写迁移，不要直接改取模。

- [ ] **MySQL / Redis 一致性与降级**
  - 现状：排行榜先写 MySQL 再写 Redis；Redis 写失败后只返回错误，没自动修复。
  - 目标：MySQL 为事实来源；启动全量同步 + 失败时补偿/重试；Redis 不可用时降级查 MySQL。
  - 明确断点：MySQL 成功、Redis 失败时怎么恢复。

- [ ] **SQL 预处理语句**
  - 现状：拼接 SQL + `Escape`。
  - 目标：改 `mysql_stmt_*` 预编译，杜绝注入，字段类型更安全。

- [ ] **Redis 大 key / 热 key**
  - 排行榜 ZSET 可能很大；`TOP` 深分页和频繁 `ZREVRANGE` 是热点。
  - 目标：限制返回条数、游标分页、必要时按分数分桶/分片；监控 key 大小和耗时。

- [ ] **连接池调优**
  - 当前池大小硬编码，工厂里预建连接；没有最大等待时间、没有连接使用统计。
  - 目标：配置化 pool size / timeout；获取超时；慢查询慢命令日志；池使用率指标。

- [ ] **网关健壮性**
  - 心跳/空闲超时、最大连接数、每连接限流、每帧/每分钟指令限流。
  - 优雅关闭：停止接收新连接 → 处理在途请求 → 通知并关闭旧连接。
  - 写回压：发送队列过长时的背压/丢弃策略。
  - 网关自身高可用：fd 传递或重连令牌。

- [ ] **异步 RPC**
  - 现状：网关在 muduo IO 线程里同步调用 `RpcClient::Call`，会阻塞该线程。
  - 目标：丢到工作线程池，结果通过 `conn->getLoop()->runInLoop` 回写；加超时和取消。

- [ ] **原子操作/管道**
  - 登录/登出/提交里的多条 Redis 命令可考虑 Lua 或 pipeline；保证原子性和减少 RTT。

- [ ] **匹配与战斗**
  - 新增 match_service：队列、MMR/ELO、组队、房间分配、`matchId` 幂等。
  - battle_service 目前随机分数，可升级为 1v1/3v3 房间；再考虑帧同步。
  - 对局版本：老房间跑完、新房间进新版本，不在战斗中迁移。
  - 结算：MySQL 事务 + 幂等键 + 事件/Outbox，避免重复发奖。

- [ ] **可观测性**
  - Prometheus + Grafana：QPS、P99、错误率、在线数、RPC 成功率/重试次数、MySQL/Redis 耗时、连接池使用率、掉线率、重连耗时。
  - 日志加统一 `traceId` / `matchId` / `playerId`；可选 OpenTelemetry/Jaeger。
  - 压测脚本与报告：模拟 bot 登录/查询/提交，记录 P99 和错误率。

- [ ] **部署与发布**
  - Docker Compose 一键拉起 Redis/MySQL/ZooKeeper/各服务。
  - 灰度/金丝雀、版本开关、配置中心、健康检查、滚动更新脚本。
  - 新实例注册 → 旧实例摘流量 → 优雅退出；验证网关连接不断。

- [ ] **安全**
  - 登录鉴权（目前玩家名即身份，无密码/令牌）。
  - RPC 加密/认证；防止伪造服务注册。
  - 协议限速、防重放、防刷分；输入边界测试。

## P2：有兴趣再做

- [ ] 赛季/榜单重置与历史榜单归档。
- [ ] Redis Cluster / MySQL 读写分离 / 缓存预热。
- [ ] 排行榜同分规则可配置（先达成者在前需额外存 seq）。
- [ ] 更完整的状态同步/帧同步协议，UDP + 弱网冗余。
- [ ] 跨区/跨平台匹配 Adapter（对应王者荣耀文章里的设计）。
- [ ] 配置中心、CI/CD、代码格式化、静态检查。

## 已完成（供对照）

- [x] 网关 / RPC / 登录服 / 排行榜服 / 战斗服拆分
- [x] Redis 与 MySQL 连接池
- [x] ZooKeeper 服务注册与发现
- [x] 非闪断滚动更新（网关不断开，业务服滚动重启）
- [x] 基础指令：HELLO / BATTLE / SUBMIT / TOP / RANK / WHO / INFO / PING / HELP / QUIT
- [x] 阅读顺序文档：`READING_ORDER.md`
