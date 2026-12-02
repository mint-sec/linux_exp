#define _POSIX_C_SOURCE 200809L     /* getline */

/* sender.c —— 发送端（长期运行）
 *
 * 两种用法：
 *   ./sender                    从标准输入逐行读，一行 = 一条文本消息
 *   ./sender --file <路径>       按块读文件，一块 = 一条消息；
 *                                最后再发一条 0 字节消息当"文件结束"标记
 *
 * 为什么要分块读文件：整份读进内存再当一条消息发，10 MB 就超过单条上限
 * MSG_MAX（1 MiB）了。分块之后，内存占用固定在 64 KiB，文件多大都行。
 *
 * 结束条件：文本模式读到 EOF（Ctrl-D）；文件模式发完即退出。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include "shmipc.h"

#define FILE_CHUNK (64 * 1024)      /* 每次从文件读 64 KiB，作为一条消息 */

/* ---------------- 文本模式：stdin 逐行 ---------------- */
static int send_lines(struct Shared *m, int semid)
{
    char  *line = NULL;             /* 交给 getline 管理内存 */
    size_t cap  = 0;
    ssize_t got;
    int  n = 0;
    long long total_bytes = 0;
    int  max_frags = 0;

    printf("从标准输入读，一行一条，Ctrl-D 结束\n");
    fflush(stdout);

    while ((got = getline(&line, &cap, stdin)) != -1) {
        size_t len = (size_t)got;

        /* 去掉行尾的 \n，顺带去掉可能的 \r（从 Windows 拷来的文件） */
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = '\0';

        n++;

        if (len > MSG_MAX) {
            fprintf(stderr, "第 %d 条长度 %zu 超过单条上限 %u，拒绝发送\n",
                    n, len, (unsigned)MSG_MAX);
            free(line);
            return 1;
        }

        int frags = (len == 0) ? 1 : (int)((len + SLOT_DATA - 1) / SLOT_DATA);
        if (frags > max_frags) max_frags = frags;

        if (ipc_send_msg(m, semid, n, line, len) < 0) {
            fprintf(stderr, "发送第 %d 条失败（%zu 字节，%d 片）：%s\n",
                    n, len, frags, strerror(errno));
            free(line);
            return 1;
        }

        total_bytes += (long long)len;

        if (n % 10 == 0) {
            printf("已发 %d 条（环里 %d 条未读）\n", n, ipc_used(semid));
            fflush(stdout);
        }
    }

    free(line);

    printf("输入结束：共发 %d 条，共 %lld 字节，单条最多分 %d 片\n",
           n, total_bytes, max_frags);
    printf("当前环里还有 %d 条未读，SEM_FREE=%d  SEM_USED=%d\n",
           ipc_used(semid),
           semctl(semid, SEM_FREE, GETVAL), semctl(semid, SEM_USED, GETVAL));
    return 0;
}

/* ---------------- 文件模式：按块读 ---------------- */
static int send_file(const char *path, struct Shared *m, int semid)
{
    FILE *f;
    unsigned char *buf;
    size_t n;
    int msg_id = 0;
    long long total = 0;

    f = fopen(path, "rb");
    if (f == NULL) { perror(path); return 1; }

    buf = malloc(FILE_CHUNK);
    if (buf == NULL) { perror("malloc"); fclose(f); return 1; }

    printf("开始发文件：%s（每块 %d 字节）\n", path, FILE_CHUNK);
    fflush(stdout);

    while ((n = fread(buf, 1, FILE_CHUNK, f)) > 0) {
        msg_id++;
        if (ipc_send_msg(m, semid, msg_id, (const char *)buf, n) < 0) {
            fprintf(stderr, "发送第 %d 块失败：%s\n", msg_id, strerror(errno));
            free(buf);
            fclose(f);
            return 1;
        }
        total += (long long)n;
        if (msg_id % 16 == 0) {
            printf("  已发 %d 块 / %lld 字节\n", msg_id, total);
            fflush(stdout);
        }
    }

    if (ferror(f)) {
        perror("fread");
        free(buf);
        fclose(f);
        return 1;
    }

    free(buf);
    if (fclose(f) != 0) { perror("fclose"); return 1; }

    /* 结束标记：一条 0 字节消息。接收端见到它就知道文件传完了，
       不用人工去 kill 接收端。 */
    msg_id++;
    if (ipc_send_msg(m, semid, msg_id, "", 0) < 0) {
        fprintf(stderr, "发送结束标记失败：%s\n", strerror(errno));
        return 1;
    }

    printf("文件发完：%d 块 + 1 个结束标记，共 %lld 字节\n", msg_id - 1, total);
    return 0;
}

int main(int argc, char **argv)
{
    /* ---- 连上一个已经开始运行的系统：只附着，绝不创建、绝不初始化 ---- */
    key_t key = ftok(KEY_PATH, KEY_SHM);
    if (key == -1) { perror("ftok"); return 1; }

    int shmid = shmget(key, 0, 0);          /* 不创建 */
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
    if (m->hdr.semid != semid)
        fprintf(stderr, "警告：段里记的 semid=%d，本进程查到 %d，以查到的为准\n",
                m->hdr.semid, semid);

    /* 开工前先自检：信号量计数必须自洽（没有上次被 kill 留下的残缺） */
    if (ipc_state_check(m, semid) < 0) {
        fprintf(stderr, "拒绝运行：IPC 状态不一致。请停掉所有 sender/receiver，"
                        "再重新 ./ipc_init\n");
        if (shmdt(p) < 0) { perror("shmdt"); }
        return 1;
    }

    printf("sender 就绪：shmid=%d semid=%d  槽数=%d  单槽数据=%d 字节  单条上限=%u 字节\n",
           shmid, semid, SLOT_COUNT, SLOT_DATA, (unsigned)MSG_MAX);

    int rc;
    if (argc == 1) {
        rc = send_lines(m, semid);
    } else if (argc == 3 && strcmp(argv[1], "--file") == 0) {
        rc = send_file(argv[2], m, semid);
    } else {
        fprintf(stderr, "用法：%s [--file <路径>]\n", argv[0]);
        rc = 1;
    }

    if (shmdt(p) < 0) { perror("shmdt"); return 1; }
    return rc;
}
