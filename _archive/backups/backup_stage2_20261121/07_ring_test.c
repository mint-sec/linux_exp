/* 07_ring_test.c —— 环形队列原语的单元测试
 *
 * 特点：单进程、不用共享内存、不用信号量，就是一个普通结构体放在栈上。
 *
 * 为什么先测这个：把"格子对不对"和"同步对不对"分开。
 * 第 3 阶段接上信号量如果出问题，就能确定不是队列逻辑的错。
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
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

/* 造一个测试槽：msg_id 决定内容，默认带 NUL 结尾，len 不含 \0 */
static void make_slot(struct Slot *s, int id)
{
    memset(s, 0, sizeof *s);
    s->msg_id   = id;
    s->frag_idx = 0;
    s->frag_cnt = 1;
    snprintf(s->data, SLOT_DATA, "msg %d", id);
    s->len = (int)strlen(s->data);
}

static void reset(struct Shared *shm)
{
    memset(shm, 0, sizeof *shm);
    shm->hdr.magic      = MAGIC;
    shm->hdr.slot_count = SLOT_COUNT;
    shm->hdr.semid      = -1;
}

/* 一致性检查：只有"未满"时才要求 count == (tail - head + N) % N
 *
 * 为什么不能无条件成立？因为满（count == N）的时候，tail 刚好追上 head，
 * (tail - head + N) % N 会绕回 0 —— 和"空"一模一样。
 * 这个绕回本身就是"两个游标无法表达满"的证据，也正是必须加 count 的原因。
 * 所以：满时要求 wrapped == 0；未满时要求 count == wrapped。
 */
static int invariant_ok(const struct Shared *shm)
{
    int wrapped = (shm->hdr.tail - shm->hdr.head + SLOT_COUNT) % SLOT_COUNT;

    if (shm->hdr.count == SLOT_COUNT) return wrapped == 0;
    return shm->hdr.count == wrapped;
}

int main(void)
{
    struct Shared shm;
    struct Slot   in, out;
    int i, ok;

    printf("=== 07 环形队列单元测试（单进程，不接信号量）===\n");
    printf("SLOT_COUNT=%d  SLOT_SIZE=%d  SLOT_DATA=%d  sizeof(Shared)=%zu\n\n",
           SLOT_COUNT, SLOT_SIZE, SLOT_DATA, sizeof shm);

    /* ---------------- T1 新环是空的 ---------------- */
    reset(&shm);
    printf("T1 新环应为空\n");
    check(ring_count(&shm) == 0, "count == 0");
    errno = 0;
    check(ring_get(&shm, &out) == -1 && errno == ENODATA,
          "空环 ring_get 返回 -1 且 errno == ENODATA");

    /* ---------------- T2 逐条填满 ---------------- */
    printf("\nT2 连续 put %d 条，应全部成功且 count 逐条 +1\n", SLOT_COUNT);
    ok = 1;
    for (i = 1; i <= SLOT_COUNT; i++) {
        make_slot(&in, i);
        if (ring_put(&shm, &in) != 0) ok = 0;
        if (ring_count(&shm) != i)    ok = 0;
        if (!invariant_ok(&shm))      ok = 0;
    }
    check(ok, "每条都成功，count 逐条递增");
    check(ring_count(&shm) == SLOT_COUNT, "count == SLOT_COUNT（已满）");
    check(shm.hdr.head == shm.hdr.tail, "满的时候 head == tail（所以不能靠它判断空/满）");

    /* ---------------- T3 满时拒写、不覆盖 ---------------- */
    printf("\nT3 环满时再 put，必须拒绝，且不许顶掉一条\n");
    make_slot(&in, 999);
    errno = 0;
    check(ring_put(&shm, &in) == -1 && errno == ENOSPC,
          "满环 ring_put 返回 -1 且 errno == ENOSPC");
    check(ring_count(&shm) == SLOT_COUNT, "count 仍是 SLOT_COUNT，没有多进来");

    /* ---------------- T4 按序取出 ---------------- */
    printf("\nT4 按序取出 %d 条，顺序必须是 1..%d\n", SLOT_COUNT, SLOT_COUNT);
    ok = 1;
    for (i = 1; i <= SLOT_COUNT; i++) {
        if (ring_get(&shm, &out) != 0)          { ok = 0; break; }
        if (out.msg_id != i)                    { ok = 0; break; }
        if (ring_count(&shm) != SLOT_COUNT - i) { ok = 0; break; }
        if (!invariant_ok(&shm))                { ok = 0; break; }
    }
    check(ok, "msg_id 严格 1..N 递增，无重复、无丢失、无 999");
    check(ring_count(&shm) == 0, "取完 count == 0");
    errno = 0;
    check(ring_get(&shm, &out) == -1 && errno == ENODATA,
          "取空后再 get 返回 -1（不会把旧数据再给一遍）");

    /* ---------------- T5 绕圈 ---------------- */
    printf("\nT5 绕圈：put 1,2,3 → get 2 条 → put 4,5,6 → 全取，顺序应为 3,4,5,6\n");
    reset(&shm);
    for (i = 1; i <= 3; i++) { make_slot(&in, i); ring_put(&shm, &in); }
    ring_get(&shm, &out);                       /* 取走 1 */
    ring_get(&shm, &out);                       /* 取走 2 */
    ok = (out.msg_id == 2);
    for (i = 4; i <= 6; i++) { make_slot(&in, i); if (ring_put(&shm, &in) != 0) ok = 0; }
    check(ok, "绕圈写入全部成功（写指针跨过了 0 号槽又回到前面）");
    check(shm.hdr.count == SLOT_COUNT, "count == SLOT_COUNT（正好满）");

    ok = 1;
    for (i = 3; i <= 6; i++) {
        if (ring_get(&shm, &out) != 0) { ok = 0; break; }
        if (out.msg_id != i)           { ok = 0; break; }
    }
    check(ok, "取出顺序严格 3,4,5,6（绕了一圈仍然不乱）");
    check(ring_count(&shm) == 0 && shm.hdr.head == shm.hdr.tail,
          "取干净后 head == tail 且 count == 0");

    /* ---------------- T6 0 字节消息 ---------------- */
    printf("\nT6 0 字节消息：能收发，且与“没有消息”区分开\n");
    reset(&shm);
    make_slot(&in, 42);
    in.len = 0;                                 /* 长度 0，但确实是一条消息 */
    check(ring_put(&shm, &in) == 0, "len=0 的消息能进环");
    check(ring_count(&shm) == 1,    "count 变成 1 —— 说明“有消息”");
    ok = (ring_get(&shm, &out) == 0 && out.len == 0 && out.msg_id == 42);
    check(ok, "取出来 len=0、msg_id=42，内容没变");
    check(ring_count(&shm) == 0 && ring_get(&shm, &out) == -1,
          "取完后 count=0 且 get 返回 -1 —— 说明“没有消息”");

    /* ---------------- T7 不变式压测 ---------------- */
    printf("\nT7 混合 put/get 共 30 次（会在“满”的边界反复摩擦），每步都检查一致性\n");
    reset(&shm);
    ok = 1;
    for (i = 0; i < 30; i++) {
        if (i % 3 != 2) {
            make_slot(&in, i);
            ring_put(&shm, &in);                /* 满了会返回 -1，属正常 */
        } else {
            ring_get(&shm, &out);               /* 空了会返回 -1，属正常 */
        }
        if (!invariant_ok(&shm)) ok = 0;
    }
    check(ok, "30 步之后 count 与 head/tail 始终自洽（满时 wrapped 绕回 0 也算对）");
    check(shm.hdr.count >= 0 && shm.hdr.count <= SLOT_COUNT, "count 始终落在 [0, SLOT_COUNT]");

    /* ---------------- 汇总 ---------------- */
    printf("\n=== 结果：%s（失败 %d 项）===\n",
           g_fail == 0 ? "全部通过" : "存在失败", g_fail);
    return g_fail == 0 ? 0 : 1;
}
