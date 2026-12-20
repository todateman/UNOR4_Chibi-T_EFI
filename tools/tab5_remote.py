#!/usr/bin/env python3
"""Tab5 用 MAP チューナ（tab5/）を PC から確認するための小道具。

Tab5 の USB-C を PC につなぐと、画面の取り込みとキー・タッチの代行ができる。
ECU とは通信しない（ECU は Tab5 の USB-A 側につながっている）。

使い方:
  python3 tools/tab5_remote.py status verify
  python3 tools/tab5_remote.py screenshot out.png
  python3 tools/tab5_remote.py key down key down key + screenshot out.png
  python3 tools/tab5_remote.py tap 60 690 wait 0.5 screenshot menu.png

キー名: up down left right enter esc bs del tab space と 1 文字のキー。
        ctrl+z、aa+down のように修飾キーを付けられる。
pyserial が必要（PlatformIO の Python には入っている: ~/.platformio/penv/bin/python）。
"""

import sys
import time

import serial
from serial.tools import list_ports

ESPRESSIF_VID = 0x303A


def find_port():
    ports = [p.device for p in list_ports.comports() if p.vid == ESPRESSIF_VID]
    if len(ports) != 1:
        sys.exit(f"Tab5 のポートを特定できません: {ports}（--port で指定してください）")
    return ports[0]


def open_port(device):
    # DTR/RTS は既定（両方 True）のまま開く。変えると ESP32-P4 の USB-Serial-JTAG がチップをリセットする
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = device, 115200, 0.2
    s.open()
    s.reset_input_buffer()
    return s


def command(s, line, prefix=(b"OK", b"ERR"), timeout=3.0):
    s.write(line.encode() + b"\n")
    end = time.time() + timeout
    while time.time() < end:
        got = s.readline()
        if got.startswith(prefix):
            return got.decode(errors="replace").strip()
    sys.exit(f"{line!r} に応答がありません")


def screenshot(s, path):
    size = int(command(s, "screenshot", (b"PNG ",), 10.0).split()[1])
    data, end = b"", time.time() + 20
    while len(data) < size and time.time() < end:
        data += s.read(size - len(data))
    if len(data) != size or not data.startswith(b"\x89PNG") or b"IEND" not in data[-12:]:
        sys.exit(f"画面の受信に失敗しました（{len(data)}/{size} バイト）")
    with open(path, "wb") as f:
        f.write(data)
    print(f"{path}: {size} バイト")


def main():
    args = sys.argv[1:]
    port = None
    if args[:1] == ["--port"]:
        port, args = args[1], args[2:]
    if not args or args[0] in ("-h", "--help"):
        sys.exit(__doc__)
    s = open_port(port or find_port())
    while args:
        op = args.pop(0)
        if op == "status":
            print(command(s, "status", (b"conn=",)))
            print(s.readline().decode(errors="replace").strip())
        elif op == "verify":     # 表示と canvas の違う画素数（0 なら転送は正しい）
            print("違う画素:", command(s, "verify", (b"OK",), 15.0).split()[1])
        elif op == "screenshot":
            screenshot(s, args.pop(0))
        elif op == "key":
            command(s, f"key {args.pop(0)}")
        elif op == "tap":
            command(s, f"tap {args.pop(0)} {args.pop(0)}")
        elif op == "drag":
            command(s, f"drag {args.pop(0)} {args.pop(0)} {args.pop(0)}")
        elif op == "wait":
            time.sleep(float(args.pop(0)))
        else:
            sys.exit(f"不明な操作: {op}")


if __name__ == "__main__":
    main()
