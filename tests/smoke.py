import socket
import time

# 连接网关。
s = socket.create_connection(("127.0.0.1", 9001), timeout=5)
# 设置读取超时。
s.settimeout(5)

# 读取欢迎语。
print(s.recv(4096).decode(errors="replace"), end="")


def send(command):
    # 发送一行指令。
    s.sendall((command + "\n").encode())
    # 等一小会儿让回复到达。
    time.sleep(0.15)
    # 读取回复。
    data = s.recv(65536).decode(errors="replace")
    # 打印。
    print(f">>> {command}")
    print(data, end="")


# 逐条测试指令。
for cmd in ["HELLO 张三", "BATTLE", "SUBMIT 500", "TOP 3", "RANK 张三", "WHO", "INFO", "PING"]:
    send(cmd)

# 退出。
send("QUIT")
# 关闭 socket。
s.close()
