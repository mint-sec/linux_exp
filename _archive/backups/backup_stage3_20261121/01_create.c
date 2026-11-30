/* 01_create.c —— 发送端：建段 + 初始化环头 + 发 10 条
 *
 * 第 3 阶段起，发送走 ipc_send：
 *   先 P(SEM_FREE) 领空位，领不到就睡在这里，直到接收端读走一条。
 * 所以 4 个槽发 10 条也能全部发出去 —— 只是中途会停住等人。
 *
 * 运行方式（必须两个终端，或者 ./01_create & ./02_read）：
 *   终端 A: ./01_create      ← 发到第 5 条会停住，等终端 B
 *   终端 B: ./02_read        ← 读走一条，A 就醒一次
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/sem.h>
#include "shmipc.h"

#define SEND_COUNT 10

int main(void)
{
    key_t key = ftok(KEY_PATH, KEY_SHM);
    if (key == -1) { perror("ftok"); return 1; }

    /* 信号量集由 04_sem_init 创建（初始化与收发分离），这里只查找 */
    int semid = ipc_sem_lookup();
    if (semid < 0) {
        fprintf(stderr, "找不到信号量集：%s\n请先运行 ./04_sem_init\n", strerror(errno));
        return 1;
    }

    size_t size = sizeof(struct Shared);
    int shmid = shmget(key, size, IPC_CREAT | 0666);
    if (shmid < 0) { perror("shmget"); return 1; }

    char *p = shmat(shmid, NULL, 0);
    if (p == (char *)-1) { perror("shmat"); return 1; }

    struct Shared *m = (struct Shared *)p;

    printf("sizeof(struct Shared) = %zu 字节   key = 0x%X   shmid = %d   semid = %d\n",
           size, (unsigned)key, shmid, semid);

    /* ---- 初始化环头：只有创建者做这件事 ---- */
    m->hdr.magic      = MAGIC;
    m->hdr.slot_count = SLOT_COUNT;
    m->hdr.count      = 0;
    m->hdr.head       = 0;
    m->hdr.tail       = 0;
    m->hdr.semid      = semid;       /* 记下来，方便接收端自检 */

    printf("开始发 %d 条。若没有接收端，第 5 条会停住等你（这就是阻塞）\n", SEND_COUNT);

    int i;
    for (i = 1; i <= SEND_COUNT; i++) {
        struct Slot s;
        memset(&s, 0, sizeof s);
        s.msg_id   = i;
        s.frag_idx = 0;
        s.frag_cnt = 1;
        snprintf(s.data, SLOT_DATA, "msg %d", i);
        s.len = (int)strlen(s.data);

        /* 这一行先打出来，卡住时就能看到它停在“发送第 5 条”上 */
        printf("  发送第 %2d 条 ... ", i);
        fflush(stdout);

        if (ipc_send(m, semid, &s) < 0) {
            printf("失败：%s\n", strerror(errno));
            return 1;
        }
        printf("已入队（环里 %d 条未读）\n", ring_count(m));
        fflush(stdout);
    }

    printf("\n%d 条全部发出。count=%d  SEM_FREE=%d  SEM_USED=%d\n",
           SEND_COUNT, m->hdr.count,
           semctl(semid, SEM_FREE, GETVAL), semctl(semid, SEM_USED, GETVAL));

    if (shmdt(p) < 0) { perror("shmdt"); return 1; }
    return 0;
}
