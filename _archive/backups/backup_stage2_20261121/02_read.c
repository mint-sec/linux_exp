/* 02_read.c —— 附着端：校验 magic / 槽数，用 ring_get 把未读消息取走
 *
 * 第 2 阶段两处关键改动：
 *
 * 1) 附着方式从 SHM_RDONLY 改成可写。
 *    ring_get 要写回 head 和 count，只读映射下写会直接 SIGSEGV。
 *
 * 2) 循环不再用 while (head != tail)。
 *    环满时 head 和 tail 相等，那个循环一条都读不出来 —— 第 1 阶段
 *    实测"发 10 条只读到 2 条"就是这个问题。现在用 count 判断空。
 */
#include <stdio.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include "shmipc.h"

int main(void)
{
    key_t key = ftok(KEY_PATH, KEY_SHM);
    if (key == -1) { perror("ftok"); return 1; }

    int shmid = shmget(key, 0, 0);          /* 只查找，不创建 */
    if (shmid < 0) { perror("shmget（请先运行 01_create）"); return 1; }

    char *p = shmat(shmid, NULL, 0);        /* 可写附着：要推进 head */
    if (p == (char *)-1) { perror("shmat"); return 1; }

    struct Shared *m = (struct Shared *)p;

    /* 第一件事永远是校验 magic，确认这是自己的段 */
    if (m->hdr.magic != MAGIC) {
        fprintf(stderr, "magic 不对(0x%X)，这不是我的段，退出\n", m->hdr.magic);
        if (shmdt(p) < 0) { perror("shmdt"); }
        return 1;
    }

    /* 第二件事校验槽数：两端 SLOT_COUNT 不一致时取模会算错格子 */
    if (m->hdr.slot_count != SLOT_COUNT) {
        fprintf(stderr, "槽数不一致：段里 %d，本程序 %d，退出\n",
                m->hdr.slot_count, SLOT_COUNT);
        if (shmdt(p) < 0) { perror("shmdt"); }
        return 1;
    }

    printf("sizeof(struct Shared) = %zu 字节\n", sizeof(struct Shared));
    printf("magic=0x%X  slot_count=%d  count=%d  head=%d  tail=%d  semid=%d\n",
           m->hdr.magic, m->hdr.slot_count, m->hdr.count,
           m->hdr.head, m->hdr.tail, m->hdr.semid);

    struct Slot s;
    int n = 0;
    while (ring_get(m, &s) == 0) {
        n++;
        printf("第 %2d 条: msg_id=%d  frag=%d/%d  len=%d  data=\"%.*s\"\n",
               n, s.msg_id, s.frag_idx, s.frag_cnt, s.len, s.len, s.data);
    }
    printf("共读出 %d 条，取完后 count=%d  head=%d  tail=%d\n",
           n, m->hdr.count, m->hdr.head, m->hdr.tail);

    if (m->hdr.semid < 0)
        printf("提示：段里 semid=-1，信号量尚未接入（第 3 阶段才做）\n");

    if (shmdt(p) < 0) { perror("shmdt"); return 1; }
    return 0;
}
