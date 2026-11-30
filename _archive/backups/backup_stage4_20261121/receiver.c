/* receiver.c —— 接收端（长期运行）：死循环收，收到就打印
 *
 * 结束条件：Ctrl-C（或外部 kill）。因为它是消费者，阻塞在等消息上时
 *           手里没有令牌，被杀的瞬间不会泄漏计数。
 *
 * 注意：本阶段只打印，不重组。分片重组是第 5 阶段的事。
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include "shmipc.h"

int main(void)
{
    key_t key = ftok(KEY_PATH, KEY_SHM);
    if (key == -1) { perror("ftok"); return 1; }

    int shmid = shmget(key, 0, 0);
    if (shmid < 0) { perror("shmget（请先运行 ./ipc_init）"); return 1; }

    char *p = shmat(shmid, NULL, 0);
    if (p == (char *)-1) { perror("shmat"); return 1; }

    struct Shared *m = (struct Shared *)p;

    if (m->hdr.magic != MAGIC) {
        fprintf(stderr, "magic 不对(0x%X)，这不是我的段，退出\n", m->hdr.magic);
        if (shmdt(p) < 0) { perror("shmdt"); }
        return 1;
    }
    if (m->hdr.slot_count != SLOT_COUNT) {
        fprintf(stderr, "槽数不一致：段里 %d，本程序 %d，退出\n",
                m->hdr.slot_count, SLOT_COUNT);
        if (shmdt(p) < 0) { perror("shmdt"); }
        return 1;
    }

    int semid = ipc_sem_lookup();
    if (semid < 0) {
        fprintf(stderr, "找不到信号量集：%s（请先运行 ./ipc_init）\n", strerror(errno));
        if (shmdt(p) < 0) { perror("shmdt"); }
        return 1;
    }

    printf("receiver 就绪：shmid=%d semid=%d  Ctrl-C 结束\n", shmid, semid);
    fflush(stdout);

    int n = 0;
    for (;;) {
        struct Slot s;

        if (ipc_recv(m, semid, &s) < 0) {
            fprintf(stderr, "接收失败：%s\n", strerror(errno));
            break;
        }

        n++;
        printf("收到 msg_id=%d len=%d data=\"%.*s\"\n", s.msg_id, s.len, s.len, s.data);
        fflush(stdout);                 /* 输出到管道时默认是块缓冲，必须手动冲 */
    }

    printf("共收到 %d 条\n", n);
    if (shmdt(p) < 0) { perror("shmdt"); return 1; }
    return 0;
}
