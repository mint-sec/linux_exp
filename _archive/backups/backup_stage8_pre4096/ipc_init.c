/* ipc_init.c —— 只做初始化，不碰任何数据收发
 *
 * 职责（第 4 阶段从 01/04 里剥离出来的）：
 *   1. 建信号量集，设初值 SEM_FREE = SLOT_COUNT、SEM_USED = 0
 *   2. 建共享内存段，填环头（magic / slot_count / head / tail / count / semid）
 *
 * 为什么必须分离：发送端和接收端每次启动都重新初始化环头，
 * 就会把对方正在用的 head/tail 冲掉。初始化只允许这个程序做一次。
 *
 * 建对象的顺序固定为“先信号量、后共享内存”，
 * 这样填环头时已经有 semid 可以写进去。
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/ipc.h>
#include <sys/sem.h>
#include <sys/shm.h>
#include "shmipc.h"

int main(void)
{
    /* ---------- 1. 信号量集 ---------- */
    key_t ksem = ftok(KEY_PATH, KEY_SEM);
    if (ksem == -1) { perror("ftok(sem)"); return 1; }

    int semid = semget(ksem, SEM_NSEMS, IPC_CREAT | 0666);
    if (semid < 0) { perror("semget"); return 1; }

    /* 重建之前先看一眼有没有人在等。
       如果某个计数器的 ncount > 0，说明还有进程阻塞在 semop 上，
       这时候 SETVAL 会把它们脚下的小板凳抽掉，计数直接错乱。
       所以宁可拒绝，也不要在有等待者时重建。 */
    int i;
    for (i = 0; i < SEM_NSEMS; i++) {
        int waiters = semctl(semid, i, GETNCNT);
        if (waiters < 0) { perror("semctl(GETNCNT)"); return 1; }
        if (waiters > 0) {
            fprintf(stderr,
                    "拒绝初始化：信号量 %d 上还有 %d 个进程在等，\n"
                    "说明另一端还在运行。请先停掉 sender / receiver 再重来。\n",
                    i, waiters);
            return 1;
        }
    }

    union semun arg;

    arg.val = SLOT_COUNT;
    if (semctl(semid, SEM_FREE, SETVAL, arg) < 0) { perror("SETVAL SEM_FREE"); return 1; }

    arg.val = 0;
    if (semctl(semid, SEM_USED, SETVAL, arg) < 0) { perror("SETVAL SEM_USED"); return 1; }

    /* ---------- 2. 共享内存 ---------- */
    key_t kshm = ftok(KEY_PATH, KEY_SHM);
    if (kshm == -1) { perror("ftok(shm)"); return 1; }

    size_t size = sizeof(struct Shared);
    int shmid = shmget(kshm, size, IPC_CREAT | 0666);
    if (shmid < 0) { perror("shmget"); return 1; }

    char *p = shmat(shmid, NULL, 0);
    if (p == (char *)-1) { perror("shmat"); return 1; }

    struct Shared *m = (struct Shared *)p;

    m->hdr.magic      = MAGIC;
    m->hdr.slot_count = SLOT_COUNT;
    m->hdr.head       = 0;
    m->hdr.tail       = 0;
    m->hdr.semid      = semid;

    /* 顺手把槽区清零，免得上一轮残留的旧内容在报告截图里格外显眼 */
    memset(m->slot, 0, sizeof m->slot);

    /* 自检：确认刚设定好的计数是自洽的 */
    if (ipc_state_check(m, semid) < 0) {
        fprintf(stderr, "自检失败：初始化结果不自洽\n");
        if (shmdt(p) < 0) { perror("shmdt"); }
        return 1;
    }

    printf("初始化完成（自检通过：FREE + USED = %d = SLOT_COUNT）\n", SLOT_COUNT);
    printf("  sizeof(struct Shared) = %zu 字节（结构体要 %zu）\n", size, size);
    printf("  共享内存 key = 0x%X  shmid = %d\n", (unsigned)kshm, shmid);
    printf("  信号量   key = 0x%X  semid = %d  nsems = %d\n",
           (unsigned)ksem, semid, SEM_NSEMS);
    printf("  SEM_FREE = %d   SEM_USED = %d\n",
           semctl(semid, SEM_FREE, GETVAL), semctl(semid, SEM_USED, GETVAL));
    printf("提示：段是 IPC_CREAT 建/沿用的，物理大小看 ipcs -m\n");

    if (shmdt(p) < 0) { perror("shmdt"); return 1; }
    return 0;
}
