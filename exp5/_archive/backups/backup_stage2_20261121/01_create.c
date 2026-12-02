/* 01_create.c —— 创建端：建段 + 初始化环头 + 试着写 10 条
 *
 * 第 2 阶段起，写入统一走 ring_put：
 *   环满时它返回 -1，绝不覆盖还没被读走的数据（要求 3）。
 * 所以 10 条里只有前 SLOT_COUNT 条进得去，其余被"明确拒绝"并打印原因。
 *
 * 第 3 阶段接入信号量后，这里会从"拒绝"变成"阻塞等待空位"，
 * 那时 10 条就能一条不少地全进去。
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include "shmipc.h"

#define TRY_COUNT 10        /* 故意多于槽数，用来观察"满"的行为 */

int main(void)
{
    key_t key = ftok(KEY_PATH, KEY_SHM);
    if (key == -1) { perror("ftok"); return 1; }

    /* 大小用 sizeof(struct Shared)，不写死：改 SLOT_COUNT/SLOT_SIZE 时自动跟着变 */
    size_t size = sizeof(struct Shared);

    int shmid = shmget(key, size, IPC_CREAT | 0666);
    if (shmid < 0) { perror("shmget"); return 1; }

    char *p = shmat(shmid, NULL, 0);
    if (p == (char *)-1) { perror("shmat"); return 1; }

    struct Shared *m = (struct Shared *)p;

    printf("sizeof(struct Shared) = %zu 字节\n", size);
    printf("key = 0x%X   shmid = %d\n", (unsigned)key, shmid);

    /* ---- 初始化环头：只有创建者做这件事 ---- */
    m->hdr.magic      = MAGIC;
    m->hdr.slot_count = SLOT_COUNT;
    m->hdr.count      = 0;
    m->hdr.head       = 0;
    m->hdr.tail       = 0;
    m->hdr.semid      = -1;          /* 信号量还没接入，占位 */

    /* ---- 试着写 10 条，看 ring_put 怎么拦 ---- */
    int i, ok = 0, rejected = 0;
    for (i = 1; i <= TRY_COUNT; i++) {
        struct Slot s;
        memset(&s, 0, sizeof s);
        s.msg_id   = i;
        s.frag_idx = 0;
        s.frag_cnt = 1;
        snprintf(s.data, SLOT_DATA, "msg %d", i);
        s.len = (int)strlen(s.data);

        if (ring_put(m, &s) == 0) {
            ok++;
        } else {
            rejected++;
            printf("第 %2d 条被拒绝：%s（环里已有 %d 条未读）\n",
                   i, strerror(errno), ring_count(m));
        }
    }

    printf("\n尝试 %d 条：成功 %d 条，拒绝 %d 条\n", TRY_COUNT, ok, rejected);
    printf("count=%d  head=%d  tail=%d\n", m->hdr.count, m->hdr.head, m->hdr.tail);
    printf("注意：一条都没被覆盖 —— 这是和第 1 阶段最大的区别\n");

    if (shmdt(p) < 0) { perror("shmdt"); return 1; }
    return 0;
}
