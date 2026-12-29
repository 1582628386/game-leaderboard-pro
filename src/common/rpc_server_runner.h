#pragma once

#include <memory>
#include <string>

#include "service/service.h"

// ============================================================================
// RPC 服务进程的通用启动流程。
// login/rank/battle 三个服务都复用它，避免每个 main 复制一遍：
//   读取配置 → 初始化线程池 → 监听端口 → 注册 Service → 注册 ZooKeeper → 进入事件循环。
// ============================================================================

namespace game
{
// 启动一个 cookrpc 服务进程。
// configPath: rpc_server.json 路径。
// logDir:     日志目录。
// service:    本进程要注册的业务 Service 实例。
int RunRpcServer(const std::string &configPath, const std::string &logDir,
                 std::shared_ptr<cookrpc::Service> service);
} // namespace game
