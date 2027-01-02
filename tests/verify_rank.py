#!/usr/bin/env python3
"""检查 Redis 分片排行榜与 MySQL player_scores 是否一致。"""

import argparse
import json
import os
import subprocess


def mysql_query(sql, args):
    command = ["mysql", "-N", "-B", "-h", args.mysql_host, "-u", args.mysql_user,
               args.mysql_database, "-e", sql]
    if args.mysql_password:
        command.insert(2, f"-p{args.mysql_password}")
    return subprocess.check_output(command, text=True).strip()


def redis_cli(args, *items):
    command = ["redis-cli", "-h", args.redis_host, "-p", str(args.redis_port)]
    if args.redis_password:
        command += ["-a", args.redis_password]
    return subprocess.check_output(command + list(items), text=True).strip()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--top-n", type=int, default=10)
    parser.add_argument("--shards", type=int, default=1)
    parser.add_argument("--key", default="leaderboard")
    parser.add_argument("--mysql-host", default=os.getenv("MYSQL_HOST", "127.0.0.1"))
    parser.add_argument("--mysql-user", default=os.getenv("MYSQL_USER", "root"))
    parser.add_argument("--mysql-password", default=os.getenv("MYSQL_PASSWORD", ""))
    parser.add_argument("--mysql-database", default=os.getenv("MYSQL_DATABASE", "game_leaderboard"))
    parser.add_argument("--redis-host", default="127.0.0.1")
    parser.add_argument("--redis-port", type=int, default=6379)
    parser.add_argument("--redis-password", default="")
    args = parser.parse_args()

    rows = mysql_query("SELECT name, best_score FROM player_scores", args)
    expected = {}
    for line in rows.splitlines():
        if not line:
            continue
        name, score = line.split("\t")
        expected[name] = int(score)

    candidates = []
    for shard in range(max(1, args.shards)):
        key = args.key if args.shards <= 1 else f"{args.key}:shard:{shard}"
        raw = redis_cli(args, "ZREVRANGE", key, "0", str(args.top_n * 2), "WITHSCORES")
        values = raw.splitlines()
        for i in range(0, len(values) - 1, 2):
            name, score = values[i], int(values[i + 1])
            candidates.append({"name": name, "score": score})
            if expected.get(name) != score:
                raise SystemExit(f"mismatch {name}: mysql={expected.get(name)} redis={score}")

    actual = sorted(candidates, key=lambda row: (-row["score"], row["name"]))[:args.top_n]
    wanted = sorted(expected.items(), key=lambda item: (-item[1], item[0]))[:args.top_n]
    if [(row["name"], row["score"]) for row in actual] != wanted:
        raise SystemExit("top ranking mismatch")

    print(json.dumps({"ok": True, "players": len(expected), "top": actual}, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
