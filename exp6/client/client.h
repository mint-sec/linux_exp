#ifndef EXP6_CLIENT_H
#define EXP6_CLIENT_H

#include <stdint.h>
#include <stddef.h>
#include <pthread.h>

#include "protocol_defs.h"

#define CL_USER_MAX 64
#define CL_HOST_MAX 128
#define CL_BUF      (EXP6_MAX_PAYLOAD + 1)

struct client {
    int            fd;
    char           host[CL_HOST_MAX];
    unsigned short port;
    int            logged_in;
    int            is_admin;
    char           user[CL_USER_MAX + 1];
    int            bridge;      /* 1 = GUI 桥接模式：输出机器可读文本 */
    pthread_t      hb_tid;      /* 心跳线程 */
    int            hb_running;
};

int  cl_connect(struct client *c, const char *host, unsigned short port);
void cl_close(struct client *c);

/* 所有发送的唯一入口：内部加发送锁，保证帧不会交错
 * （心跳线程和主线程会同时写同一个 socket）。 */
int cl_tx_frame(struct client *c, uint16_t type, const void *payload, uint32_t len);

/* 发送一条控制请求 */
int cl_send_ctrl(struct client *c, const char *cmd);

/* 心跳：连接建立后启动，退出前停止 */
int  cl_start_keepalive(struct client *c);
void cl_stop_keepalive(struct client *c);

/* 接收一帧并取出载荷（已补 '\0'） */
int cl_recv_payload(struct client *c, uint16_t *type, char *resp, size_t cap);

/* 发送请求 + 接收应答，一步完成 */
int cl_call(struct client *c, const char *cmd, uint16_t *type, char *resp, size_t cap);

/* 桥接模式直接输出一行；交互模式由各命令自行打印中文提示 */
void cl_out(struct client *c, const char *fmt, ...);

/* 执行一行命令。返回 0 继续，1 表示要求退出 */
int cl_exec_line(struct client *c, char *line);

#endif /* EXP6_CLIENT_H */
