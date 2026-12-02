/* 08_no_sync_demo.c —— 反面教材：不用信号量的环形缓冲区会发生什么
 *
 * 故意跳过 SEM_FREE / SEM_USED，直接调用 ring_put 连写 SLOT_COUNT+6 条，
 * 然后看：有几条被覆盖、用老办法 while (head != tail) 又能读出几条。
 *
 * 写多少条是跟着 SLOT_COUNT 算的（SLOT_COUNT + 6），所以换成 64 槽 × 4096
 * 之后这个演示依然成立，不需要改代码。
 *
 * 它不碰共享内存、不碰信号量 —— 环就放在自己的栈上。
 * 跑一百次也不会污染真正的 IPC 对象，可以当边界测试反复用。
 */
#include <stdio.h>
#include <string.h>
#include "shmipc.h"

#define WRITE_COUNT (SLOT_COUNT + 6)     /* 故意超出槽数，制造覆盖 */

int main(void)
{
    struct Shared shm;
    struct Slot   s;
    int i;

    printf("=== 08 反面教材：跳过信号量直接往环里写 ===\n");
    printf("槽数 SLOT_COUNT=%d   单槽数据 SLOT_DATA=%d 字节   将写 %d 条\n\n",
           SLOT_COUNT, SLOT_DATA, WRITE_COUNT);

    memset(&shm, 0, sizeof shm);
    shm.hdr.magic      = MAGIC;
    shm.hdr.slot_count = SLOT_COUNT;

    /* ---------------- 写入阶段：没有任何人拦着 ---------------- */
    printf("写入阶段（一次都没有领 SEM_FREE，所以谁也没拦住它）\n");
    for (i = 1; i <= WRITE_COUNT; i++) {
        int from = shm.hdr.tail;

        memset(&s, 0, sizeof s);
        s.msg_id   = i;
        s.frag_idx = 0;
        s.frag_cnt = 1;
        snprintf(s.data, SLOT_DATA, "msg %d", i);
        s.len = (int)strlen(s.data);

        ring_put(&shm, &s);          /* 这里没有 P(SEM_FREE) */

        printf("  写 msg %-3d → 占 槽%-2d，tail: %d → %d", i, from, from, shm.hdr.tail);
        if (i > SLOT_COUNT)
            printf("   ← 环早就满了，这一笔顶掉了原来在 槽%d 的那条", from);
        printf("\n");
    }

    /* ---------------- 现在各个槽里到底是什么 ---------------- */
    printf("\n此刻 %d 个槽里的实际内容：\n", SLOT_COUNT);
    for (i = 0; i < SLOT_COUNT; i++) {
        if (shm.slot[i].msg_id == 0)
            printf("  槽%-2d = （空）\n", i);
        else
            printf("  槽%-2d = msg %-3d  \"%s\"\n", i,
                   shm.slot[i].msg_id, shm.slot[i].data);
    }

    /* ---------------- 用老办法读 ---------------- */
    printf("\n用「老办法」读（while head != tail，这是第 1 阶段的写法）：\n");
    printf("  head=%d  tail=%d\n", shm.hdr.head, shm.hdr.tail);

    int n = 0;
    for (i = shm.hdr.head; i != shm.hdr.tail; i = (i + 1) % SLOT_COUNT) {
        printf("    读到 槽%-2d = msg %d\n", i, shm.slot[i].msg_id);
        n++;
    }
    printf("  一共读出 %d 条\n", n);

    /* ---------------- 结论 ---------------- */
    printf("\n=== 结论 ===\n");
    printf("  写了 %d 条，环里只剩最后 %d 条（msg %d~%d），msg 1~%d 被覆盖。\n",
           WRITE_COUNT, SLOT_COUNT, WRITE_COUNT - SLOT_COUNT + 1, WRITE_COUNT,
           WRITE_COUNT - SLOT_COUNT);
    printf("  而「老办法」只读出 %d 条；槽里还剩 %d 条（msg %d、%d）取不到，\n",
           n, SLOT_COUNT - n,
           shm.slot[SLOT_COUNT - 2].msg_id, shm.slot[SLOT_COUNT - 1].msg_id);
    printf("  因为 head=%d 走到 tail=%d 根本不经过它们 —— 读不到，也永远不会再读。\n",
           shm.hdr.head, shm.hdr.tail);
    printf("  所以不仅丢数据（被覆盖），还会漏数据（在环里却取不到），顺序也乱了。\n");
    printf("\n  所以：只靠 head/tail，既挡不住覆盖，也判断不了满。\n");
    printf("  这就是为什么必须让两个信号量来管“有没有空位”。\n");
    printf("  对照：正常收发（ipc_send/ipc_recv）时，写第 %d 条会睡住等空位，\n",
           SLOT_COUNT + 1);
    printf("        一条都不会被覆盖 —— 用 ./sender + ./receiver 可以验证。\n");

    return 0;
}
