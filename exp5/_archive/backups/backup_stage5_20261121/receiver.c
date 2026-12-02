/* receiver.c —— 接收端（长期运行）：死循环收，拼好一条就输出
 *
 * 用法：
 *   ./receiver            带装饰地打印（看到 msg_id / len / 正文）
 *   ./receiver --raw      只输出正文本身，每条后面跟一个换行
 *                         （便于和发送前的文件做 cmp，逐字节校验）
 *
 * 第 5 阶段起：用 ipc_recv_msg 收完整一条（自动把分片拼回去），
 *              不再是“一片就当一条打印”。
 *
 * 结束条件：Ctrl-C（或外部 kill）。阻塞在等消息上时手里没有令牌，
 *           被杀的瞬间不会泄漏计数。
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include "shmipc.h"

static char g_buf[MSG_MAX];         /* 重组缓冲区，1 MiB，放在 bss 里 */

int main(int argc, char **argv)
{
    int raw = 0;
    if (argc > 1) {
        if (strcmp(argv[1], "--raw") == 0) {
            raw = 1;
        } else {
            fprintf(stderr, "用法：%s [--raw]\n", argv[0]);
            return 1;
        }
    }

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

    /* 开工前先自检：信号量计数必须自洽（没有上次被 kill 留下的残缺） */
    if (ipc_state_check(m, semid) < 0) {
        fprintf(stderr, "拒绝运行：IPC 状态不一致。请停掉所有 sender/receiver，"
                        "再重新 ./ipc_init\n");
        if (shmdt(p) < 0) { perror("shmdt"); }
        return 1;
    }

    if (!raw) {
        printf("receiver 就绪：shmid=%d semid=%d  Ctrl-C 结束\n", shmid, semid);
        fflush(stdout);
    }

    int    n = 0;
    long long total_bytes = 0;

    for (;;) {
        int    msg_id;
        size_t len;

        if (ipc_recv_msg(m, semid, g_buf, sizeof g_buf, &msg_id, &len) < 0) {
            fprintf(stderr, "接收失败：%s\n", strerror(errno));
            break;
        }

        n++;
        total_bytes += (long long)len;

        if (raw) {
            /* fwrite 而不是 printf("%s")：正文里可能有 \0，必须按长度写 */
            if (len > 0) fwrite(g_buf, 1, len, stdout);
            fputc('\n', stdout);
        } else {
            printf("收到 msg_id=%d len=%zu data=\"%.*s\"\n",
                   msg_id, len, (int)len, g_buf);
        }
        fflush(stdout);                 /* 输出到管道时默认块缓冲，必须手动冲 */
    }

    fprintf(stderr, "共收到 %d 条，共 %lld 字节\n", n, total_bytes);
    if (shmdt(p) < 0) { perror("shmdt"); return 1; }
    return 0;
}
