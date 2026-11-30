/* 06_sem_demo.c —— 最小可看懂的信号量演示
 *
 * 目标：让你亲眼看到两个动作
 *   1) 计数为 0 时执行"领牌"，进程会睡住（不是报错、不是返回）
 *   2) 另一个进程"还牌"时，睡住的进程被叫醒
 *
 * 用 fork 造出两个进程，一个命令就能看完，不需要开两个终端。
 */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>          /* fork, sleep */
#include <sys/ipc.h>
#include <sys/sem.h>
#include <sys/wait.h>        /* wait */

#define KEY_PROJ 'C'         /* 独立的 key，不干扰项目里用的 'A' / 'B' */

/* System V 的 semctl 要求自己定义这个联合体，照抄即可 */
union semun {
    int              val;
    struct semid_ds *buf;
    unsigned short  *array;
};

/* ---- 动作 1：建一个"只有 1 个计数器"的信号量，并设初值 ---- */
static int sem_create(int init_value)
{
    key_t key = ftok("/tmp", KEY_PROJ);
    int semid = semget(key, 1, IPC_CREAT | 0666);   /* 1 = 只有 1 个计数器 */
    if (semid < 0) { perror("semget"); exit(1); }

    union semun arg;
    arg.val = init_value;
    if (semctl(semid, 0, SETVAL, arg) < 0) { perror("semctl"); exit(1); }
    return semid;
}

/* ---- 动作 2：领牌 或 还牌 ---- */
static void sem_change(int semid, int delta)
{
    struct sembuf op;        /* 一次操作 = 一个结构体 */
    op.sem_num = 0;          /* 对第 0 个计数器 */
    op.sem_op  = delta;      /* -1 = 领一张（没有就睡）；+1 = 还一张（并叫醒一个人） */
    op.sem_flg = 0;          /* 标志位，暂时不用管 */
    semop(semid, &op, 1);    /* 1 = 一次处理 1 个操作 */
}

int main(void)
{
    int semid = sem_create(0);      /* 初始计数 = 0：一张牌都没有 */
    printf("初始计数 = %d\n", semctl(semid, 0, GETVAL));

    /* fork 会连"还没打出去的输出缓冲区"一起复制，
       不冲洗的话子进程退出时会把上面那行再打一遍 */
    fflush(stdout);

    pid_t pid = fork();             /* 复制出一个子进程 */
    if (pid == 0) {
        /* ---------- 子进程：2 秒后还一张牌 ---------- */
        sleep(2);
        printf("[子] 2 秒到了，执行 semop(+1) 还牌\n");
        fflush(stdout);
        sem_change(semid, +1);
        exit(0);
    }

    /* ---------- 父进程：立刻领牌，但计数是 0，应该睡住 ---------- */
    printf("[父] 计数是 0，准备执行 semop(-1) 领牌\n");
    printf("[父] 下面这行如果卡住，说明它睡了 —— 这正是我们要看的\n");
    fflush(stdout);

    sem_change(semid, -1);          /* 若计数为 0，卡在这里 2 秒 */

    printf("[父] 被叫醒了！当前计数 = %d\n", semctl(semid, 0, GETVAL));

    wait(NULL);
    semctl(semid, 0, IPC_RMID);     /* 删除信号量集 */
    printf("已清理信号量\n");
    return 0;
}
