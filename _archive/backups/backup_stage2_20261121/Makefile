# exp5/sysv/Makefile —— 实验5 System V IPC（开发期 4 槽 × 64 字节）
#
#   make            编译全部
#   make 07_ring_test   只编译环形队列单元测试
#   make clean      清掉可执行文件和 .o
CC      := gcc
CFLAGS  := -Wall -Wextra -g -O0 -std=c11
BINS    := 01_create 02_read 03_del 04_sem_init 05_block_test 06_sem_demo 07_ring_test
OBJS    := ipc.o

all: $(BINS)

# 环形队列原语，被 01/02/07 共用
ipc.o: ipc.c shmipc.h
	$(CC) $(CFLAGS) -c -o $@ $<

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
