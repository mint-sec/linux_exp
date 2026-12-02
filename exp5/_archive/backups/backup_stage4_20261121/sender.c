/* sender.c —— 发送端（长期运行）：从标准输入逐行读，一行发一条
 *
 * 用法：
 *   printf "hello\nworld\n" | ./sender
 *   ./sender < words.txt
 *   （第 7 阶段 GUI 会以子进程方式启动它，往它的 stdin 写文本）
 *
 * 结束条件：标准输入 EOF（终端里按 Ctrl-D）。
 *
 * 注意：本阶段还没有分片。一行超过 SLOT_DATA 字节会被截断并告警，
 *       分片是第 5 阶段的事。
 */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include "shmipc.h"

#define LINE_MAX_LEN 8192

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

    printf("sender 就绪：shmid=%d semid=%d  槽数=%d  单槽数据=%d 字节\n",
           shmid, semid, SLOT_COUNT, SLOT_DATA);
    printf("从标准输入读，一行一条，Ctrl-D 结束\n");
    fflush(stdout);

    /* ---- 逐行发 ---- */
    static char line[LINE_MAX_LEN];
    int n = 0, truncated = 0;

    while (fgets(line, sizeof line, stdin) != NULL) {
        size_t len = strlen(line);

        /* 去掉行尾的 \n，顺带去掉可能的 \r（从 Windows 拷来的文件） */
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = '\0';

        struct Slot s;
        memset(&s, 0, sizeof s);

        n++;
        s.msg_id   = n;
        s.frag_idx = 0;
        s.frag_cnt = 1;

        if (len > (size_t)SLOT_DATA) {
            /* 不静默截断：明确告警，第 5 阶段改用分片 */
            fprintf(stderr, "第 %d 条长度 %zu 超过 SLOT_DATA=%d，"
                            "本阶段截断（第 5 阶段做分片）\n",
                    n, len, SLOT_DATA);
            len = SLOT_DATA;
            truncated++;
        }

        /* 用 memcpy 不用 strcpy：length 可能为 0，也可能正好填满 */
        memcpy(s.data, line, len);
        s.len = (int)len;

        if (ipc_send(m, semid, &s) < 0) {
            fprintf(stderr, "发送第 %d 条失败：%s\n", n, strerror(errno));
            if (shmdt(p) < 0) { perror("shmdt"); }
            return 1;
        }

        if (n % 10 == 0) {
            printf("已发 %d 条（环里 %d 条未读）\n", n, ring_count(m));
            fflush(stdout);
        }
    }

    printf("输入结束：共发 %d 条，其中 %d 条被截断\n", n, truncated);
    printf("当前环里还有 %d 条未读，SEM_FREE=%d  SEM_USED=%d\n",
           ring_count(m),
           semctl(semid, SEM_FREE, GETVAL), semctl(semid, SEM_USED, GETVAL));

    if (shmdt(p) < 0) { perror("shmdt"); return 1; }
    return 0;
}
