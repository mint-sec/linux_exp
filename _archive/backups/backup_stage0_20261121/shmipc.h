#ifndef SHMIPC_H
#define SHMIPC_H

#define SLOT_SIZE 64
#define SLOT_COUNT 4
#define MAGIC 0x53484D31
#define SEM_FREE 0
#define SEM_USED 1

struct Slot{
	int msg_id;
	int len;
	char data[56];
};

struct Header{
	int magic; 
	int head;
	int tail; 
};

struct Shared{
	struct Header hdr;
	struct Slot slot[SLOT_COUNT];
};



_Static_assert(sizeof(struct Slot)==SLOT_SIZE,"Slot 必须是 64 字节");

#endif
