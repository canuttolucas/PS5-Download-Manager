#!/usr/bin/env python3
"""Saves the PS5's kernel log on the PC while klogsrv runs: capture.py <PS5_IP> [folder] [--port 3232]

Every line gets the PC's time and is on the disk before the next one is read, so the file holds the last
lines a console sent before it froze. It connects again by itself, and Ctrl+C ends it.
"""
import argparse
import os
import socket
import sys
import time
from pathlib import Path

RETRY_S = 3
CONNECT_S = 5


def stamp():
    now = time.time()
    return time.strftime("%Y-%m-%d %H:%M:%S", time.localtime(now)) + f".{int(now % 1 * 1000):03d}"


def connect(host, port):
    s = socket.create_connection((host, port), timeout=CONNECT_S)
    s.settimeout(None)
    # A frozen console closes nothing: only keepalive tells that it is gone, here after about 15 s
    s.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)
    for name, value in (("TCP_KEEPIDLE", 5), ("TCP_KEEPINTVL", 5), ("TCP_KEEPCNT", 2)):
        if hasattr(socket, name):
            s.setsockopt(socket.IPPROTO_TCP, getattr(socket, name), value)
    return s


def main():
    p = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    p.add_argument("host")
    p.add_argument("folder", nargs="?", default="ps5-logs", type=Path)
    p.add_argument("--port", type=int, default=3232)
    a = p.parse_args()

    a.folder.mkdir(parents=True, exist_ok=True)
    path = a.folder / time.strftime("klog-%Y%m%d-%H%M%S.log")
    print(f"writing {path}, Ctrl+C to end", flush=True)
    waiting = False
    with open(path, "ab", buffering=0) as f:

        def put(line):
            f.write(f"[{stamp()}] ".encode() + line + b"\n")
            os.fsync(f.fileno())

        def note(text):
            put(b"--- " + text.encode())
            print(f"{stamp()} {text}", flush=True)

        try:
            while True:
                try:
                    s = connect(a.host, a.port)
                except OSError as e:
                    if not waiting:
                        note(f"no answer from {a.host}:{a.port} ({e}), trying again every {RETRY_S} s")
                    waiting = True
                    time.sleep(RETRY_S)
                    continue
                waiting = False
                note(f"connected to {a.host}:{a.port}")
                rest, why = b"", "closed by the console"
                with s:
                    while True:
                        try:
                            data = s.recv(65536)
                        except OSError as e:
                            why = str(e)
                            break
                        if not data:
                            break
                        *lines, rest = (rest + data).split(b"\n")
                        for line in lines:
                            put(line.rstrip(b"\r"))
                if rest:
                    put(rest)
                note(f"connection lost: {why}")
                time.sleep(RETRY_S)
        except KeyboardInterrupt:
            note("ended here")
    return 0


if __name__ == "__main__":
    sys.exit(main())
