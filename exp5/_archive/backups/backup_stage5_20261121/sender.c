#define _POSIX_C_SOURCE 200809L     /* getline */

/* sender.c —— 发送端（长期运行）：从标准输入逐行读，一行发一条
 *
 * 用法：
 *   printf "hello\nworld\n" | ./sender
 *   ./sender < words.txt
 *   （第 7 阶段 GUI 会以子进程方式启动它，往它的 stdin 写文本）
 *
 * 第 5 阶段起：一行可以任意长（上限 MSG_MAX），由 ipc_send_msg 负责分片。
 *              不再是“超过 48 字节就截断”。
 *
 * 结束条件：标准输入 EOF（终端里按 Ctrl-D）。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include "shmipc.h"

int main(void)
{
    /* ---- 连上一个已经开始运行的系统：只附着，绝不创建、绝不初始化 ---- */
    key_t key = ftok(KEY_PATH, KEY_SHM);
    if (key == -1) { perror("ftok"); return 1; }

    int shmid = shmget(key, 0, 0);          /* 不创建 */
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
    printf("从标准输入读，一行一条，Ctrl-D 结束\n");
    fflush(stdout);

    /* ---- 逐行发：getline 自己会扩容，多长都装得下 ---- */
    char  *line = NULL;             /* 交给 getline 管理内存 */
    size_t cap  = 0;                /* 当前缓冲区容量 */
    ssize_t got;
    int  n = 0;
    long long total_bytes = 0;
    int  max_frags = 0;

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
            if (shmdt(p) < 0) { perror("shmdt"); }
            return 1;
        }

        int frags = (len == 0) ? 1 : (int)((len + SLOT_DATA - 1) / SLOT_DATA);
        if (frags > max_frags) max_frags = frags;

        if (ipc_send_msg(m, semid, n, line, len) < 0) {
            fprintf(stderr, "发送第 %d 条失败（%zu 字节，%d 片）：%s\n",
                    n, len, frags, strerror(errno));
            free(line);
            if (shmdt(p) < 0) { perror("shmdt"); }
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

    if (shmdt(p) < 0) { perror("shmdt"); return 1; }
    return 0;
}
