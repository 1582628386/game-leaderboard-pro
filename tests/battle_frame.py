import socket
import time


def reader(sock):
    sock.settimeout(2)
    buf = b""
    while b"\n" not in buf:
        buf += sock.recv(65536)
    line, rest = buf.split(b"\n", 1)
    return line.decode(errors="replace"), rest


def send_line(sock, text):
    sock.sendall((text + "\n").encode())
    reply, _ = reader(sock)
    print(f">>> {text}\n{reply}")
    return reply


def connect_and_login(player):
    sock = socket.create_connection(("127.0.0.1", 9001), timeout=5)
    welcome, _ = reader(sock)
    print(welcome)
    assert send_line(sock, f"HELLO {player}").startswith("OK LOGIN")
    return sock


a = connect_and_login("frame_a")
b = connect_and_login("frame_b")

reply = send_line(a, "BATTLE_START frame_b")
assert reply.startswith("OK BATTLE_START")
battle_id = reply.split()[2]

# 先提交 frame 1，检查乱序窗口是否等待缺失的 frame 0。
reply = send_line(a, "FRAME_INPUT 1 0 frame_b")
assert '"next_frame":0' in reply or '"next_frame": 0' in reply
reply = send_line(a, "FRAME_INPUT 0 0 frame_b")
assert '"next_frame":2' in reply or '"next_frame": 2' in reply

# 连续推进到 frame 5，验证最近三帧只保留 frame 2、3、4。
for frame_id in range(2, 5):
    reply = send_line(a, f"FRAME_INPUT {frame_id} 0 frame_b")
    assert "OK FRAME_INPUT" in reply
reply = send_line(b, "FRAME_INPUT 5 1 frame_a")
assert "OK FRAME_INPUT" in reply

reply = send_line(a, "FRAME_REQ 4")
assert reply.startswith("OK FRAME_REQ")
reply = send_line(a, "FRAME_REQ 1")
assert reply.startswith("ERR 补帧失败")

send_line(a, "QUIT")
send_line(b, "QUIT")
a.close()
b.close()
