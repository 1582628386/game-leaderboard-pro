# 配置说明（中文注释版）

> 真正的 `.json` 文件不能写 `//` 注释，否则 nlohmann/json 解析会失败。  
> 下面用 `.jsonc` 风格展示每个参数的含义；改配置时请改真正的 `.json`，不要改这个说明文件。

## 1. `login_server.json`（登录服自己用）

```jsonc
{
  // 服务实例名前缀，日志 / 连接标识里用
  "servers_name_prefix": "login_server",

  // 监听地址，0.0.0.0 表示所有网卡，127.0.0.1 只允许本机
  "servers_ip": "127.0.0.1",

  // 登录服监听端口，网关最终会连这个端口
  "servers_port": 9101,

  // 允许的最大连接数
  "max_connections": 1024,

  // Socket 超时时间，单位毫秒
  "timeout": 5000,

  // ZooKeeper 相关配置
  "scheduler": {
    // 本进程使用的 ZK 命名空间
    "zk_namespace": "/cookrpc/login_service",
    // ZK 重试间隔
    "retry_interval": 1000,
    // ZK 地址
    "zk_host": "127.0.0.1",
    "zk_port": 2181,
    // 服务实例选择策略：round / random / weight
    "load_balance_strategy": "round"
  },

  // RPC 请求处理线程池
  "thread_pool": {
    // 最大线程数
    "max_threads": 4,
    // 核心线程数
    "core_threads": 2,
    // 等待队列长度
    "queue_size": 1024,
    // 空闲线程保留时间，单位秒
    "keep_alive_time": 60
  },

  // 客户端/服务发现使用的负载均衡策略
  "load_balance_strategy": "round",

  // 服务注册配置文件，告诉 ZK 服务名和实例地址
  "register_config": "config/login_registry.json"
}
```

## 2. `login_client.json`（网关调用登录服用）

```jsonc
{
  // ZooKeeper 地址，网关通过它发现登录服实例
  "zk_host": "127.0.0.1",
  "zk_port": 2181,

  // 要发现的服务路径，必须等于服务端注册的 service_name 路径
  "zk_namespace": "/cookrpc/login_service",

  // 示例/兼容字段；实际连接地址以 ZK 中发现的实例为准
  "server_port": 9101,

  // RPC 调用超时时间，单位毫秒
  "timeout_ms": 1000,

  // 连接失败后的重试次数
  "retry_times": 2
}
```

## 3. `login_registry.json`（注册到 ZooKeeper 的信息）

```jsonc
{
  // 服务名，决定 ZK 路径：/cookrpc/login_service
  "service_name": "login_service",

  // 服务版本号，便于以后做版本管理
  "service_version": "1.0.0",

  // 本服务实例对外地址；可配置多个实例
  "registry_nodes": [
    {
      "address": "127.0.0.1",
      "port": 9101
    }
  ]
}
```

## 4. 三个文件怎么配合

```text
login_server.json
  └── register_config 指向 login_registry.json
        └── service_name = login_service
              └── ZK 路径 /cookrpc/login_service
                    └── 节点 127.0.0.1:9101

网关 login_client.json
  └── zk_namespace = /cookrpc/login_service
        └── 从同一路径发现 127.0.0.1:9101
```

所以三个关键名字必须一致：

- 服务端的 `service_name` 和网关的 `zk_namespace` 对应；
- `login_registry.json` 里的 `port` 必须等于 `login_server.json` 的 `servers_port`；
- 网关 `RpcClient::Call` 的 service_name 必须是 `login_service`。
