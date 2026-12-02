/* 05_block_test.c —— 验证 semop(-1) 在计数为 0 时是"睡住"，不是"返回错误" */
#include <stdio.h>
#include <sys/ipc.h>
#include <sys/sem.h>

#define SEM_PROJ_ID 'B'
#define SEM_USED    1

int main(void)
{
    key_t key = ftok("/tmp", SEM_PROJ_ID);
    int semid = semget(key, 0, 0);          /* 只查找，不创建 */
    if (semid < 0) { perror("semget（先跑 04_sem_init）"); return 1; }

    printf("当前 SEM_USED = %d\n", semctl(semid, SEM_USED, GETVAL));
    printf("准备执行 semop(SEM_USED, -1)，如果计数是 0 就会睡在这里...\n");
    fflush(stdout);                          /* 保证这行先打出来 */

    struct sembuf op = { SEM_USED, -1, 0 };
    semop(semid, &op, 1);

    printf("醒了！semop 返回了\n");
    return 0;
}
