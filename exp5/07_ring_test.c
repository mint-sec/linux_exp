/* 07_ring_test.c —— 环形队列原语的单元测试（单进程，不涉共享内存、不涉信号量）
 *
 * 第 5 阶段修正后的契约，必须讲清楚：
 *
 *   环（ring_put / ring_get）只负责“放哪一格 / 取哪一格”，
 *   它既不保存 count，也不判断空满。
 *   空满一律由两个计数信号量决定：SEM_FREE 和 SEM_USED。
 *
 *   为什么改成这样：count 若放在共享内存里，会被发送端 ++ 和接收端 --
 *   同时读改写，而两个计数信号量只保证“不空读、不满写”，并不互斥，
 *   于是会丢更新 —— 第 5 阶段跑 1 MiB 长消息时就撞上了这个 bug。
 *
 * 所以本测试用一个本地整数 cnt 模拟那两个信号量，严格按
 * ipc_send / ipc_recv 的调用顺序去用原语。
 */
#include <stdio.h>
#include <string.h>
#include "shmipc.h"

static int g_fail = 0;

static void check(int cond, const char *what)
{
    if (cond) {
        printf("  [PASS] %s\n", what);
    } else {
        printf("  [FAIL] %s\n", what);
        g_fail++;
    }
}

static void make_slot(struct Slot *s, int id, int len)
{
    memset(s, 0, sizeof *s);
    s->msg_id   = id;
    s->frag_idx = 0;
    s->frag_cnt = 1;
    snprintf(s->data, SLOT_DATA, "msg %d", id);
    s->len = len;                   /* 允许人为指定 0，用于空消息测试 */
}

static void reset(struct Shared *shm)
{
    memset(shm, 0, sizeof *shm);
    shm->hdr.magic      = MAGIC;
    shm->hdr.slot_count = SLOT_COUNT;
    shm->hdr.semid      = -1;
}

/* ---- 模拟 ipc_send：先看有没有空位（P(SEM_FREE)），再 ring_put ---- */
static int try_put(struct Shared *shm, int *cnt, int id)
{
    struct Slot s;

    if (*cnt >= SLOT_COUNT) return -1;      /* 相当于 P 会睡住 */
    make_slot(&s, id, 0);
    s.len = (int)strlen(s.data);
    if (ring_put(shm, &s) < 0) return -1;
    (*cnt)++;
    return 0;
}

/* ---- 模拟 ipc_recv：先看有没有消息（P(SEM_USED)），再 ring_get ---- */
static int try_get(struct Shared *shm, int *cnt, struct Slot *out)
{
    if (*cnt <= 0) return -1;               /* 相当于 P 会睡住 */
    if (ring_get(shm, out) < 0) return -1;
    (*cnt)--;
    return 0;
}

/* cnt 与 head/tail 的关系：未满时 cnt == (tail-head+N)%N；满时那个表达式绕回 0 */
static int geom_ok(const struct Shared *shm, int cnt)
{
    int wrapped = (shm->hdr.tail - shm->hdr.head + SLOT_COUNT) % SLOT_COUNT;
    if (cnt == SLOT_COUNT) return wrapped == 0;
    return cnt == wrapped;
}

int main(void)
{
    struct Shared shm;
    struct Slot   out;
    int cnt, i, ok;

    printf("=== 07 环形队列单元测试（单进程，本地 cnt 模拟两个信号量）===\n");
    printf("SLOT_COUNT=%d  SLOT_SIZE=%d  SLOT_DATA=%d  sizeof(Shared)=%zu\n\n",
           SLOT_COUNT, SLOT_SIZE, SLOT_DATA, sizeof shm);

    /* ---------------- T1 新环：空 ---------------- */
    reset(&shm); cnt = 0;
    printf("T1 新环应当是空的\n");
    check(cnt == 0, "cnt == 0");
    check(shm.hdr.head == shm.hdr.tail, "head == tail");
    check(try_get(&shm, &cnt, &out) == -1, "没有消息时不能取（协议层拦住）");

    /* ---------------- T2 填满 ---------------- */
    printf("\nT2 连续放 %d 条，应当全部成功\n", SLOT_COUNT);
    ok = 1;
    for (i = 1; i <= SLOT_COUNT; i++) {
        if (try_put(&shm, &cnt, i) != 0) ok = 0;
        if (cnt != i)                    ok = 0;
        if (!geom_ok(&shm, cnt))         ok = 0;
    }
    check(ok, "每条都成功，cnt 逐条 +1");
    check(cnt == SLOT_COUNT, "cnt == SLOT_COUNT（满）");
    check(shm.hdr.head == shm.hdr.tail,
          "满的时候 head 又追上了 tail —— 所以不能用 head==tail 判断空/满");

    /* ---------------- T3 满时协议拒写 ---------------- */
    printf("\nT3 满时再放，协议层必须拒绝\n");
    check(try_put(&shm, &cnt, 999) == -1, "没有空位时拒绝写入");
    check(cnt == SLOT_COUNT, "cnt 没变，说明没有多塞进来");

    /* ---------------- T4 按序取出 ---------------- */
    printf("\nT4 按序取出 %d 条，顺序必须是 1..%d\n", SLOT_COUNT, SLOT_COUNT);
    ok = 1;
    for (i = 1; i <= SLOT_COUNT; i++) {
        if (try_get(&shm, &cnt, &out) != 0) { ok = 0; break; }
        if (out.msg_id != i)                { ok = 0; break; }
        if (cnt != SLOT_COUNT - i)          { ok = 0; break; }
        if (!geom_ok(&shm, cnt))            { ok = 0; break; }
    }
    check(ok, "msg_id 严格 1..N，无重复、无丢失、没有 999");
    check(cnt == 0, "取完 cnt == 0");
    check(try_get(&shm, &cnt, &out) == -1, "取空后不能取");

    /* ---------------- T5 绕圈 ---------------- */
    printf("\nT5 绕圈：填满 %d 格 → 取 2 条 → 再放 2 条（写指针绕回 0 号槽）→ 全部取完\n",
           SLOT_COUNT);
    reset(&shm); cnt = 0;
    ok = 1;
    for (i = 1; i <= SLOT_COUNT; i++) if (try_put(&shm, &cnt, i) != 0) ok = 0;
    try_get(&shm, &cnt, &out);                 /* 取走 1 */
    try_get(&shm, &cnt, &out);                 /* 取走 2 */
    if (out.msg_id != 2) ok = 0;
    for (i = SLOT_COUNT + 1; i <= SLOT_COUNT + 2; i++)
        if (try_put(&shm, &cnt, i) != 0) ok = 0;
    check(ok, "绕圈写入全部成功（写指针跨过 0 号槽又回到前面）");
    check(cnt == SLOT_COUNT, "cnt == SLOT_COUNT（正好满）");

    ok = 1;
    for (i = 3; i <= SLOT_COUNT + 2; i++) {
        if (try_get(&shm, &cnt, &out) != 0) { ok = 0; break; }
        if (out.msg_id != i)                { ok = 0; break; }
    }
    check(ok, "取出顺序严格 3..N+2（绕了一圈仍然不乱）");
    check(cnt == 0, "取完 cnt == 0");

    /* ---------------- T6 0 字节消息 ---------------- */
    printf("\nT6 0 字节消息：能放能取，且与“没有消息”区分开\n");
    reset(&shm); cnt = 0;
    {
        struct Slot s;
        memset(&s, 0, sizeof s);
        s.msg_id = 42; s.frag_idx = 0; s.frag_cnt = 1; s.len = 0;
        check(cnt < SLOT_COUNT && ring_put(&shm, &s) == 0, "len=0 的消息能放进去");
        cnt++;
    }
    check(cnt == 1, "cnt 变成 1 —— 说明“有消息”");
    ok = (try_get(&shm, &cnt, &out) == 0 && out.len == 0 && out.msg_id == 42);
    check(ok, "取出来 len=0、msg_id=42");
    check(cnt == 0 && try_get(&shm, &cnt, &out) == -1, "取完后 cnt=0 且不能再取");

    /* ---------------- T7 不变式 ---------------- */
    printf("\nT7 混合放/取 30 步，每一步都检查 cnt 与 head/tail 自洽\n");
    reset(&shm); cnt = 0;
    ok = 1;
    for (i = 0; i < 30; i++) {
        if (i % 3 != 2) try_put(&shm, &cnt, i);   /* 满了会返回 -1，正常 */
        else            try_get(&shm, &cnt, &out); /* 空了会返回 -1，正常 */
        if (!geom_ok(&shm, cnt)) ok = 0;
    }
    check(ok, "30 步之后 cnt 始终与 head/tail 自洽");
    check(cnt >= 0 && cnt <= SLOT_COUNT, "cnt 始终落在 [0, SLOT_COUNT]");

    /* ---------------- T8 反证：绕过信号量会覆盖最旧的数据 ---------------- */
    printf("\nT8 反证：跳过“有没有空位”这道检查，直接 ring_put 会怎样\n");
    reset(&shm); cnt = 0;
    for (i = 1; i <= SLOT_COUNT; i++) try_put(&shm, &cnt, i);
    {
        struct Slot s;
        memset(&s, 0, sizeof s);
        s.msg_id = 888; s.frag_idx = 0; s.frag_cnt = 1; s.len = 3;
        memcpy(s.data, "BAD", 3);
        ring_put(&shm, &s);                   /* 故意不走协议 */
    }
    check(ring_get(&shm, &out) == 0 && out.msg_id == 888,
          "最旧的那条（msg 1）被 888 顶掉了 —— 这就是为什么必须有信号量把关");
    check(cnt == SLOT_COUNT, "cnt 仍然是 SLOT_COUNT，但环里已经被覆盖掉一条，数据已经错了");

    printf("\n=== 结果：%s（失败 %d 项）===\n",
           g_fail == 0 ? "全部通过" : "存在失败", g_fail);
    return g_fail == 0 ? 0 : 1;
}
