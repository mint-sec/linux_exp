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
#include <stdio.h>         /* fprintf：自检失败时要说清楚 */
#include <string.h>        /* memset / memcpy */
#include <errno.h>
#include <sys/ipc.h>       /* ftok */
#include <sys/shm.h>       /* shmctl / IPC_STAT */
#include "shmipc.h"

/* ============================================================
 * 第 1 层：环形队列原语（非阻塞，不碰信号量）
 * ============================================================ */

/* 空位 / 未读条数：直接问信号量，不从共享内存里另存一份。
 * 只有一个权威来源，就不存在“两份数字对不上”这种问题。 */
int ipc_free(int semid)
{
    if (semid < 0) { errno = EINVAL; return -1; }
    return semctl(semid, SEM_FREE, GETVAL);
}

int ipc_used(int semid)
{
    if (semid < 0) { errno = EINVAL; return -1; }
    return semctl(semid, SEM_USED, GETVAL);
}

/* 入队一个槽。成功 0；环满 -1/ENOSPC；参数错 -1/EINVAL。 */
int ring_put(struct Shared *shm, const struct Slot *in)
{
    if (shm == NULL || in == NULL) { errno = EINVAL; return -1; }

    /* 长度合法性在入口就拦掉，免得脏数据进了环、到接收端才炸 */
    if (in->len < 0 || in->len > SLOT_DATA) { errno = EINVAL; return -1; }

    /* 这里不再判断“满不满”。
       满不满由调用者的 P(SEM_FREE) 决定；环里也不再保存 count ——
       它会被两端同时读改写，会丢更新（第 5 阶段踩过这个坑）。 */

    shm->slot[shm->hdr.tail] = *in;              /* 整个 64 字节一起拷 */
    shm->hdr.tail = (shm->hdr.tail + 1) % SLOT_COUNT;
    return 0;
}

/* 出队一个槽。成功 0；环空 -1/ENODATA；参数错 -1/EINVAL。 */
int ring_get(struct Shared *shm, struct Slot *out)
{
    if (shm == NULL || out == NULL) { errno = EINVAL; return -1; }

    /* 同理：空不空由调用者的 P(SEM_USED) 决定 */

    *out = shm->slot[shm->hdr.head];
    shm->hdr.head = (shm->hdr.head + 1) % SLOT_COUNT;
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
    //写入失败，信号量回滚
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

/* ============================================================
 * 第 3 层：长消息分片与重组（第 5 阶段）
 * ============================================================ */

/* 把 len 字节切成若干片，逐片 ipc_send。
 *
 * 分片是“背靠背”发的：一条消息的所有片之间不会插进别的消息，
 * 所以接收端只要连着收 frag_cnt 片就能拼回原文。
 * 这个前提成立是因为本实验只有发送端一个生产者。
 */
int ipc_send_msg(struct Shared *shm, int semid, int msg_id,
                 const char *buf, size_t len)
{
    if (shm == NULL || (buf == NULL && len > 0)) { errno = EINVAL; return -1; }
    if (len > MSG_MAX) { errno = EMSGSIZE; return -1; }

    /* len == 0 也要发一片：否则接收端永远等不到“有一条空消息” */
    size_t frag_cnt = (len == 0) ? 1 : (len + SLOT_DATA - 1) / SLOT_DATA;
    size_t i;

    for (i = 0; i < frag_cnt; i++) {
        struct Slot s;
        size_t off   = i * SLOT_DATA;              /* 本片从原文的第几字节开始 */
        size_t rest  = len - off;                  /* off <= len 恒成立 */
        size_t chunk = (rest > (size_t)SLOT_DATA) ? (size_t)SLOT_DATA : rest;

        memset(&s, 0, sizeof s);
        s.msg_id   = msg_id;
        s.frag_idx = (int)i;
        s.frag_cnt = (int)frag_cnt;
        s.len      = (int)chunk;
        if (chunk > 0) memcpy(s.data, buf + off, chunk);

        if (ipc_send(shm, semid, &s) < 0) return -1;
    }
    return 0;
}

/* 收一条完整消息：先收第一片拿到 frag_cnt，再按 frag_idx 把剩下的补齐。
 *
 * 中途遇到 frag_idx 不连续、frag_cnt 不一致、msg_id 变了，一律当 EPROTO
 * 处理并返回失败 —— 这种情况下环里的数据和我们的假设已经不一致了，
 * 继续拼只会拼出错误的正文。
 */
int ipc_recv_msg(struct Shared *shm, int semid, char *buf, size_t cap,
                 int *msg_id_out, size_t *len_out)
{
    struct Slot s;
    int first_id, n, i;
    size_t total = 0;
    int overflow = 0;

    if (shm == NULL || buf == NULL) { errno = EINVAL; return -1; }

    /* 先收第一片，从它拿到这条消息的全貌 */
    if (ipc_recv(shm, semid, &s) < 0) return -1;

    if (s.frag_cnt < 1 || s.frag_cnt > (int)FRAG_MAX || s.frag_idx != 0) {
        errno = EPROTO;
        return -1;
    }

    first_id = s.msg_id;
    n        = s.frag_cnt;

    for (i = 0; i < n; i++) {
        size_t off;

        if (i > 0) {
            if (ipc_recv(shm, semid, &s) < 0) return -1;
            if (s.msg_id != first_id || s.frag_cnt != n || s.frag_idx != i) {
                errno = EPROTO;
                return -1;
            }
        }

        if (s.len < 0 || s.len > SLOT_DATA) { errno = EPROTO; return -1; }

        off = (size_t)i * SLOT_DATA;
        if (off + (size_t)s.len > cap) {
            /* 装不下也要把剩余片收完，否则发送端会一直卡在“环满”上 */
            overflow = 1;
        } else if (s.len > 0) {
            memcpy(buf + off, s.data, (size_t)s.len);
        }
        total = off + (size_t)s.len;
    }

    if (overflow) { errno = ENOSPC; return -1; }

    if (msg_id_out) *msg_id_out = first_id;
    if (len_out)    *len_out    = total;
    return 0;
}

/* 段够不够大。返回 0 够用；-1 不够（errno = EINVAL），并打印怎么修。 */
int ipc_shm_size_ok(int shmid)
{
    struct shmid_ds ds;

    if (shmid < 0) { errno = EINVAL; return -1; }
    if (shmctl(shmid, IPC_STAT, &ds) < 0) return -1;

    if ((size_t)ds.shm_segsz < sizeof(struct Shared)) {
        fprintf(stderr,
                "段太小：共享内存段只有 %zu 字节，本程序的结构体要 %zu 字节。\n"
                "原因：改过 SLOT_SIZE / SLOT_COUNT，但旧段还在 —— "
                "shmget 遇到已有的 key 会沿用旧段，不会把它改大。\n"
                "处理：停掉所有 sender / receiver，然后执行  ./ipc_init --clean\n",
                (size_t)ds.shm_segsz, sizeof(struct Shared));
        errno = EINVAL;
        return -1;
    }
    return 0;
}

/* 启动自检。返回 0 表示两侧一致；-1 表示不一致（errno = EPROTO）。 */
int ipc_state_check(const struct Shared *shm, int semid)
{
    int free_cnt, used_cnt;

    if (shm == NULL || semid < 0) { errno = EINVAL; return -1; }

    free_cnt = semctl(semid, SEM_FREE, GETVAL);
    used_cnt = semctl(semid, SEM_USED, GETVAL);
    if (free_cnt < 0 || used_cnt < 0) return -1;      /* errno 由 semctl 给出 */

    if (free_cnt + used_cnt != SLOT_COUNT) {
        fprintf(stderr,
                "状态不一致：SEM_FREE(%d) + SEM_USED(%d) = %d，"
                "应当恒等于 SLOT_COUNT(%d)\n",
                free_cnt, used_cnt, free_cnt + used_cnt, SLOT_COUNT);
        errno = EPROTO;
        return -1;
    }

    return 0;
}
