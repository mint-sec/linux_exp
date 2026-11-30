/* 02_read.c —— 附着端：校验 magic / 槽数，把 head→tail 之间未读的槽打印出来
 *
 * 本阶段仍然只读附着（SHM_RDONLY），也仍然不写回 head。
 * 因为“接收端写回 head”是接入信号量时才必须做的事（第 3 步）。
 */
#include <stdio.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include "shmipc.h"

int main(void)
{
    key_t key = ftok(KEY_PATH, KEY_SHM);
    if (key == -1) { perror("ftok"); return 1; }

    /* 不带 IPC_CREAT、size 传 0：只查找不创建，段不存在就老实失败。 */
    int shmid = shmget(key, 0, 0);
    if (shmid < 0) { perror("shmget（请先运行 01_create）"); return 1; }

    /* SHM_RDONLY：只读附着。本阶段不写段，所以够用。 */
    char *p = shmat(shmid, NULL, SHM_RDONLY);
    if (p == (char *)-1) { perror("shmat"); return 1; }

    struct Shared *m = (struct Shared *)p;

    /* 第一件事永远是校验 magic，确认这是自己的段 */
    if (m->hdr.magic != MAGIC) {
        fprintf(stderr, "magic 不对(0x%X)，这不是我的段，退出\n", m->hdr.magic);
        if (shmdt(p) < 0) { perror("shmdt"); }
        return 1;
    }

    /* 第二件事校验槽数：两端 SLOT_COUNT 不一致时，取模会算错格子 */
    if (m->hdr.slot_count != SLOT_COUNT) {
        fprintf(stderr, "槽数不一致：段里 %d，本程序 %d，退出\n",
                m->hdr.slot_count, SLOT_COUNT);
        if (shmdt(p) < 0) { perror("shmdt"); }
        return 1;
    }

    printf("sizeof(struct Shared) = %zu 字节\n", sizeof(struct Shared));
    printf("magic=0x%X  slot_count=%d  head=%d  tail=%d  semid=%d\n",
           m->hdr.magic, m->hdr.slot_count,
           m->hdr.head, m->hdr.tail, m->hdr.semid);

    /* 从 head 走到 tail 读未读的槽。n 只是防止 tail 被写坏时死循环。 */
    int i = m->hdr.head;
    int n = 0;
    while (i != m->hdr.tail && n < SLOT_COUNT) {
        struct Slot *s = &m->slot[i];
        printf("槽 %d: msg_id=%d  frag=%d/%d  len=%d  data=\"%.*s\"\n",
               i, s->msg_id, s->frag_idx, s->frag_cnt, s->len, s->len, s->data);
        i = (i + 1) % SLOT_COUNT;
        n++;
    }
    printf("共读出 %d 条（发了 10 条，4 槽只装得下最后几条）\n", n);

    if (m->hdr.semid < 0)
        printf("提示：段里 semid=-1，说明信号量还没接入（第 3 步才做）\n");

    if (shmdt(p) < 0) { perror("shmdt"); return 1; }
    return 0;
}
