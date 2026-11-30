/* 05_block_test.c —— 验证 semop(-1) 在计数为 0 时是“睡住”，不是“返回错误”
 *
 * 用法：先 ./04_sem_init，再 timeout 2 ./05_block_test
 *       退出码 124 就是从 timeout 被掐断，说明它一直睡着。
 */
#include <stdio.h>
#include <sys/ipc.h>
#include <sys/sem.h>
#include "shmipc.h"

int main(void)
{
    key_t key = ftok(KEY_PATH, KEY_SEM);
    if (key == -1) { perror("ftok"); return 1; }

    int semid = semget(key, 0, 0);          /* 只查找，不创建 */
    if (semid < 0) { perror("semget（先跑 04_sem_init）"); return 1; }

    printf("当前 SEM_USED = %d\n", semctl(semid, SEM_USED, GETVAL));
    printf("准备执行 semop(SEM_USED, -1)，如果计数是 0 就会睡在这里...\n");
    fflush(stdout);                          /* 保证这行先打出来 */

    struct sembuf op = { SEM_USED, -1, 0 };
    if (semop(semid, &op, 1) < 0) { perror("semop"); return 1; }

    printf("醒了！semop 返回了\n");
    return 0;
}
