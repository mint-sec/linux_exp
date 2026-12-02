/* 02_read.c —— System V 版：附着到已有段并读出内容 */
#include <stdio.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include "shmipc.h"

#define SHM_PROJ_ID  'A'

int main(void)
{
    key_t key = ftok("/tmp", SHM_PROJ_ID);
    if (key == -1) { perror("ftok"); return 1; }

    /* 不带 IPC_CREAT，size 传 0：只查找，不创建。
       段不存在就失败，不会偷偷建一个空段。 */
    int shmid = shmget(key, 0, 0);
    if (shmid < 0) { perror("shmget（请先运行 01_create）"); return 1; }

    /* SHM_RDONLY：只读附着。要写就传 0 */
    char *p = shmat(shmid, NULL, SHM_RDONLY);
    if (p == (char *)-1) { perror("shmat"); return 1; }
    struct Shared *m = (struct Shared *)p;
    
    if(m->hdr.magic != MAGIC){fprintf(stderr,"magic 不对\n");return 1;}
    printf("head=%d tail=%d\n",m->hdr.head,m->hdr.tail);
    int i;
    i = m->hdr.head;
    
    while(i !=m->hdr.tail){
    	printf("槽 %d: msg_id=%d data=%s\n",i,m->slot[i].msg_id,m->slot[i].data);
	i = (i+1)%SLOT_COUNT;
    }
    printf("key=0x%X  shmid=%d  本进程里 p=%p\n", (unsigned)key, shmid, (void *)p);

    shmdt(p);
    return 0;
}
