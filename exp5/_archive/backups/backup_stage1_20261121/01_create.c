/* 01_create.c —— 创建端：建段 + 初始化环头 + 写入 10 条
 *
 * 本阶段（第 1 步）只统一结构和宏，还没有接入信号量。
 * 所以这里仍然会“写 10 条、4 槽、覆盖掉前 8 条” —— 这是第 4 层
 * 故意留下的“坏”现象，用来给第 3 步加信号量做对照。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include "shmipc.h"

int main(void)
{
    key_t key = ftok(KEY_PATH, KEY_SHM);
    if (key == -1) { perror("ftok"); return 1; }

    /* 关键改动：大小用 sizeof(struct Shared)，不再写死 4096。
       一旦把 SLOT_COUNT / SLOT_SIZE 改大，这里自动跟着变，
       不会出现“结构体长大了、段还是 4096、写越界”的坑。 */
    size_t size = sizeof(struct Shared);

    /* IPC_CREAT：不存在就创建；不加 IPC_EXCL，段已存在就直接沿用。 */
    int shmid = shmget(key, size, IPC_CREAT | 0666);
    if (shmid < 0) { perror("shmget"); return 1; }

    /* shmat：把段接进自己的地址空间。失败返回 (void*)-1，不是 NULL。 */
    char *p = shmat(shmid, NULL, 0);
    if (p == (char *)-1) { perror("shmat"); return 1; }

    struct Shared *m = (struct Shared *)p;

    printf("sizeof(struct Shared) = %zu 字节\n", size);
    printf("key = 0x%X   shmid = %d\n", (unsigned)key, shmid);

    /* ---- 初始化环头：只有创建者做这件事 ---- */
    m->hdr.magic      = MAGIC;
    m->hdr.slot_count = SLOT_COUNT;
    m->hdr.head       = 0;
    m->hdr.tail       = 0;
    m->hdr.semid      = -1;          /* 本阶段还没建信号量，占位 */

    /* ---- 写 10 条：每条只占 1 片（frag_idx=0, frag_cnt=1） ---- */
    int i;
    for (i = 0; i < 10; i++) {
        struct Slot *s = &m->slot[m->hdr.tail];

        s->msg_id   = i + 1;
        s->frag_idx = 0;
        s->frag_cnt = 1;

        /* 用 snprintf 而不是 sprintf：万一消息比槽还长，宁可变短也不越界 */
        snprintf(s->data, SLOT_DATA, "msg %d", i + 1);
        s->len = (int)strlen(s->data);      /* len 不含结尾 \0 */

        m->hdr.tail = (m->hdr.tail + 1) % SLOT_COUNT;
    }

    printf("写了 10 条，tail 现在 = %d（4 槽绕圈，前 8 条已被覆盖）\n",
           m->hdr.tail);

    /* shmdt：拆映射（对应 POSIX 的 munmap）。段本身还在。 */
    if (shmdt(p) < 0) { perror("shmdt"); return 1; }
    return 0;
}
