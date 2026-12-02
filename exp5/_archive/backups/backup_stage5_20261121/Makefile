# exp5/sysv/Makefile —— 实验5 System V IPC（开发期 4 槽 × 64 字节）
#
# 交付用的三个程序：
#   ./ipc_init     初始化（建段 + 建信号量 + 填环头），只跑一次
#   ./sender       发送端，从 stdin 逐行读，长期运行
#   ./receiver     接收端，长期运行
#
# 01~07 是分阶段的教学验证件，保留作为实验记录。
CC      := gcc
CFLAGS  := -Wall -Wextra -g -O0 -std=c11
BINS    := ipc_init sender receiver \
	       01_create 02_read 03_del 04_sem_init 05_block_test 06_sem_demo 07_ring_test
OBJS    := ipc.o

all: $(BINS)

# IPC 核心：环形队列原语 + 带信号量的收发
ipc.o: ipc.c shmipc.h
	$(CC) $(CFLAGS) -c -o $@ $<

ipc_init: ipc_init.c ipc.o shmipc.h
	$(CC) $(CFLAGS) -o $@ ipc_init.c ipc.o

sender: sender.c ipc.o shmipc.h
	$(CC) $(CFLAGS) -o $@ sender.c ipc.o

receiver: receiver.c ipc.o shmipc.h
	$(CC) $(CFLAGS) -o $@ receiver.c ipc.o

01_create: 01_create.c ipc.o shmipc.h
	$(CC) $(CFLAGS) -o $@ 01_create.c ipc.o

02_read: 02_read.c ipc.o shmipc.h
	$(CC) $(CFLAGS) -o $@ 02_read.c ipc.o

03_del: 03_del.c shmipc.h
	$(CC) $(CFLAGS) -o $@ $<

04_sem_init: 04_sem_init.c shmipc.h
	$(CC) $(CFLAGS) -o $@ $<

05_block_test: 05_block_test.c shmipc.h
	$(CC) $(CFLAGS) -o $@ $<

06_sem_demo: 06_sem_demo.c
	$(CC) $(CFLAGS) -o $@ $<

07_ring_test: 07_ring_test.c ipc.o shmipc.h
	$(CC) $(CFLAGS) -o $@ 07_ring_test.c ipc.o

clean:
	rm -f $(BINS) $(OBJS)

.PHONY: all clean
