#ifndef SHMIPC_H
#define SHMIPC_H

/* ============================================================
 * shmipc.h —— 发送端和接收端唯一的“布局契约”
 *
 * 两个程序包含同一个头文件，才能保证它们看到的内存布局一模一样。
 * 共享内存里绝不能存指针，只能存下标 / 偏移，这里全部是下标。
 * ============================================================ */

#include <stddef.h>        /* size_t */
#include <sys/sem.h>        /* union semun 要用到 struct semid_ds */

/* -------- 可调参数 --------
 * 开发期：4 槽 × 64 字节，方便人肉观察绕圈和阻塞。
 * 交付版：改成 64 槽 × 4096 字节，只改这两行，其余全部自动跟着变。
 */
#define SLOT_SIZE    4096
#define SLOT_COUNT   64

/* 槽头固定 4 个 int = 16 字节，剩下的才放数据（4096 - 16 = 4080） */
#define SLOT_HEAD    16
#define SLOT_DATA    (SLOT_SIZE - SLOT_HEAD)

/* -------- 信号量集里的下标 --------
 * 一次 semget 建出“含 2 个计数器”的集合，用下标区分谁是谁。
 */
#define SEM_FREE     0      /* 下标 0：空位牌，初值 = SLOT_COUNT */
#define SEM_USED     1      /* 下标 1：待取牌，初值 = 0 */
#define SEM_NSEMS    2      /* 集合里一共几个计数器 */

/* -------- System V 对象命名 --------
 * ftok 要“一个存在的路径 + 一个项目号”。
 * 共享内存和信号量故意用不同项目号，ipcs 里一眼能看出它们是配套的。
 */
#define KEY_PATH     "/tmp"
#define KEY_SHM      'A'    /* ftok(KEY_PATH, KEY_SHM) */
#define KEY_SEM      'B'    /* ftok(KEY_PATH, KEY_SEM) */

/* -------- 段有效性标记 -------- */
#define MAGIC        0x53484D31     /* 'S','H','M','1' */

/* -------- 长消息（分片）参数 --------
 * 一条逻辑消息最大 MSG_MAX 字节，超过就拒绝发送。
 * 分片数 = ceil(len / SLOT_DATA)，len == 0 时也占 1 片。
 */
#define MSG_MAX      (1024u * 1024u)
#define FRAG_MAX     ((MSG_MAX + SLOT_DATA - 1) / SLOT_DATA)

/* ============================================================
 * 布局
 * ============================================================ */

/* 一个槽 = 槽头（16 字节）+ 数据区 */
struct Slot {
    int  msg_id;        /* 逻辑消息号：同一条消息的所有分片共用这个号 */
    int  frag_idx;      /* 本片是第几片，从 0 开始 */
    int  frag_cnt;      /* 这条消息一共分几片 */
    int  len;           /* 本片有效字节数（不含结尾 \0），最大 SLOT_DATA */
    char data[SLOT_DATA];
};

/* 队列头：整个环的游标 */
struct Header {
    int magic;          /* 必须 == MAGIC，否则说明附到了别人的段 */
    int slot_count;     /* 冗余记录槽数，供附着端自检 */
    int head;           /* 下一个该读的槽 */
    int tail;           /* 下一个该写的槽 */
    int semid;          /* 配套信号量集 id，供附着端直接使用 */
};

struct Shared {
    struct Header hdr;
    struct Slot   slot[SLOT_COUNT];
};

/* ---- 编译期布局检查：数字不对就编译失败，而不是运行时越界 ----
 * 这几行是“契约”的可执行版本。改宏改字段之后，它们会先报错。
 */
_Static_assert(SLOT_DATA > 0,                     "槽头比槽还大，SLOT_SIZE 太小");
_Static_assert(sizeof(struct Slot) == SLOT_SIZE,   "Slot 大小必须正好等于 SLOT_SIZE");
_Static_assert(sizeof(struct Header) == 5 * sizeof(int), "Header 不能有编译器填充");
_Static_assert(sizeof(struct Shared) == sizeof(struct Header) + SLOT_COUNT * SLOT_SIZE,
               "Shared 出现意外填充，检查字段顺序");

/* System V 的 semctl 需要这个联合体，glibc 头文件故意不提供，只能自己定义。
 * 定义在公共头里，避免每个 .c 各写一份、将来改一处漏一处。
 */
union semun {
    int              val;
    struct semid_ds *buf;
    unsigned short  *array;
};

/* ============================================================
 * 环形队列原语（实现在 ipc.c）
 *
 * 这三个函数只操作共享内存，不阻塞、不碰信号量：
 *   “能不能放”“能不能拿”是同步问题，交给信号量（第 3 阶段）；
 *   “放在哪一格”“从哪一格拿”是数据结构问题，交给这里。
 *
 * 返回：成功 0；失败 -1 并设置 errno
 *       ENOSPC 环满（拒绝写入，绝不覆盖）
 *       ENODATA 环空（拒绝取出，绝不返回垃圾）
 *       EINVAL  参数非法
 * ============================================================ */
int ring_put(struct Shared *shm, const struct Slot *in);
int ring_get(struct Shared *shm, struct Slot *out);

/* 空位 / 未读数：直接读信号量，共享内存里不再另存一份 count。
 * 原因：count 会被发送端和接收端同时“读-改-写”，而两个计数信号量
 * 只保证“不空读、不满写”，并不提供互斥，共享的 count 会丢更新。
 * 信号量是唯一权威，这里只是把它的当前值读出来给人看。
 */
int ipc_free(int semid);
int ipc_used(int semid);

/* ============================================================
 * 带同步的收发（实现在 ipc.c，第 3 阶段起使用）
 *
 * 这两个函数 = “信号量 P/V” + “环形队列原语”，是唯一的正确用法：
 *
 *    发送  ipc_send：先 P(SEM_FREE) 拿空位 → ring_put → 再 V(SEM_USED) 通知
 *    接收  ipc_recv：先 P(SEM_USED) 等消息 → ring_get → 再 V(SEM_FREE) 还空位
 *
 * 顺序不能颠倒：数据没写完就 V(SEM_USED)，对方会读到半成品。
 *
 * 阻塞语义：环满时 ipc_send 会睡在 semop 里，直到有人读走一条；
 *           环空时 ipc_recv 会睡在 semop 里，直到有人写进一条。
 *
 * 返回：成功 0；失败 -1 并设置 errno（errno 来自 ftok/semget/semop/ring_*）
 * ============================================================ */
int ipc_sem_lookup(void);       /* 只查找信号量集，不创建；失败 -1 */
int ipc_send(struct Shared *shm, int semid, const struct Slot *in);
int ipc_recv(struct Shared *shm, int semid, struct Slot *out);

/* ============================================================
 * 长消息收发（第 5 阶段：分片与重组）
 *
 * ipc_send_msg：把 len 字节切成 ceil(len/SLOT_DATA) 片，逐片 ipc_send。
 *               分片是背靠背发的，中间不会插进别人的消息。
 * ipc_recv_msg：收到一片后按 frag_cnt 把剩下的收齐，按 frag_idx
 *               放回 buf 的正确偏移，拼成完整的一条。
 *
 * msg_id 由调用方（发送端）负责编号，接收端只用来核对“这些片是不是同一条”。
 * 这是“单发送端”前提下的简化：多客户端不在本次要求内。
 *
 * 返回：成功 0；失败 -1 并设置 errno
 *       EMSGSIZE len 超过 MSG_MAX
 *       ENOSPC   接收缓冲 buf 装不下
 *       EPROTO   分片元数据自相矛盾（frag_idx 不连续、frag_cnt 不一致等）
 * ============================================================ */
/* 启动自检：确认“信号量计数”自洽（没有上一次被 kill 留下的残缺状态）。
 *
 * 恒等式：SEM_FREE + SEM_USED == SLOT_COUNT（每个槽要么空、要么有主）
 *
 * 为什么要查：如果上次有进程被 kill 在 P 和 V 之间、或者 ipc_init 因为
 * 有人阻塞而拒绝执行，这两组数字就会脱节。这时发送端会在“还有空位”的
 * 假象下一直写，最后拿到一个莫名其妙的 ENOSPC。查一次，就能直接说清。
 */
int ipc_state_check(const struct Shared *shm, int semid);

/* 段大小检查：shmget 遇到已存在的 key 会沿用旧段，不会把它改大。
 * 所以改过 SLOT_SIZE/SLOT_COUNT 之后，旧段会比新结构体小 —— 直接用会越界。
 * 这个函数专门把这种情况拦下来，并告诉用户去 ./ipc_init --clean。 */
int ipc_shm_size_ok(int shmid);

int ipc_send_msg(struct Shared *shm, int semid, int msg_id,
                 const char *buf, size_t len);
int ipc_recv_msg(struct Shared *shm, int semid, char *buf, size_t cap,
                 int *msg_id_out, size_t *len_out);

#endif
