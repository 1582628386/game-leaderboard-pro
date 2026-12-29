import os
import signal
import socket
import subprocess
import time

# 项目根目录（本脚本在 tests/ 下）。
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# 从 pid 文件读取进程号。
def read_pid(name):
    with open(os.path.join(ROOT, "runtime", "pids", name), "r") as f:
        return int(f.read().strip())

# 连接网关。
sock = socket.create_connection(("127.0.0.1", 9001), timeout=5)
# 设置读取超时（留足重连时间，但仍能检测到连接断开）。
sock.settimeout(8)
# 读掉欢迎语。
sock.recv(4096)

# 发送一行并读取回复；如果连接被关闭就抛异常。
def call(command):
    sock.sendall((command + "\n").encode())
    data = sock.recv(65536)
    if not data:
        raise RuntimeError("连接被关闭了！")
    return data.decode(errors="replace").strip()

# 先把玩家登录进去。
print(call("HELLO update_test"))
# 先打一局，让这个玩家有分数，后面 RANK 才能返回正常结果。
print("更新前 BATTLE =>", call("BATTLE"))

# 启动 rank v2（另一个端口，注册到同一个服务名）。
v2_log = open(os.path.join(ROOT, "runtime", "rank_v2.out"), "wb")
v2 = subprocess.Popen(
    ["./build/bin/rank_server", "config/rank_server_v2.json"],
    cwd=ROOT,
    stdout=v2_log,
    stderr=subprocess.STDOUT,
    start_new_session=True,
)
# 等 v2 完成启动和 ZK 注册。
time.sleep(3)
print("rank v2 已启动，pid =", v2.pid)

# 给 rank v1 发 SIGTERM，模拟旧实例下线。
v1_pid = read_pid("rank.pid")
os.kill(v1_pid, signal.SIGTERM)
print("已通知 rank v1 优雅退出，pid =", v1_pid)

# 后台循环一段时间，期间不断发指令；连接必须一直存活。
ok = 0
for i in range(20):
    time.sleep(0.3)
    try:
        # 统计单次请求耗时，观察切换瞬间是否变慢。
        start_time = time.time()
        reply = call("RANK update_test")
        cost = time.time() - start_time
        if reply.startswith("ERR"):
            print("第", i, "次请求返回业务错误:", reply, f"({cost:.2f}s)")
        else:
            print("第", i, "次请求成功:", reply, f"({cost:.2f}s)")
        ok += 1
    except Exception as e:
        print("发生异常:", e)
        break

# 再测一次 BATTLE 和 TOP，确认两个服务都能通过 ZK 找到新实例。
print("BATTLE =>", call("BATTLE"))
print("TOP 3 =>", call("TOP 3").replace("\n", " | "))

# 关闭 socket。
sock.close()

# 记录 v2 的 pid，方便后续停止。
with open(os.path.join(ROOT, "runtime", "pids", "rank_v2.pid"), "w") as f:
    f.write(str(v2.pid))

print("完成：连续成功", ok, "次，连接未断开，rank v2 pid =", v2.pid)
