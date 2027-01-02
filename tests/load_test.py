#!/usr/bin/env python3
"""排行榜压测脚本：提交成绩、查询 Top/Rank，并输出延迟和错误率。"""

import argparse
import random
import socket
import time
from concurrent.futures import ThreadPoolExecutor


def read_line(sock):
    sock.settimeout(5)
    data = b""
    while b"\n" not in data:
        chunk = sock.recv(65536)
        if not chunk:
            raise RuntimeError("connection closed")
        data += chunk
    line, rest = data.split(b"\n", 1)
    return line.decode(errors="replace")


class Client:
    def __init__(self, host, port, player):
        self.sock = socket.create_connection((host, port), timeout=5)
        read_line(self.sock)
        self.player = player
        self.sock.sendall(f"HELLO {player}\n".encode())
        reply = read_line(self.sock)
        if not reply.startswith("OK"):
            raise RuntimeError(reply)
        self._buffer = b""

    def command(self, text):
        self.sock.sendall((text + "\n").encode())
        return read_line(self.sock)

    def close(self):
        try:
            self.sock.sendall(b"QUIT\n")
        finally:
            self.sock.close()


def percentile(values, p):
    if not values:
        return 0
    ordered = sorted(values)
    index = min(len(ordered) - 1, max(0, int((len(ordered) - 1) * p / 100)))
    return ordered[index]


def worker(args, player_count, requests_per_client, seed):
    random.seed(seed)
    latencies = []
    errors = 0
    count = 0
    client = Client(args.host, args.port, f"load_{seed}")
    try:
        for i in range(requests_per_client):
            player = f"load_{seed}_{random.randrange(player_count)}"
            score = random.randrange(0, 100000)
            op = random.randrange(3)
            command = f"SUBMIT {score}" if op == 0 else (f"TOP {args.top_n}" if op == 1 else f"RANK {player}")
            start = time.perf_counter()
            try:
                reply = client.command(command)
                if not reply.startswith("OK"):
                    errors += 1
            except Exception:
                errors += 1
            latencies.append((time.perf_counter() - start) * 1000)
            count += 1
    finally:
        client.close()
    return latencies, errors, count


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=9001)
    parser.add_argument("--clients", type=int, default=16)
    parser.add_argument("--requests", type=int, default=1000)
    parser.add_argument("--players", type=int, default=1000)
    parser.add_argument("--top-n", type=int, default=10)
    args = parser.parse_args()

    started = time.perf_counter()
    all_latencies = []
    errors = 0
    total = 0
    with ThreadPoolExecutor(max_workers=args.clients) as pool:
        futures = [pool.submit(worker, args, args.players, args.requests, i)
                   for i in range(args.clients)]
        for future in futures:
            latencies, client_errors, client_total = future.result()
            all_latencies.extend(latencies)
            errors += client_errors
            total += client_total
    elapsed = time.perf_counter() - started
    print(f"requests={total} errors={errors} qps={total / elapsed:.1f}")
    print(f"p50={percentile(all_latencies, 50):.2f}ms "
          f"p95={percentile(all_latencies, 95):.2f}ms "
          f"p99={percentile(all_latencies, 99):.2f}ms")


if __name__ == "__main__":
    main()
