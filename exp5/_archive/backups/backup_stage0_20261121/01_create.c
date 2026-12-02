/* 01_create.c —— System V 版：创建共享内存并写入一句话 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ipc.h>
#include <sys/shm.h>

#define SHM_PROJ_ID  'A'        /* 项目号。同一台机器上别人用别的字符，免得撞 key */
#define SHM_SIZE     4096
#include "shmipc.h"
int main(void)
{
    /* ftok：把一个已存在的路径 + 项目号，换算成一个 key。
       两个程序只要传同样的参数，就得到同一个 key。 */
    key_t key = ftok("/tmp", SHM_PROJ_ID);
    if (key == -1) { perror("ftok"); return 1; }

    /* IPC_CREAT：不存在就创建。
       这里故意不加 IPC_EXCL —— 加了的话，上次残留的段还在就会报 "File exists"。 */
    int shmid = shmget(key, SHM_SIZE, IPC_CREAT | 0666);
    if (shmid < 0) { perror("shmget"); return 1; }

    /* shmat：把段接到自己的地址空间，返回指针。
       失败返回 (void *)-1，不是 NULL。 */
    char *p = shmat(shmid, NULL, 0);
    if (p == (char *)-1) { perror("shmat"); return 1; }

    int i;
    struct Shared *m = (struct Shared *)p;
   //p是shmat返回的void*指针ci'chu强制转换成结构体指针
    m->hdr.magic =MAGIC;
    m->hdr.head = 0;
    m->hdr.tail = 0;

    for(i = 0;i<10;i++){
	    sprintf(m->slot[m->hdr.tail].data,"msg %d",i+1);
	    m->slot[m->hdr.tail].msg_id = i+1;
	    m->slot[m->hdr.tail].len = strlen(m->slot[m->hdr.tail].data)+1;
	    m->hdr.tail = (m->hdr.tail + 1) % SLOT_COUNT;
    }
    printf("写了 10 条,tail 现在 = %d\n",m->hdr.tail);

    /* shmdt：拆掉映射（对应 POSIX 的 munmap） */
    shmdt(p);
    return 0;
}
