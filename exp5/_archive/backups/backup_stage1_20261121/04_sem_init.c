/* 04_sem_init.c —— 初始化工具：建信号量集并设初值
 *
 * “初始化”和“正常收发”必须分离：这个程序只做初始化，
 * 不碰共享内存里的数据，所以可以单独反复跑。
 *
 *   SEM_FREE（下标 0）= SLOT_COUNT   一开始全是空位
 *   SEM_USED（下标 1）= 0            一开始没有待读消息
 */
#include <stdio.h>
#include <sys/ipc.h>
#include <sys/sem.h>
#include "shmipc.h"

int main(void)
{
    key_t key = ftok(KEY_PATH, KEY_SEM);
    if (key == -1) { perror("ftok"); return 1; }

    /* 第二个参数 SEM_NSEMS = 这个集合里有几个计数器 */
    int semid = semget(key, SEM_NSEMS, IPC_CREAT | 0666);
    if (semid < 0) { perror("semget"); return 1; }

    union semun arg;

    arg.val = SLOT_COUNT;
    if (semctl(semid, SEM_FREE, SETVAL, arg) < 0) { perror("SETVAL SEM_FREE"); return 1; }

    arg.val = 0;
    if (semctl(semid, SEM_USED, SETVAL, arg) < 0) { perror("SETVAL SEM_USED"); return 1; }

    printf("semid = %d   key = 0x%X   nsems = %d\n",
           semid, (unsigned)key, SEM_NSEMS);
    printf("SEM_FREE(%d) = %d\n", SEM_FREE, semctl(semid, SEM_FREE, GETVAL));
    printf("SEM_USED(%d) = %d\n", SEM_USED, semctl(semid, SEM_USED, GETVAL));
    return 0;
}
