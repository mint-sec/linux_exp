#ifndef SHMIPC_H
#define SHMIPC_H

/* ============================================================
 * shmipc.h —— 发送端和接收端唯一的“布局契约”
 *
 * 两个程序包含同一个头文件，才能保证它们看到的内存布局一模一样。
 * 共享内存里绝不能存指针，只能存下标 / 偏移，这里全部是下标。
 * ============================================================ */

#include <sys/sem.h>        /* union semun 要用到 struct semid_ds */

/* -------- 可调参数 --------
 * 开发期：4 槽 × 64 字节，方便人肉观察绕圈和阻塞。
 * 交付版：改成 64 槽 × 4096 字节，只改这两行，其余全部自动跟着变。
 */
#define SLOT_SIZE    64
#define SLOT_COUNT   4

/* 槽头固定 4 个 int = 16 字节，剩下的才放数据 */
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
    int count;          /* 当前未读条数：区分“空”与“满”的关键 */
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
_Static_assert(sizeof(struct Header) == 6 * sizeof(int), "Header 不能有编译器填充");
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
int ring_count(const struct Shared *shm);
int ring_put(struct Shared *shm, const struct Slot *in);
int ring_get(struct Shared *shm, struct Slot *out);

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

#endif
