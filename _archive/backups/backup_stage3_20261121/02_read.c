/* 02_read.c —— 接收端：校验 magic / 槽数，用 ipc_recv 读走 10 条
 *
 * 第 3 阶段起，接收走 ipc_recv：
 *   先 P(SEM_USED) 等消息，没有就睡在这里，直到发送端写进一条。
 *   读走之后立刻 V(SEM_FREE) 还空位，发送端才能继续写。
 *
 * 必须可写附着：ring_get 要写回 head 和 count。
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/sem.h>
#include "shmipc.h"

#define RECV_COUNT 10

int main(void)
{
    key_t key = ftok(KEY_PATH, KEY_SHM);
    if (key == -1) { perror("ftok"); return 1; }

    int semid = ipc_sem_lookup();
    if (semid < 0) {
        fprintf(stderr, "找不到信号量集：%s\n请先运行 ./04_sem_init\n", strerror(errno));
        return 1;
    }

    int shmid = shmget(key, 0, 0);          /* 只查找，不创建 */
    if (shmid < 0) { perror("shmget（请先运行 01_create）"); return 1; }

    char *p = shmat(shmid, NULL, 0);        /* 可写附着：要推进 head */
    if (p == (char *)-1) { perror("shmat"); return 1; }

    struct Shared *m = (struct Shared *)p;

    /* 第 1 步：校验 magic，确认这是自己的段 */
    if (m->hdr.magic != MAGIC) {
        fprintf(stderr, "magic 不对(0x%X)，这不是我的段，退出\n", m->hdr.magic);
        if (shmdt(p) < 0) { perror("shmdt"); }
        return 1;
    }

    /* 第 2 步：校验槽数，两端 SLOT_COUNT 不一致时取模会算错格子 */
    if (m->hdr.slot_count != SLOT_COUNT) {
        fprintf(stderr, "槽数不一致：段里 %d，本程序 %d，退出\n",
                m->hdr.slot_count, SLOT_COUNT);
        if (shmdt(p) < 0) { perror("shmdt"); }
        return 1;
    }

    printf("sizeof(struct Shared) = %zu 字节   key = 0x%X   shmid = %d   semid = %d\n",
           sizeof(struct Shared), (unsigned)key, shmid, semid);
    printf("段里记录的 semid = %d（应当是同一个）\n", m->hdr.semid);
    printf("magic=0x%X  slot_count=%d  count=%d  head=%d  tail=%d\n",
           m->hdr.magic, m->hdr.slot_count, m->hdr.count,
           m->hdr.head, m->hdr.tail);
    printf("开始收 %d 条。没有消息时会睡在这里等\n", RECV_COUNT);

    int n;
    for (n = 1; n <= RECV_COUNT; n++) {
        struct Slot s;

        printf("  等第 %2d 条 ... ", n);
        fflush(stdout);

        if (ipc_recv(m, semid, &s) < 0) {
            printf("失败：%s\n", strerror(errno));
            return 1;
        }

        printf("收到 msg_id=%2d  frag=%d/%d  len=%d  data=\"%.*s\"（环里还剩 %d 条）\n",
               s.msg_id, s.frag_idx, s.frag_cnt, s.len, s.len, s.data, ring_count(m));
        fflush(stdout);
    }

    printf("\n%d 条全部收完。count=%d  SEM_FREE=%d  SEM_USED=%d\n",
           RECV_COUNT, m->hdr.count,
           semctl(semid, SEM_FREE, GETVAL), semctl(semid, SEM_USED, GETVAL));

    if (shmdt(p) < 0) { perror("shmdt"); return 1; }
    return 0;
}
