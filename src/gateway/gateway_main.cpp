#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

#include "Buffer.h"
#include "CurrentThread.h"
#include "EventLoop.h"
#include "InetAddress.h"
#include "TcpConnection.h"
#include "TcpServer.h"
#include "Timestamp.h"
#include "log_manager.h"
#include "rpc_client.h"

#include "common/validation.h"

// ============================================================================
// 网关（接入层）。
//
// 它是整个项目里唯一和玩家保持 TCP 长连接的进程：
//   - 维护 sessions_：连接名 -> 玩家名 + 输入缓冲；
//   - 按行拆包，解析 HELLO / BATTLE / SUBMIT / TOP / RANK / WHO / INFO / PING / QUIT；
//   - 自己不做登录、排行榜、战斗逻辑，全部通过 RpcClient 调后端服务；
//   - 更新时只滚动重启后端，网关不断开连接，所以玩家“无感”。
// ============================================================================

namespace
{
// 网关默认监听端口（命令行第一个参数可覆盖）。
const uint16_t kDefaultPort = 9001;
// 单行最大字节数，超过就关闭连接。
const size_t kMaxLineBytes = 4096;
// 分数上限。
const long long kMaxScore = 1000000000LL;
// TOP 指令最多返回条数。
const int kMaxTop = 100;
// RPC 调用失败时的重试次数。
const int kRpcRetries = 3;
// 每次重试之间等待的毫秒数。
const int kRpcRetryDelayMs = 200;

// 把字符串整体转成大写，用于指令名大小写不敏感。
std::string ToUpper(std::string text)
{
    // 逐字节转换，只对 ASCII 指令名有效。
    for (char &ch : text)
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    // 返回大写结果。
    return text;
}

// 按空白把一行拆成单词。
std::vector<std::string> SplitWords(const std::string &line)
{
    // 用字符串流自动按空白分割。
    std::istringstream iss(line);
    // 保存拆分结果。
    std::vector<std::string> words;
    // 临时单词。
    std::string word;
    // 一直读到没有单词为止。
    while (iss >> word)
        words.push_back(word);
    // 返回结果。
    return words;
}

// 解析十进制整数并检查范围；失败返回 false。
bool ParseLongLong(const std::string &text, long long minimum, long long maximum,
                   long long &value)
{
    // 空串不合法。
    if (text.empty())
        return false;
    // strtoll 出错时会设置 errno，先清零。
    errno = 0;
    // 结束位置指针。
    char *end = nullptr;
    // 按十进制解析。
    const long long parsed = std::strtoll(text.c_str(), &end, 10);
    // 解析失败、溢出、或后面有多余字符都不合法。
    if (errno != 0 || end == text.c_str() || *end != '\0')
        return false;
    // 检查范围。
    if (parsed < minimum || parsed > maximum)
        return false;
    // 写回结果。
    value = parsed;
    // 解析成功。
    return true;
}

// 日志里只保留指令前 200 个字符，并去掉换行，避免日志被刷屏。
std::string TruncateForLog(const std::string &text)
{
    // 最多取 200 字节。
    const size_t limit = 200;
    // 结果字符串。
    std::string out;
    // 逐字符复制。
    for (size_t i = 0; i < text.size() && i < limit; ++i)
    {
        // 当前字符。
        const char ch = text[i];
        // 换行/回车替换成空格，保证日志单行。
        if (ch == '\n' || ch == '\r' || ch == '\t')
            out += ' ';
        else
            out += ch;
    }
    // 如果被截断，加省略号提示。
    if (text.size() > limit)
        out += "...";
    // 返回处理后的字符串。
    return out;
}
} // namespace

// ============================================================================
// RPC 代理：封装一个 cookrpc::RpcClient，负责懒连接、失败重连和重试。
// 这样滚动更新时，旧后端停掉后网关能自动连到新后端，连接不会闪断。
// ============================================================================
class RpcProxy
{
public:
    // 保存客户端配置路径和服务名。
    RpcProxy(std::string configPath, std::string serviceName)
        : configPath_(std::move(configPath)), serviceName_(std::move(serviceName)) {}

    // 发起一次同步 RPC 调用，失败会重试。
    nlohmann::json Call(const std::string &method, const nlohmann::json &request)
    {
        // 同一个代理的调用串行化（RpcClient 本身也不是为并发调用设计的）。
        std::lock_guard<std::mutex> lock(mutex_);
        // 最多尝试 kRpcRetries 次。
        for (int attempt = 0; attempt < kRpcRetries; ++attempt)
        {
            // 确保客户端已经创建并连接。
            if (!EnsureClient())
            {
                // 连不上就等一会儿再试。
                std::this_thread::sleep_for(std::chrono::milliseconds(kRpcRetryDelayMs));
                continue;
            }

            // 如果当前没有连接，先显式 Connect。
            // 注意：RpcClient::Call 内部发现断线时会调用 Reconnect()，而 Reconnect()
            // 又会 Disconnect() 再锁一次同一个 mutex，存在自锁死锁的问题；这里在
            // Call 之外先把连接建好，Call 内部就不会再走那条重连路径。
            if (!client_->IsConnected())
            {
                // 尝试从 ZooKeeper 找到新后端并建立连接。
                if (!client_->Connect())
                {
                    // 暂时连不上，等一会儿重试。
                    std::this_thread::sleep_for(std::chrono::milliseconds(kRpcRetryDelayMs));
                    continue;
                }
            }

            // 保存响应。
            nlohmann::json response;
            // 发起 RPC 调用。
            if (client_->Call<nlohmann::json, nlohmann::json>(
                    serviceName_, method, request, cookrpc::SerializeType::JSON, response))
            {
                // 调用成功，直接返回。
                return response;
            }

            // 调用失败（可能旧后端已关闭），主动断开，下一次重试会重新从 ZK 选新后端。
            client_->Disconnect();
            // 稍等再重试。
            std::this_thread::sleep_for(std::chrono::milliseconds(kRpcRetryDelayMs));
        }
        // 全部失败，返回统一错误。
        return nlohmann::json{{"ok", false}, {"error", "rpc unavailable"}};
    }

private:
    // 确保客户端存在；没有就创建。
    bool EnsureClient()
    {
        // 已经有客户端，直接返回。
        if (client_)
            return true;
        // 多个代理可能同时首次调用，用静态锁串行化创建过程。
        static std::mutex initMutex;
        // 拿锁。
        std::lock_guard<std::mutex> lock(initMutex);
        // 双重检查。
        if (client_)
            return true;
        try
        {
            // RpcClient 构造时会读取配置、连接 ZK 并连接一个后端实例。
            client_ = std::make_unique<cookrpc::RpcClient>(configPath_);
            // 创建成功。
            return true;
        }
        catch (const std::exception &e)
        {
            // 创建失败，记录日志。
            LOG_WARN("创建 RPC 客户端失败 service={} error={}", serviceName_, e.what());
            // 失败。
            return false;
        }
    }

    // 客户端配置路径。
    std::string configPath_;
    // RPC 服务名。
    std::string serviceName_;
    // RPC 客户端；懒创建。
    std::unique_ptr<cookrpc::RpcClient> client_;
    // 保护 client_ 和串行化调用。
    std::mutex mutex_;
};

// ============================================================================
// 网关服务器：处理玩家连接、会话和指令路由。
// ============================================================================
class GatewayServer
{
public:
    // 构造函数：注册 muduo 回调并设置 IO 线程数。
    GatewayServer(EventLoop *loop, const InetAddress &addr, int threadCount)
        : server_(loop, addr, "GameGateway"),
          threadCount_(threadCount),
          login_("config/login_client.json", "login_service"),
          rank_("config/rank_client.json", "rank_service"),
          battle_("config/battle_client.json", "battle_service")
    {
        // 连接建立/断开回调。
        server_.setConnectionCallback(
            std::bind(&GatewayServer::OnConnection, this, std::placeholders::_1));
        // 收到数据回调。
        server_.setMessageCallback(
            std::bind(&GatewayServer::OnMessage, this, std::placeholders::_1,
                      std::placeholders::_2, std::placeholders::_3));
        // 设置 IO 线程数（0 表示单线程）。
        server_.setThreadNum(threadCount_);
    }

    // 启动监听。
    void Start()
    {
        // muduo 开始监听。
        server_.start();
    }

private:
    // 一个连接对应的会话数据。
    struct Session
    {
        // 这个连接绑定的玩家名；空表示还没 HELLO。
        std::string player;
        // 还没拼成完整一行的输入缓冲。
        std::string input;
        // 每个连接当前参与的帧同步战斗。
        std::string battleId;
        // 对手玩家；当前帧同步演示为两人同场。
        std::string battleOpponent;
    };

    // 处理一行指令的结果。
    struct LineResult
    {
        // 要回写给客户端的内容。
        std::string reply;
        // 是否要求关闭连接。
        bool close;
    };

    // 连接建立/断开回调。
    void OnConnection(const TcpConnectionPtr &conn)
    {
        // connected() 为 true 表示新连接。
        if (conn->connected())
        {
            // 连接数。
            size_t connectionCount = 0;
            {
                // 加锁保护 sessions_。
                std::lock_guard<std::mutex> lock(sessionsMutex_);
                // 新连接先建一个空会话。
                sessions_[conn->name()] = Session();
                // 记录当前连接数。
                connectionCount = sessions_.size();
            }
            // 记录连接建立日志。
            LOG_INFO("连接建立 conn={} peer={} connections={}",
                     conn->name(), conn->peerAddress().toIpPort(), connectionCount);
            // 发送欢迎语。
            conn->send("欢迎来到游戏排行榜网关！发送 HELP 查看指令，先 HELLO 玩家名 再 BATTLE/SUBMIT。\n");
        }
        else
        {
            // 该连接绑定的玩家名。
            std::string player;
            // 剩余连接数。
            size_t connectionCount = 0;
            {
                // 加锁清理 session。
                std::lock_guard<std::mutex> lock(sessionsMutex_);
                // 按连接名找会话。
                auto it = sessions_.find(conn->name());
                // 找到才清理。
                if (it != sessions_.end())
                {
                    // 复制玩家名（后面 erase 后迭代器失效）。
                    player = it->second.player;
                    // 删除会话。
                    sessions_.erase(it);
                }
                // 记录剩余连接数。
                connectionCount = sessions_.size();
            }

            // 没绑定过玩家，只记录断开。
            if (player.empty())
            {
                LOG_INFO("连接关闭 conn={}（未绑定玩家） connections={}",
                         conn->name(), connectionCount);
            }
            else
            {
                // 通知登录服从在线集合移除该玩家。
                nlohmann::json request;
                // 请求参数：玩家名。
                request["name"] = player;
                // 调用 Logout；失败也只记录日志，不阻塞断开。
                const nlohmann::json response = login_.Call("Logout", request);
                // 如果失败，记录错误。
                if (!response.value("ok", false))
                    LOG_WARN("登出 RPC 失败 player={} error={}", player,
                             response.value("error", std::string("unknown")));
                // 记录玩家下线。
                LOG_INFO("玩家下线 player={} conn={} connections={}",
                         player, conn->name(), connectionCount);
            }
        }
    }

    // 收到数据回调：按行拆包。
    void OnMessage(const TcpConnectionPtr &conn, Buffer *buf, Timestamp)
    {
        // 取出本次收到的全部字节；Buffer 只属于当前连接的 IO 线程。
        const std::string raw = buf->retrieveAllAsString();
        // 找到该连接的 session 指针。
        Session *session = nullptr;
        {
            // 加锁只用于保护 sessions_ 这个 map。
            std::lock_guard<std::mutex> lock(sessionsMutex_);
            // 查找会话。
            auto it = sessions_.find(conn->name());
            // 会话不存在（连接可能已关闭），直接返回。
            if (it == sessions_.end())
                return;
            // 让 session 指向 map 中的元素。
            session = &it->second;
        }
        // 说明：unordered_map 扩容不会让“元素引用/指针”失效，
        // 且同一连接的 onMessage 和 onConnection 都在同一个 IO 线程里串行执行，
        // 所以这里把 session 指针拿到锁外使用是安全的。

        // 把新数据追加到输入缓冲。
        session->input += raw;
        // 本次要发回的所有回复。
        std::string output;
        // 是否需要关闭连接。
        bool shouldClose = false;

        // 只要缓冲里还有换行符，就切出一行处理。
        while (true)
        {
            // 找换行符位置。
            const size_t newlinePos = session->input.find('\n');
            // 找不到说明还是半包，等待下次数据。
            if (newlinePos == std::string::npos)
                break;

            // 单行超长，拒绝并关闭连接。
            if (newlinePos > kMaxLineBytes)
            {
                // 回复错误。
                output += "ERR 单行指令过长，连接将被关闭。\n";
                // 标记关闭。
                shouldClose = true;
                // 清空输入。
                session->input.clear();
                // 结束拆包。
                break;
            }

            // 取出这一行（不含换行）。
            std::string line = session->input.substr(0, newlinePos);
            // 从缓冲里删掉这一行和换行。
            session->input.erase(0, newlinePos + 1);
            // 兼容 \r\n。
            if (!line.empty() && line.back() == '\r')
                line.pop_back();

            // 处理这一行。
            const LineResult result = HandleLine(conn, *session, line);
            // 追加回复。
            output += result.reply;
            // 指令要求关闭连接（QUIT 或协议错误）。
            if (result.close)
            {
                // 标记关闭。
                shouldClose = true;
                // 清空输入。
                session->input.clear();
                // 结束拆包。
                break;
            }
        }

        // 缓冲里还有超过上限的、没有换行的数据，按异常处理。
        if (!shouldClose && session->input.size() > kMaxLineBytes)
        {
            // 回复错误。
            output += "ERR 输入过长且没有换行，连接将被关闭。\n";
            // 标记关闭。
            shouldClose = true;
            // 清空输入。
            session->input.clear();
        }

        // 发送本次所有回复。
        if (!output.empty())
            conn->send(output);
        // 需要关闭时优雅关闭连接（会触发 OnConnection 的断开清理）。
        if (shouldClose)
            conn->shutdown();
    }

    // 处理一行完整指令。
    LineResult HandleLine(const TcpConnectionPtr &conn, Session &session,
                          const std::string &line)
    {
        // 默认不关闭连接。
        LineResult result;
        // 默认关闭标记为 false。
        result.close = false;

        // 记录收到的指令。
        LOG_INFO("收到指令 conn={} player={} line={}", conn->name(),
                 session.player.empty() ? "-" : session.player, TruncateForLog(line));

        // 拆成单词。
        const std::vector<std::string> words = SplitWords(line);
        // 空行。
        if (words.empty())
        {
            // 返回提示。
            result.reply = "ERR 空指令，请输入 HELP。\n";
            // 结束处理。
            return result;
        }
        // 指令名转大写。
        const std::string command = ToUpper(words[0]);

        // -------------------- HELLO：登录 --------------------
        if (command == "HELLO")
        {
            // 参数必须正好一个。
            if (words.size() != 2)
                result.reply = "ERR 用法：HELLO 玩家名\n";
            // 同一条连接只能绑定一次。
            else if (!session.player.empty())
                result.reply = "ERR 当前连接已经绑定玩家 " + session.player + "。\n";
            // 校验玩家名。
            else if (!game::ValidPlayerName(words[1]))
                result.reply = "ERR 玩家名不合法：长度 1~32 字节，不能包含空格或控制字符。\n";
            else
            {
                // 构造登录请求。
                nlohmann::json request;
                // 玩家名。
                request["name"] = words[1];
                // 调用登录服。
                const nlohmann::json response = login_.Call("Login", request);
                // 登录失败。
                if (!response.value("ok", false))
                    result.reply = "ERR 登录失败：" +
                                   response.value("error", std::string("unknown")) + "\n";
                else
                {
                    // 在会话里记录玩家名。
                    session.player = words[1];
                    // 回复成功。
                    result.reply = "OK LOGIN " + session.player + "\n";
                }
            }
        }
        // -------------------- BATTLE：打一局，再提交分数 --------------------
        else if (command == "BATTLE")
        {
            // 必须先登录。
            if (session.player.empty())
                result.reply = "ERR 请先发送 HELLO 玩家名 登录。\n";
            else
            {
                // 构造战斗请求。
                nlohmann::json fightRequest;
                // 玩家名。
                fightRequest["name"] = session.player;
                // 调战斗服拿随机分数。
                const nlohmann::json fightResponse = battle_.Call("Fight", fightRequest);
                // 战斗失败。
                if (!fightResponse.value("ok", false))
                    result.reply = "ERR 战斗失败：" +
                                   fightResponse.value("error", std::string("unknown")) + "\n";
                else
                {
                    // 战斗获得的分数。
                    const long long score = fightResponse.value("score", 0LL);
                    // 构造提交请求。
                    nlohmann::json submitRequest;
                    // 玩家名。
                    submitRequest["name"] = session.player;
                    // 分数。
                    submitRequest["score"] = score;
                    // 调排行榜服提交。
                    const nlohmann::json submitResponse = rank_.Call("Submit", submitRequest);
                    // 提交失败。
                    if (!submitResponse.value("ok", false))
                        result.reply = "ERR 提交分数失败：" +
                                       submitResponse.value("error", std::string("unknown")) + "\n";
                    else
                    {
                        // 最终最高分。
                        const long long best = submitResponse.value("best", score);
                        // 回复本次得分和最高分。
                        result.reply = "OK BATTLE " + std::to_string(score) +
                                       " 最高分 " + std::to_string(best) + "\n";
                    }
                }
            }
        }
        // -------------------- BATTLE_START：创建帧同步战斗 --------------------
        else if (command == "BATTLE_START")
        {
            if (session.player.empty())
                result.reply = "ERR 请先发送 HELLO 玩家名 登录。\n";
            else if (words.size() != 2)
                result.reply = "ERR 用法：BATTLE_START 对手玩家名\n";
            else if (!game::ValidPlayerName(words[1]) || words[1] == session.player)
                result.reply = "ERR 对手玩家名不合法。\n";
            else if (!session.battleId.empty())
                result.reply = "ERR 当前连接已经在战斗中，请先 BATTLE_ABORT。\n";
            else
            {
                nlohmann::json request;
                request["player_a"] = session.player;
                request["player_b"] = words[1];
                const nlohmann::json response = battle_.Call("Start", request);
                if (!response.value("ok", false))
                    result.reply = "ERR 创建战斗失败：" +
                                   response.value("error", std::string("unknown")) + "\n";
                else
                {
                    session.battleId = response.value("battle_id", std::string());
                    session.battleOpponent = words[1];
                    result.reply = "OK BATTLE_START " + session.battleId +
                                   " 对手=" + session.battleOpponent + "\n";
                }
            }
        }
        // -------------------- FRAME_INPUT：提交一帧操作 --------------------
        else if (command == "FRAME_INPUT")
        {
            if (session.player.empty())
                result.reply = "ERR 请先发送 HELLO 玩家名 登录。\n";
            else if (session.battleId.empty())
                result.reply = "ERR 请先发送 BATTLE_START 对手玩家名。\n";
            else if (words.size() != 4)
                result.reply = "ERR 用法：FRAME_INPUT 帧号 操作 目标\n";
            else
            {
                long long frameId = 0;
                long long action = 0;
                if (!ParseLongLong(words[1], 0, 1000000000LL, frameId) ||
                    !ParseLongLong(words[2], 0, 2, action))
                {
                    result.reply = "ERR 非法帧号或操作；操作只能是 0/1/2。\n";
                }
                else
                {
                    nlohmann::json request;
                    request["battle_id"] = session.battleId;
                    request["frame_id"] = frameId;
                    request["player"] = session.player;
                    request["action"] = action;
                    request["target"] = words[3];
                    const nlohmann::json response = battle_.Call("Input", request);
                    if (!response.value("ok", false))
                        result.reply = "ERR 帧输入失败：" +
                                       response.value("error", std::string("unknown")) + "\n";
                    else
                        result.reply = "OK FRAME_INPUT " + std::to_string(frameId) +
                                       " 分数A=" + std::to_string(response.value("score_a", 0LL)) +
                                       " 分数B=" + std::to_string(response.value("score_b", 0LL)) +
                                       " 完成=" + (response.value("finished", false) ? "1" : "0") +
                                       "\n" + response.dump() + "\n";
                }
            }
        }
        // -------------------- FRAME_REQ：补发最近三帧 --------------------
        else if (command == "FRAME_REQ")
        {
            if (session.battleId.empty())
                result.reply = "ERR 请先发送 BATTLE_START 对手玩家名。\n";
            else if (words.size() != 2)
                result.reply = "ERR 用法：FRAME_REQ 帧号\n";
            else
            {
                long long frameId = 0;
                if (!ParseLongLong(words[1], 0, 1000000000LL, frameId))
                    result.reply = "ERR 非法帧号。\n";
                else
                {
                    nlohmann::json request;
                    request["battle_id"] = session.battleId;
                    request["frame_id"] = frameId;
                    const nlohmann::json response = battle_.Call("FrameRequest", request);
                    if (!response.value("ok", false))
                        result.reply = "ERR 补帧失败：" +
                                       response.value("error", std::string("unknown")) + "\n";
                    else
                        result.reply = "OK FRAME_REQ " + response.dump() + "\n";
                }
            }
        }
        // -------------------- FRAME_STATE：返回当前帧状态和最近三帧 --------------------
        else if (command == "FRAME_STATE")
        {
            if (session.battleId.empty())
                result.reply = "ERR 请先发送 BATTLE_START 对手玩家名。\n";
            else
            {
                nlohmann::json request;
                request["battle_id"] = session.battleId;
                const nlohmann::json response = battle_.Call("State", request);
                if (!response.value("ok", false))
                    result.reply = "ERR 查询帧状态失败：" +
                                   response.value("error", std::string("unknown")) + "\n";
                else
                    result.reply = "OK FRAME_STATE " + response.dump() + "\n";
            }
        }
        // -------------------- BATTLE_ABORT：清空会话中的战斗状态 --------------------
        else if (command == "BATTLE_ABORT")
        {
            session.battleId.clear();
            session.battleOpponent.clear();
            result.reply = "OK BATTLE_ABORT\n";
        }
        // -------------------- SUBMIT：手动提交分数 --------------------
        else if (command == "SUBMIT")
        {
            // 局部变量保存解析出的分数。
            long long score = 0;
            // 参数必须正好一个。
            if (words.size() != 2)
                result.reply = "ERR 用法：SUBMIT 分数\n";
            // 必须先登录。
            else if (session.player.empty())
                result.reply = "ERR 请先发送 HELLO 玩家名 登录。\n";
            // 分数必须合法。
            else if (!ParseLongLong(words[1], 0, kMaxScore, score))
                result.reply = "ERR 分数必须是 0~1000000000 之间的整数。\n";
            else
            {
                // 构造请求。
                nlohmann::json request;
                // 玩家名。
                request["name"] = session.player;
                // 分数。
                request["score"] = score;
                // 调排行榜服。
                const nlohmann::json response = rank_.Call("Submit", request);
                // 失败。
                if (!response.value("ok", false))
                    result.reply = "ERR 提交失败：" +
                                   response.value("error", std::string("unknown")) + "\n";
                else
                    // 成功，返回最高分。
                    result.reply = "OK SUBMIT 最高分 " +
                                   std::to_string(response.value("best", score)) + "\n";
            }
        }
        // -------------------- TOP：查看前 N 名 --------------------
        else if (command == "TOP")
        {
            // 默认看前 10 名。
            long long count = 10;
            // 参数不能多于一个。
            if (words.size() > 2)
                result.reply = "ERR 用法：TOP [1~100]\n";
            // 解析 N，必须 1~100。
            else if (words.size() == 2 &&
                     !ParseLongLong(words[1], 1, kMaxTop, count))
                result.reply = "ERR TOP 的参数必须是 1~100 之间的整数。\n";
            else
            {
                // 构造请求。
                nlohmann::json request;
                // 条数。
                request["count"] = count;
                // 调排行榜服。
                const nlohmann::json response = rank_.Call("Top", request);
                // 失败。
                if (!response.value("ok", false))
                    result.reply = "ERR 查询排行失败：" +
                                   response.value("error", std::string("unknown")) + "\n";
                else
                {
                    // 榜单行。
                    nlohmann::json rows = response.contains("rows")
                                              ? response["rows"]
                                              : nlohmann::json::array();
                    // 总人数。
                    const long long total = response.value("total", 0LL);
                    // 回显条数和总人数。
                    result.reply = "OK TOP " + std::to_string(rows.size()) + " " +
                                   std::to_string(total) + "\n";
                    // 逐行拼出榜单。
                    for (const auto &row : rows)
                    {
                        // 格式：名次 玩家名 分数。
                        result.reply += std::to_string(row.value("rank", 0)) + " " +
                                        row.value("name", std::string()) + " " +
                                        std::to_string(row.value("score", 0LL)) + "\n";
                    }
                    // 结束标记。
                    result.reply += "END\n";
                }
            }
        }
        // -------------------- RANK：查询名次 --------------------
        else if (command == "RANK")
        {
            // 参数不能多于一个。
            if (words.size() > 2)
                result.reply = "ERR 用法：RANK [玩家名]\n";
            else
            {
                // 不填名字就查自己。
                const std::string target = words.size() == 2 ? words[1] : session.player;
                // 没登录又没指定名字。
                if (target.empty())
                    result.reply = "ERR 请先 HELLO 登录，或用 RANK 玩家名 查询别人。\n";
                // 名字不合法。
                else if (!game::ValidPlayerName(target))
                    result.reply = "ERR 玩家名不合法。\n";
                else
                {
                    // 构造请求。
                    nlohmann::json request;
                    // 目标玩家。
                    request["name"] = target;
                    // 调排行榜服。
                    const nlohmann::json response = rank_.Call("Rank", request);
                    // 未上榜或调用失败。
                    if (!response.value("ok", false))
                        result.reply = "ERR 玩家 " + target + " 还没有上榜。\n";
                    else
                        // 返回名次、名字和分数。
                        result.reply = "OK RANK " + std::to_string(response.value("rank", 0LL)) +
                                       " " + target + " " +
                                       std::to_string(response.value("score", 0LL)) + "\n";
                }
            }
        }
        // -------------------- WHO：在线玩家列表 --------------------
        else if (command == "WHO")
        {
            // 调登录服查询在线集合。
            const nlohmann::json response = login_.Call("Who", nlohmann::json::object());
            // 失败。
            if (!response.value("ok", false))
                result.reply = "ERR 查询在线玩家失败：" +
                               response.value("error", std::string("unknown")) + "\n";
            else
            {
                // 在线玩家数组。
                nlohmann::json players = response.contains("players")
                                             ? response["players"]
                                             : nlohmann::json::array();
                // 返回人数。
                result.reply = "OK WHO " + std::to_string(players.size());
                // 拼接名字。
                for (const auto &name : players)
                    result.reply += " " + name.get<std::string>();
                // 换行。
                result.reply += "\n";
            }
        }
        // -------------------- INFO：统计信息 --------------------
        else if (command == "INFO")
        {
            // 当前网关连接数。
            const size_t connections = ConnectionCount();
            // 在线人数从登录服查询。
            const nlohmann::json whoResponse = login_.Call("Who", nlohmann::json::object());
            // 在线人数。
            size_t online = 0;
            // 如果查询成功就取数组长度。
            if (whoResponse.value("ok", false) && whoResponse.contains("players"))
                online = whoResponse["players"].size();

            // 拼出基础信息。
            result.reply = "OK INFO 连接数=" + std::to_string(connections) +
                           " 在线=" + std::to_string(online) +
                           " 当前玩家=" +
                           (session.player.empty() ? std::string("未登录") : session.player);

            // 已登录时查询自己的最高分。
            if (!session.player.empty())
            {
                // 构造查询请求。
                nlohmann::json request;
                // 玩家名。
                request["name"] = session.player;
                // 调排行榜服。
                const nlohmann::json rankResponse = rank_.Call("Rank", request);
                // 拼上最高分。
                result.reply += " 当前最高分=";
                // 查询失败表示未上榜。
                result.reply += rankResponse.value("ok", false)
                                    ? std::to_string(rankResponse.value("score", 0LL))
                                    : std::string("暂无");
            }
            // 结束换行。
            result.reply += "\n";
        }
        // -------------------- PING --------------------
        else if (command == "PING")
            result.reply = "PONG\n";
        // -------------------- HELP --------------------
        else if (command == "HELP")
        {
            // 返回命令列表。
            result.reply =
                "OK HELP\n"
                "HELLO 玩家名      绑定玩家到当前连接\n"
                "BATTLE            兼容旧版随机战斗\n"
                "BATTLE_START 对手  创建帧同步战斗\n"
                "FRAME_INPUT 帧号 操作 目标  提交一帧输入，操作 0/1/2\n"
                "FRAME_REQ 帧号    补发最近三帧中的指定帧\n"
                "FRAME_STATE       查看当前帧状态和最近三帧\n"
                "BATTLE_ABORT      清空当前战斗状态\n"
                "SUBMIT 分数       提交成绩（只保留历史最高分）\n"
                "TOP [N]           查看前 N 名，默认 10，最多 100\n"
                "RANK [玩家名]     查看名次，不填名字就查自己\n"
                "WHO               查看在线玩家\n"
                "INFO              查看统计信息\n"
                "PING              心跳测试\n"
                "HELP              显示帮助\n"
                "QUIT              退出\n"
                "END\n";
        }
        // -------------------- QUIT --------------------
        else if (command == "QUIT")
        {
            // 回复再见。
            result.reply = "BYE 再见" +
                           (session.player.empty() ? std::string() : "，" + session.player) +
                           "\n";
            // 要求关闭连接。
            result.close = true;
        }
        // -------------------- 未知指令 --------------------
        else
            result.reply = "ERR 未知指令，请输入 HELP。\n";

        // 返回处理结果。
        return result;
    }

    // 获取当前连接数。
    size_t ConnectionCount()
    {
        // 加锁读取 sessions_ 大小。
        std::lock_guard<std::mutex> lock(sessionsMutex_);
        // 返回大小。
        return sessions_.size();
    }

    // muduo 服务器对象。
    TcpServer server_;
    // IO 线程数。
    int threadCount_;
    // 登录服代理。
    RpcProxy login_;
    // 排行榜服代理。
    RpcProxy rank_;
    // 战斗服代理。
    RpcProxy battle_;
    // 保护 sessions_。
    std::mutex sessionsMutex_;
    // 连接名 -> 会话。
    std::unordered_map<std::string, Session> sessions_;
};

// 入口。
int main(int argc, char *argv[])
{
    // 忽略 SIGPIPE。
    std::signal(SIGPIPE, SIG_IGN);

    // 初始化日志。
    if (!Logger::GetInstance().Init("logs/gateway"))
    {
        // 失败直接退出。
        std::cerr << "初始化日志失败" << std::endl;
        return 1;
    }

    // 端口默认值。
    int port = kDefaultPort;
    // 解析可选端口参数。
    if (argc > 1)
    {
        // 临时保存解析结果。
        long long value = 0;
        // 端口必须是 1~65535。
        if (!ParseLongLong(argv[1], 1, 65535, value))
        {
            // 参数非法。
            std::cerr << "端口参数不合法，必须是 1~65535 的整数" << std::endl;
            return 1;
        }
        // 转换并保存。
        port = static_cast<int>(value);
    }

    // IO 线程数默认值。
    int threadCount = 4;
    // 解析可选线程数参数。
    if (argc > 2)
    {
        // 临时保存解析结果。
        long long value = 0;
        // 线程数必须是 0~32（0 表示单线程）。
        if (!ParseLongLong(argv[2], 0, 32, value))
        {
            // 参数非法。
            std::cerr << "IO 线程数参数不合法，必须是 0~32 的整数" << std::endl;
            return 1;
        }
        // 转换并保存。
        threadCount = static_cast<int>(value);
    }

    // 创建事件循环。
    EventLoop loop;
    // 监听地址。
    InetAddress listenAddress(static_cast<uint16_t>(port));

    // 打印启动信息。
    LOG_INFO("网关启动，监听 127.0.0.1:{}，IO 线程数={}", port, threadCount);

    // 创建网关服务器。
    GatewayServer server(&loop, listenAddress, threadCount);
    // 开始监听。
    server.Start();
    // 进入事件循环，阻塞运行。
    loop.loop();

    // 正常退出。
    LOG_INFO("网关已退出");
    return 0;
}
