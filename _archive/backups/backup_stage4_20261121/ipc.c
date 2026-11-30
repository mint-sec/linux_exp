/* ipc.c —— IPC 核心：环形队列原语 + 带信号量的收发
 *
 * 文件里分两层，界限要分清：
 *
 *   第 1 层 ring_put / ring_get ：只操作共享内存。回答“放哪一格 / 取哪一格”，
 *                                 非阻塞，环满就返回 ENOSPC，环空就返回 ENODATA。
 *   第 2 层 ipc_send / ipc_recv：在上一层外面包一对 P/V。回答“什么时候能放 /
 *                                 什么时候能拿”，会阻塞。
 *
 * 唯一正确的组合顺序（写进报告要能讲）：
 *
 *   发送：P(SEM_FREE) → ring_put → V(SEM_USED)
 *         先拿到空位再写；写完才通知，否则接收端会读到半成品。
 *
 *   接收：P(SEM_USED) → ring_get → V(SEM_FREE)
 *         先确认有消息再读；读走立刻还空位，否则发送端白等。
 *
 * 为什么不用 SEM_UNDO：它会在进程正常退出时把做过的操作反向执行一遍。
 * 发送端 P(SEM_FREE) 之后退出，内核会把空位牌加回去，可那条消息还在环里，
 * 接收端将来还会再还一张 —— FREE 被多加，环就乱了。资源计数不能这么兜底。
 */
#include <stddef.h>        /* NULL */
#include <errno.h>
#include <sys/ipc.h>       /* ftok */
#include "shmipc.h"

/* ============================================================
 * 第 1 层：环形队列原语（非阻塞，不碰信号量）
 * ============================================================ */

/* 当前未读条数。失败返回 -1（只可能是传了 NULL）。 */
int ring_count(const struct Shared *shm)
{
    if (shm == NULL) { errno = EINVAL; return -1; }
    return shm->hdr.count;
}

/* 入队一个槽。成功 0；环满 -1/ENOSPC；参数错 -1/EINVAL。 */
int ring_put(struct Shared *shm, const struct Slot *in)
{
    if (shm == NULL || in == NULL) { errno = EINVAL; return -1; }

    /* 长度合法性在入口就拦掉，免得脏数据进了环、到接收端才炸 */
    if (in->len < 0 || in->len > SLOT_DATA) { errno = EINVAL; return -1; }

    /* 不用 head == tail 判断满：两者相等时既可能是空、也可能是满，
       必须靠显式的 count。这是第 2 阶段的核心修正。 */
    if (shm->hdr.count >= SLOT_COUNT) { errno = ENOSPC; return -1; }

    shm->slot[shm->hdr.tail] = *in;              /* 整个 64 字节一起拷 */
    shm->hdr.tail = (shm->hdr.tail + 1) % SLOT_COUNT;
    shm->hdr.count++;
    return 0;
}

/* 出队一个槽。成功 0；环空 -1/ENODATA；参数错 -1/EINVAL。 */
int ring_get(struct Shared *shm, struct Slot *out)
{
    if (shm == NULL || out == NULL) { errno = EINVAL; return -1; }

    if (shm->hdr.count <= 0) { errno = ENODATA; return -1; }

    *out = shm->slot[shm->hdr.head];
    shm->hdr.head = (shm->hdr.head + 1) % SLOT_COUNT;
    shm->hdr.count--;
    return 0;
}

/* ============================================================
 * 第 2 层：带信号量的收发（会阻塞）
 * ============================================================ */

/* 对一个计数器做 +1 / -1。减到负数时内核让本进程睡在这里，直到有人加回来。
 *
 * struct sembuf 三个字段：
 *   sem_num = 集合里第几个计数器（SEM_FREE / SEM_USED）
 *   sem_op  = 加几（-1 领一张，+1 还一张）
 *   sem_flg = 0 表示“没有就睡”；写成 IPC_NOWAIT 才是“没有就报 EAGAIN”
 */
static int sem_change(int semid, int num, int delta)
{
    struct sembuf op;

    if (semid < 0) { errno = EINVAL; return -1; }

    op.sem_num = (unsigned short)num;
    op.sem_op  = (short)delta;
    op.sem_flg = 0;

    /* semop 可能被信号打断返回 EINTR，这时应该重试而不是当成失败 */
    while (semop(semid, &op, 1) < 0) {
        if (errno == EINTR) continue;
        return -1;
    }
    return 0;
}

/* 查找已经存在的信号量集（不创建）。找不到返回 -1，errno 由 semget 给出。 */
int ipc_sem_lookup(void)
{
    key_t key = ftok(KEY_PATH, KEY_SEM);
    if (key == -1) return -1;

    return semget(key, 0, 0);       /* nsems=0、flag=0：只查找，绝不创建 */
}

/* 发送一片/一条。环满会阻塞。
 *
 * 中间那步回滚很重要：万一下面的 ring_put 失败（比如 len 非法），
 * 必须把刚领到的空位牌还回去，否则每失败一次就漏一张 FREE，
 * 攒够 SLOT_COUNT 次就永久死锁。
 */
int ipc_send(struct Shared *shm, int semid, const struct Slot *in)
{
    if (shm == NULL || in == NULL) { errno = EINVAL; return -1; }

    if (sem_change(semid, SEM_FREE, -1) < 0) return -1;      /* 没空位 → 睡 */

    if (ring_put(shm, in) < 0) {
        int saved = errno;
        (void)sem_change(semid, SEM_FREE, +1);               /* 还牌，别泄漏 */
        errno = saved;
        return -1;
    }

    return sem_change(semid, SEM_USED, +1);                  /* 写完才通知 */
}

/* 接收一条。环空会阻塞。逻辑与 ipc_send 对称。 */
int ipc_recv(struct Shared *shm, int semid, struct Slot *out)
{
    if (shm == NULL || out == NULL) { errno = EINVAL; return -1; }

    if (sem_change(semid, SEM_USED, -1) < 0) return -1;      /* 没消息 → 睡 */

    if (ring_get(shm, out) < 0) {
        int saved = errno;
        (void)sem_change(semid, SEM_USED, +1);
        errno = saved;
        return -1;
    }

    return sem_change(semid, SEM_FREE, +1);                  /* 读走就还空位 */
}
