# exp5/sysv/Makefile —— 实验5 System V IPC（64 槽 × 4096 字节）
#
#   make          编译全部
#   make clean    清掉可执行文件和 .o
#
# 交付与验收用的四个程序：ipc_init / sender / receiver（+ ipc.o 核心）
# 两个测试与演示程序：07_ring_test / 08_no_sync_demo
# 阶段 0-3 的教学脚手架（01~06）已归档到 _archive/legacy_demos/
CC      := gcc
CFLAGS  := -Wall -Wextra -g -O0 -std=c11
BINS    := ipc_init sender receiver 07_ring_test 08_no_sync_demo
OBJS    := ipc.o

all: $(BINS)

# IPC 核心：环形队列原语 + 带信号量的收发 + 分片重组
ipc.o: ipc.c shmipc.h
	$(CC) $(CFLAGS) -c -o $@ $<

ipc_init: ipc_init.c ipc.o shmipc.h
	$(CC) $(CFLAGS) -o $@ ipc_init.c ipc.o

sender: sender.c ipc.o shmipc.h
	$(CC) $(CFLAGS) -o $@ sender.c ipc.o

receiver: receiver.c ipc.o shmipc.h
	$(CC) $(CFLAGS) -o $@ receiver.c ipc.o

07_ring_test: 07_ring_test.c ipc.o shmipc.h
	$(CC) $(CFLAGS) -o $@ 07_ring_test.c ipc.o

08_no_sync_demo: 08_no_sync_demo.c ipc.o shmipc.h
	$(CC) $(CFLAGS) -o $@ 08_no_sync_demo.c ipc.o

clean:
	rm -f $(BINS) $(OBJS)

.PHONY: all clean
