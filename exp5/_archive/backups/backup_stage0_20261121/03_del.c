/* 03_del.c —— 删除共享内存（对应老师示例的 shmdel.c）
   正式程序里这步会写在退出流程里，开发阶段单独一个工具更方便。 */
#include <stdio.h>
#include <sys/ipc.h>
#include <sys/shm.h>

#define SHM_PROJ_ID  'A'

int main(void)
{
    key_t key = ftok("/tmp", SHM_PROJ_ID);
    if (key == -1) { perror("ftok"); return 1; }

    int shmid = shmget(key, 0, 0);
    if (shmid < 0) { perror("shmget（段本来就不存在）"); return 1; }

    /* IPC_RMID：标记删除。真正释放要等所有 shmat 过的进程都 shmdt */
    if (shmctl(shmid, IPC_RMID, NULL) < 0) { perror("shmctl"); return 1; }

    printf("已删除 shmid=%d\n", shmid);
    return 0;
}
