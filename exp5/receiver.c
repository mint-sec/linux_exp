/* receiver.c —— 接收端
 *
 * 三种用法：
 *   ./receiver              带装饰地打印（msg_id / len / 正文）
 *   ./receiver --raw        只输出正文本身，每条后面跟一个换行
 *                           （便于和发送前的文件做 cmp，逐字节校验）
 *   ./receiver --out <路径>  把正文按顺序写进文件，收到 0 字节消息
 *                           （文件结束标记）就关闭文件并退出
 *
 * 第 6 阶段新增 --out：接收端不再需要人工 kill，
 * 发送端发完会补一条结束标记，接收端见到它就收工。
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include "shmipc.h"

static char g_buf[MSG_MAX];         /* 重组缓冲区，1 MiB，放在 bss 里 */

/* 输出模式 */
#define MODE_PRETTY 0               /* 人看的：收到 msg_id=.. len=.. data=".." */
#define MODE_RAW    1               /* 只要正文，每条后面跟一个换行 */
#define MODE_UI     2               /* 给图形界面解析：MSG<TAB>id<TAB>len<TAB>正文 */

/* ---- 打印模式：--raw 或带装饰 ---- */
static int recv_print(struct Shared *m, int semid, int mode)
{
    int n = 0;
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

        if (mode == MODE_RAW) {
            /* fwrite 而不是 printf("%s")：正文里可能有 \0，必须按长度写 */
            if (len > 0) fwrite(g_buf, 1, len, stdout);
            fputc('\n', stdout);
        } else if (mode == MODE_UI) {
            /* 用制表符分隔，界面那边 split("\t", 3) 就能拆开；
               正文放在最后一段，里面就算有制表符也不会被拆错。 */
            printf("MSG\t%d\t%zu\t%.*s\n", msg_id, len, (int)len, g_buf);
        } else {
            printf("收到 msg_id=%d len=%zu data=\"%.*s\"\n",
                   msg_id, len, (int)len, g_buf);
        }
        fflush(stdout);                 /* 输出到管道时默认块缓冲，必须手动冲 */
    }

    fprintf(stderr, "共收到 %d 条，共 %lld 字节\n", n, total_bytes);
    return 0;
}

/* ---- 落盘模式：--out ---- */
static int recv_to_file(struct Shared *m, int semid, const char *path)
{
    FILE *f;
    int nblk = 0;
    long long total = 0;

    f = fopen(path, "wb");
    if (f == NULL) { perror(path); return 1; }

    printf("接收端就绪，写入 %s，等结束标记\n", path);
    fflush(stdout);

    for (;;) {
        int    msg_id;
        size_t len;

        if (ipc_recv_msg(m, semid, g_buf, sizeof g_buf, &msg_id, &len) < 0) {
            fprintf(stderr, "接收失败：%s\n", strerror(errno));
            fclose(f);
            return 1;
        }

        if (len == 0) break;            /* 0 字节消息 = 文件结束标记 */

        if (fwrite(g_buf, 1, len, f) != len) {
            perror("fwrite");
            fclose(f);
            return 1;
        }

        nblk++;
        total += (long long)len;

        if (nblk % 16 == 0) {
            printf("  已写 %d 块 / %lld 字节\n", nblk, total);
            fflush(stdout);
        }
    }

    if (fclose(f) != 0) { perror("fclose"); return 1; }

    printf("文件接收完成：%s，%d 块，共 %lld 字节（收到结束标记）\n",
           path, nblk, total);
    return 0;
}

int main(int argc, char **argv)
{
    int         mode     = MODE_PRETTY;
    const char *out_path = NULL;

    if (argc == 2 && strcmp(argv[1], "--raw") == 0) {
        mode = MODE_RAW;
    } else if (argc == 2 && strcmp(argv[1], "--ui") == 0) {
        mode = MODE_UI;
    } else if (argc == 3 && strcmp(argv[1], "--out") == 0) {
        out_path = argv[2];
    } else if (argc != 1) {
        fprintf(stderr, "用法：%s [--raw | --ui | --out <路径>]\n", argv[0]);
        return 1;
    }

    key_t key = ftok(KEY_PATH, KEY_SHM);
    if (key == -1) { perror("ftok"); return 1; }

    int shmid = shmget(key, 0, 0);
    if (shmid < 0) { perror("shmget（请先运行 ./ipc_init）"); return 1; }
    if (ipc_shm_size_ok(shmid) < 0) return 1;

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

    if (mode == MODE_PRETTY && out_path == NULL) {
        printf("receiver 就绪：shmid=%d semid=%d  Ctrl-C 结束\n", shmid, semid);
        fflush(stdout);
    }

    int rc = (out_path != NULL) ? recv_to_file(m, semid, out_path)
                                : recv_print(m, semid, mode);

    if (shmdt(p) < 0) { perror("shmdt"); return 1; }
    return rc;
}
