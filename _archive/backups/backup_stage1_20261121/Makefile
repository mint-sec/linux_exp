# exp5/sysv/Makefile —— 实验5 System V IPC（开发期 4 槽 × 64 字节）
CC      := gcc
CFLAGS  := -Wall -Wextra -g -O0 -std=c11
BINS    := 01_create 02_read 03_del 04_sem_init 05_block_test 06_sem_demo

all: $(BINS)

01_create: 01_create.c shmipc.h
	$(CC) $(CFLAGS) -o $@ $<

02_read: 02_read.c shmipc.h
	$(CC) $(CFLAGS) -o $@ $<

03_del: 03_del.c shmipc.h
	$(CC) $(CFLAGS) -o $@ $<

04_sem_init: 04_sem_init.c shmipc.h
	$(CC) $(CFLAGS) -o $@ $<

05_block_test: 05_block_test.c shmipc.h
	$(CC) $(CFLAGS) -o $@ $<

06_sem_demo: 06_sem_demo.c
	$(CC) $(CFLAGS) -o $@ $<

clean:
	rm -f $(BINS) ./*.o

.PHONY: all clean
