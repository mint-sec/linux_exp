/* ipc.c —— 环形队列原语：只操作共享内存，不涉及信号量
 *
 * 分工必须分清：
 *   本文件  ：怎么把一条消息放进环里 / 从环里拿出来（数据结构问题）
 *   信号量  ：什么时候允许放 / 允许拿（同步问题，第 3 阶段接入）
 *
 * 所以这三个函数都是"非阻塞"的：
 *   环满 → ring_put 返回 -1，绝不覆盖还没被读走的数据；
 *   环空 → ring_get 返回 -1，绝不把垃圾当成消息返回。
 * 阻塞由调用者在外面用 semop 完成，本文件不知道信号量的存在。
 */
#include <stddef.h>      /* NULL */
#include <errno.h>
#include "shmipc.h"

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
