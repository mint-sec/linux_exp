/* 03_del.c —— 删除共享内存（开发期工具）
 *
 * 注意：只删共享内存，不动信号量集。信号量要另外
 *       ipcrm -s <semid>
 * 完整的清理流程留到“生命周期”阶段统一做。
 */
#include <stdio.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include "shmipc.h"

int main(void)
{
    key_t key = ftok(KEY_PATH, KEY_SHM);
    if (key == -1) { perror("ftok"); return 1; }

    int shmid = shmget(key, 0, 0);
    if (shmid < 0) { perror("shmget（段本来就不存在）"); return 1; }

    /* IPC_RMID：标记删除。真正释放要等所有 shmat 过的进程都 shmdt */
    if (shmctl(shmid, IPC_RMID, NULL) < 0) { perror("shmctl"); return 1; }

    printf("已删除 shmid=%d（信号量集需另外 ipcrm -s）\n", shmid);
    return 0;
}
