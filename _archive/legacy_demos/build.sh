#!/bin/bash
# 编译归档里的 6 个教学脚手架。
# 它们要用项目根目录的 shmipc.h 和 ipc.o（本项目在 ../../）。
cd "$(dirname "$0")" || exit 1
ROOT=$(cd ../.. && pwd)
[ -f "$ROOT/ipc.o" ] || { echo "缺少 $ROOT/ipc.o，请先在项目根目录执行 make"; exit 1; }
for f in 01_create 02_read 03_del 04_sem_init 05_block_test 06_sem_demo; do
    if gcc -Wall -Wextra -g -O0 -std=c11 -I"$ROOT" -o "$f" "$f.c" "$ROOT/ipc.o"; then
        echo "  编译成功: $f"
    else
        echo "  编译失败: $f"
    fi
done
