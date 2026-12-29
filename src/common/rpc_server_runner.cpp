#include "rpc_server_runner.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <memory>

#include "create_socket.h"
#include "log_manager.h"
#include "message_cycle.h"
#include "rpc_server_config.h"
#include "service_manager.h"
#include "thread_pool_singleton.h"
#include "zk_conn_handler.h"

namespace game
{
namespace
{
// 是否收到了退出信号（SIGINT/SIGTERM）。
std::atomic<bool> gShutdownRequested{false};
// 消息循环指针，供信号处理函数停止它。
cookrpc::MessageCycle *gMessageCycle = nullptr;
// 监听 socket 对象，供清理时关闭。
std::shared_ptr<cookrpc::CreateSocket> gSocketServer = nullptr;

// 信号处理函数：收到 Ctrl+C 或 kill 时优雅退出。
void SignalHandler(int sig)
{
    // 记录收到信号，避免重复处理。
    gShutdownRequested = true;
    // 打印信息。
    LOG_INFO("收到信号 {}，开始优雅退出", sig);
    // 让消息循环停止（只设置原子标志，比较安全）。
    if (gMessageCycle != nullptr)
        gMessageCycle->Stop();
}

// 优雅清理函数：关闭监听、连接、线程池和 ZooKeeper。
void GracefulShutdown()
{
    // 打印开始清理。
    LOG_INFO("开始优雅关闭");

    // 关闭监听 socket，不再接收新连接。
    if (gSocketServer)
    {
        LOG_INFO("关闭监听 socket");
        // reset 会触发 CreateSocket 析构，关闭 fd。
        gSocketServer.reset();
    }

    // 关闭所有已建立的 RPC 连接。
    LOG_INFO("关闭所有连接");
    cookrpc::ConnectionManager::GetInstance().CloseAll();

    // 关闭线程池，最多等 10 秒。
    LOG_INFO("关闭线程池");
    if (meeting_ctrl::ThreadPoolSingleton::exists())
    {
        // 等待线程池里的任务执行完。
        if (meeting_ctrl::ThreadPoolSingleton::shutdown(std::chrono::seconds(10)))
            LOG_INFO("线程池已关闭");
        else
            // 超时则强制销毁。
            meeting_ctrl::ThreadPoolSingleton::destroy();
    }

    // 清理 ZooKeeper：关闭连接会删除本进程注册的临时节点。
    LOG_INFO("清理 ZooKeeper 连接");
    try
    {
        // 关闭 ZooKeeper 会话。
        cookrpc::ZkConnHandler::GetInstance().cleanup();
    }
    catch (const std::exception &e)
    {
        // 记录异常但不影响退出。
        LOG_ERROR("清理 ZooKeeper 异常: {}", e.what());
    }
    catch (...)
    {
        // 捕获所有未知异常。
        LOG_ERROR("清理 ZooKeeper 未知异常");
    }

    // 打印清理完成。
    LOG_INFO("优雅关闭完成");
}
} // namespace

// 启动 RPC 服务进程。
int RunRpcServer(const std::string &configPath, const std::string &logDir,
                 std::shared_ptr<cookrpc::Service> service)
{
    // 初始化日志系统。
    if (!Logger::GetInstance().Init(logDir))
    {
        // 日志失败直接退出。
        std::cerr << "初始化日志失败: " << logDir << std::endl;
        return 1;
    }

    // 注册信号处理函数。
    std::signal(SIGINT, SignalHandler);
    std::signal(SIGTERM, SignalHandler);
    // 忽略 SIGPIPE，避免向已关闭的连接写数据时进程被杀。
    std::signal(SIGPIPE, SIG_IGN);

    try
    {
        // 读取 rpc_server.json 配置。
        auto &serverConfig = cookrpc::RpcServerConfig::GetInstance();
        if (!serverConfig.InitRpcServerConfig(configPath))
        {
            LOG_ERROR("加载配置失败: {}", configPath);
            return 1;
        }

        // 初始化线程池配置。
        const auto threadPoolConfig = serverConfig.GetThreadPoolConfig();
        // 组装线程池参数。
        meeting_ctrl::ThreadPoolStruct poolConfig;
        // 核心线程数。
        poolConfig.core_threads = threadPoolConfig->GetCoreThreads();
        // 最大线程数。
        poolConfig.max_threads = threadPoolConfig->GetMaxThreads();
        // 队列长度。
        poolConfig.max_queue_size = threadPoolConfig->GetQueueSize();
        // 空闲线程保留时间。
        poolConfig.keep_alive_time = std::chrono::seconds(threadPoolConfig->GetKeepAliveTime());
        // 初始化全局线程池。
        if (!meeting_ctrl::ThreadPoolSingleton::init(poolConfig))
            LOG_WARN("线程池已初始化或初始化失败");

        // 取出监听地址、端口、最大连接数和超时时间。
        const std::string serversIp = serverConfig.GetServersIp();
        const uint16_t serversPort = serverConfig.GetServersPort();
        const int maxConnections = serverConfig.GetMaxConnections();
        const int socketTimeout = serverConfig.GetTimeout();

        // 创建监听 socket。
        gSocketServer = cookrpc::CreateSocket::Create(
            serverConfig.GetServersNamePrefix(), serversPort,
            maxConnections, socketTimeout, serversIp);
        if (!gSocketServer)
        {
            LOG_ERROR("创建监听 socket 失败");
            return 1;
        }

        // 创建连接管理器。
        auto &connectionManager = cookrpc::ConnectionManager::GetInstance();
        // 创建消息循环（负责 epoll 收发 RPC 请求）。
        auto messageCycle = std::make_unique<cookrpc::MessageCycle>(&connectionManager);
        if (!messageCycle)
        {
            LOG_ERROR("创建消息循环失败");
            return 1;
        }

        // 把监听 fd 加入消息循环。
        if (!messageCycle->AddListenFd(gSocketServer->GetFd()))
        {
            LOG_ERROR("把监听 fd 加入消息循环失败");
            return 1;
        }

        // 把业务 Service 注册到 ServiceManager。
        if (!cookrpc::ServiceManager::GetInstance().RegisterService(service))
        {
            LOG_ERROR("注册 RPC Service 失败");
            return 1;
        }

        // 向 ZooKeeper 注册本服务实例。
        auto &zkHandler = cookrpc::ZkConnHandler::GetInstance();
        const auto registryConfig = serverConfig.GetServiceRegistryConfig();
        if (!zkHandler.registerServicesFromConfig(registryConfig))
        {
            LOG_ERROR("向 ZooKeeper 注册服务失败");
            return 1;
        }

        // 保存全局指针，供信号处理函数使用。
        gMessageCycle = messageCycle.get();
        // 打印启动信息。
        LOG_INFO("RPC 服务启动，监听 {}:{}，配置={}", serversIp, serversPort, configPath);

        // 进入事件循环（阻塞）。
        messageCycle->Loop();

        // 事件循环退出后，统一在函数末尾清理一次。
        LOG_INFO("消息循环结束");
    }
    catch (const std::exception &e)
    {
        // 捕获异常并清理。
        LOG_ERROR("main 异常: {}", e.what());
        GracefulShutdown();
        return 1;
    }
    catch (...)
    {
        // 捕获未知异常。
        LOG_ERROR("main 未知异常");
        GracefulShutdown();
        return 1;
    }

    // 正常退出。
    gShutdownRequested = true;
    GracefulShutdown();
    return 0;
}
} // namespace game
