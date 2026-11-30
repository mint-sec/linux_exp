/* 04_sem_init.c —— 创建信号量集，设两个初值
   0 号 = 空位牌 = SLOT_COUNT
   1 号 = 待取牌 = 0
*/
#include <stdio.h>
#include <sys/ipc.h>
#include <sys/sem.h>
#include "shmipc.h"

#define SEM_PROJ_ID 'B'      /* 和共享内存的 'A' 区分开，两套对象各自有 key */
#define SEM_FREE    0        /* 信号量集里的下标 0 */
#define SEM_USED    1        /* 下标 1 */

union semun {                /* System V 要求自己定义，头文件里故意不提供 */
    int              val;
    struct semid_ds *buf;
    unsigned short  *array;
};

int main(void)
{
    key_t key = ftok("/tmp", SEM_PROJ_ID);
    if (key == -1) { perror("ftok"); return 1; }

    /* 第二个参数 2 = 这个集合里有 2 个信号量 */
    int semid = semget(key, 2, IPC_CREAT | 0666);
    if (semid < 0) { perror("semget"); return 1; }

    union semun arg;

    arg.val = SLOT_COUNT;                        /* 一开始 4 个槽全空 */
    if (semctl(semid, SEM_FREE, SETVAL, arg) < 0) { perror("SETVAL free"); return 1; }

    arg.val = 0;                                 /* 一开始没有任何待取消息 */
    if (semctl(semid, SEM_USED, SETVAL, arg) < 0) { perror("SETVAL used"); return 1; }

    printf("semid = %d\n", semid);
    printf("空位牌 SEM_FREE = %d\n", semctl(semid, SEM_FREE, GETVAL));
    printf("待取牌 SEM_USED = %d\n", semctl(semid, SEM_USED, GETVAL));
    return 0;
}
