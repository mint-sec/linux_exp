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

int main(int argc, char **argv)
{
    int clean = 0;

    if (argc == 2 && strcmp(argv[1], "--clean") == 0) {
        clean = 1;
    } else if (argc > 1) {
        fprintf(stderr, "用法：%s [--clean]\n", argv[0]);
        return 1;
    }

    key_t ksem = ftok(KEY_PATH, KEY_SEM);
    if (ksem == -1) { perror("ftok(sem)"); return 1; }

    key_t kshm = ftok(KEY_PATH, KEY_SHM);
    if (kshm == -1) { perror("ftok(shm)"); return 1; }

    /* ---------- --clean：先删旧对象再重建 ----------
     * 改过规格（SLOT_SIZE / SLOT_COUNT）之后必须这么做：
     * shmget 遇到已存在的 key 只会沿用旧段，不会把它改大。
     */
    if (clean) {
        int old_sem = semget(ksem, 0, 0);
        if (old_sem >= 0) {
            int i;
            for (i = 0; i < SEM_NSEMS; i++) {
                int w = semctl(old_sem, i, GETNCNT);
                if (w > 0) {
                    fprintf(stderr,
                            "拒绝清理：信号量 %d 上还有 %d 个进程在等，先停掉它们\n",
                            i, w);
                    return 1;
                }
            }
            if (semctl(old_sem, 0, IPC_RMID) < 0) { perror("删除旧信号量集"); return 1; }
            printf("已删除旧信号量集 semid=%d\n", old_sem);
        }
        int old_shm = shmget(kshm, 0, 0);
        if (old_shm >= 0) {
            if (shmctl(old_shm, IPC_RMID, NULL) < 0) { perror("删除旧共享内存"); return 1; }
            printf("已删除旧共享内存 shmid=%d\n", old_shm);
        }
    }

    /* ---------- 1. 信号量集 ---------- */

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
    size_t size = sizeof(struct Shared);
    int shmid = shmget(kshm, size, IPC_CREAT | 0666);
    if (shmid < 0) {
        perror("shmget");
        /* 内核在“已有段比请求的尺寸小”时会返回 EINVAL，
           这几乎总是因为改过规格而旧段还在。给一句能照做的提示。 */
        int old = shmget(kshm, 0, 0);
        if (old >= 0) {
            struct shmid_ds ds;
            if (shmctl(old, IPC_STAT, &ds) == 0 && (size_t)ds.shm_segsz < size) {
                fprintf(stderr,
                        "旧段只有 %zu 字节，新结构体要 %zu 字节。\n"
                        "请执行  ./ipc_init --clean  删掉旧对象后重建。\n",
                        (size_t)ds.shm_segsz, size);
            }
        }
        return 1;
    }
    if (ipc_shm_size_ok(shmid) < 0) return 1;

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
    printf("  规格：%d 槽 × %d 字节 = %zu 字节缓冲（单槽正文 %d 字节）\n",
           SLOT_COUNT, SLOT_SIZE, (size_t)SLOT_COUNT * SLOT_SIZE, SLOT_DATA);
    printf("  sizeof(struct Shared) = %zu 字节\n", size);
    printf("  共享内存 key = 0x%X  shmid = %d\n", (unsigned)kshm, shmid);
    printf("  信号量   key = 0x%X  semid = %d  nsems = %d\n",
           (unsigned)ksem, semid, SEM_NSEMS);
    printf("  SEM_FREE = %d   SEM_USED = %d\n",
           semctl(semid, SEM_FREE, GETVAL), semctl(semid, SEM_USED, GETVAL));
    printf("提示：段是 IPC_CREAT 建/沿用的，物理大小看 ipcs -m\n");

    if (shmdt(p) < 0) { perror("shmdt"); return 1; }
    return 0;
}
