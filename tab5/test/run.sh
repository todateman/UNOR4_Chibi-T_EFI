#!/bin/sh
# 画面と USB を除いた部分（MAP モデル・プロトコル・操作と安全ガード）を PC 上でテストする。実機は要らない。
set -eu
cd "$(dirname "$0")"
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT
${CXX:-c++} -std=c++17 -Wall -Wextra -g -fsanitize=address,undefined \
  test_main.cpp ../src/map_model.cpp ../src/protocol.cpp ../src/app.cpp -o "$OUT/t"
"$OUT/t" ../..
