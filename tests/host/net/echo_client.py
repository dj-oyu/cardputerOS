#!/usr/bin/env python3
"""Host side of the emulator network test: connect to the guest's echo server
through the slirp host forward (127.0.0.1:<port> -> guest:22), send random data
in chunks, verify the echo. Usage: echo_client.py PORT [BYTES]"""
import os
import socket
import sys
import time


def main():
    port = int(sys.argv[1])
    total = int(sys.argv[2]) if len(sys.argv) > 2 else 200000
    data = os.urandom(total)
    deadline = time.time() + 20
    while True:
        try:
            s = socket.create_connection(("127.0.0.1", port), timeout=10)
            break
        except OSError as e:
            if time.time() > deadline:
                print(f"echo_client: connect failed: {e}")
                return 1
            time.sleep(0.5)
    s.settimeout(10)
    t0 = time.time()
    sent = 0
    got = bytearray()
    chunk = 7000
    while sent < total:
        n = min(chunk, total - sent)
        s.sendall(data[sent:sent + n])
        sent += n
        while len(got) < sent:
            b = s.recv(65536)
            if not b:
                print("echo_client: connection closed early")
                return 1
            got += b
    s.close()
    dt = time.time() - t0
    if bytes(got) != data:
        print("echo_client: MISMATCH")
        return 1
    print(f"echo_client: {total} bytes echoed OK in {dt*1000:.0f} ms ({total/1024/dt:.0f} KiB/s)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
