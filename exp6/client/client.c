#include <errno.h>
#include <netdb.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <netinet/tcp.h>

#include "common.h"
#include "protocol.h"
#include "client.h"
#include "transfer.h"

/* ---------------- 连接管理 ---------------- */

int cl_connect(struct client *c, const char *host, unsigned short port)
{
    struct addrinfo hints;
    struct addrinfo *res = NULL;
    struct addrinfo *ai;
    struct timeval tv;
    char portstr[8];
    int rc;
    int fd = -1;

    memset(&hints, 0, sizeof hints);
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(portstr, sizeof portstr, "%u", (unsigned)port);

    rc = getaddrinfo(host, portstr, &hints, &res);
    if (rc != 0) {
        fprintf(stderr, "无法解析主机 %s：%s\n", host, gai_strerror(rc));
        return -1;
    }

    for (ai = res; ai != NULL; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            continue;
        }
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) {
            break;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);

    if (fd < 0) {
        exp6_log_errno("connect");
        return -1;
    }

    tv.tv_sec  = EXP6_IO_TIMEOUT_S;
    tv.tv_usec = 0;
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);

    c->fd = fd;
    snprintf(c->host, sizeof c->host, "%s", host);
    c->port = port;
    return 0;
}

void cl_close(struct client *c)
{
    if (c != NULL && c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
}

/* ---------------- 收发 ---------------- */

void cl_out(struct client *c, const char *fmt, ...)
{
    va_list ap;

    (void)c;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    fflush(stdout);
}

/* ------------------------------------------------------------
 * 发送锁
 *
 * 心跳线程和主线程会同时往同一个 socket 写。而一帧是分两次 send
 * 发出去的（10 字节帧头 + 载荷），如果锁只包住单次 send，心跳帧
 * 就可能插在帧头和载荷之间，字节流当场损坏。
 * 所以锁必须包住整个 exp6_send_frame 调用。
 * ------------------------------------------------------------ */
static pthread_mutex_t g_tx_mutex = PTHREAD_MUTEX_INITIALIZER;

int cl_tx_frame(struct client *c, uint16_t type, const void *payload, uint32_t len)
{
    int rc;

    pthread_mutex_lock(&g_tx_mutex);
    rc = exp6_send_frame(c->fd, type, payload, len);
    pthread_mutex_unlock(&g_tx_mutex);
    return rc;
}

int cl_send_ctrl(struct client *c, const char *cmd)
{
    return cl_tx_frame(c, EXP6_PKT_CONTROL_REQ, cmd, (uint32_t)strlen(cmd));
}

/* ------------------------------------------------------------
 * 心跳线程
 *
 * 每 EXP6_KEEPALIVE_S 秒发一个 KEEPALIVE 帧。服务端收到后不回复，
 * 只刷新 recv 计时器。这样连接空闲时不会被 60 秒超时断开，
 * 而真正死掉的连接又能在 60 秒内被服务端回收。
 *
 * 退出用标志位而不是 pthread_cancel：线程可能正持着发送锁，
 * 强行取消会留下死锁。
 * ------------------------------------------------------------ */
static void *keepalive_main(void *arg)
{
    struct client *c = (struct client *)arg;

    while (c->hb_running) {
        int i;
        /* 每 100ms 检查一次退出标志，最多等 EXP6_KEEPALIVE_S 秒 */
        for (i = 0; i < EXP6_KEEPALIVE_S * 10 && c->hb_running; i++) {
            usleep(100000);
        }
        if (!c->hb_running) {
            break;
        }
        if (cl_tx_frame(c, EXP6_PKT_CONTROL_REQ, "KEEPALIVE", 9) != EXP6_OK) {
            break;
        }
    }
    return NULL;
}

int cl_start_keepalive(struct client *c)
{
    c->hb_running = 1;
    if (pthread_create(&c->hb_tid, NULL, keepalive_main, c) != 0) {
        c->hb_running = 0;
        return -1;
    }
    return 0;
}

void cl_stop_keepalive(struct client *c)
{
    if (!c->hb_running) {
        return;
    }
    c->hb_running = 0;
    (void)pthread_join(c->hb_tid, NULL);
}

int cl_recv_payload(struct client *c, uint16_t *type, char *resp, size_t cap)
{
    uint32_t plen = 0;
    int rc;

    if (cap < 2) {
        return EXP6_ERR_PARAM;
    }
    rc = exp6_recv_frame(c->fd, type, resp, (uint32_t)(cap - 1), &plen);
    if (rc != EXP6_OK) {
        return rc;
    }
    resp[plen] = '\0';
    return EXP6_OK;
}

int cl_call(struct client *c, const char *cmd, uint16_t *type, char *resp, size_t cap)
{
    int rc = cl_send_ctrl(c, cmd);

    if (rc != EXP6_OK) {
        return rc;
    }
    return cl_recv_payload(c, type, resp, cap);
}

/* ---------------- 输出辅助 ---------------- */

static void say(struct client *c, const char *fmt, ...)
{
    va_list ap;

    if (c->bridge) {
        return;                     /* 桥接模式不输出人类可读文本 */
    }
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    fflush(stdout);
}

/* 把服务端的 ERR 载荷（"ERR\t<code>\t<msg>"）报给用户 */
static void report_server_err(struct client *c, const char *resp)
{
    char code[32] = "UNKNOWN";
    char msg[256] = "";

    if (strncmp(resp, "ERR\t", 4) == 0) {
        if (sscanf(resp + 4, "%31[^\t]\t%255[^\n]", code, msg) < 1) {
            snprintf(code, sizeof code, "UNKNOWN");
        }
    }
    if (c->bridge) {
        cl_out(c, "ERR\t%s\t%s", code, msg);
    } else {
        printf("失败 [%s] %s\n", code, msg);
        fflush(stdout);
    }
}

static void report_net_err(struct client *c, int rc)
{
    if (c->bridge) {
        cl_out(c, "ERR\tNETWORK\t%s", exp6_strerror(rc));
    } else {
        printf("通信失败：%s\n", exp6_strerror(rc));
        fflush(stdout);
    }
}

/* 成功应答，桥接模式原样输出服务端载荷，交互模式打印中文 */
static void report_ok(struct client *c, const char *resp, const char *cn)
{
    if (c->bridge) {
        cl_out(c, "%s", resp);
    } else {
        say(c, "%s", cn);
    }
}

/* ---------------- 命令实现 ---------------- */

static int do_login(struct client *c, char **tok, int n)
{
    char cmd[256];
    char resp[CL_BUF];
    char u[CL_USER_MAX + 1];
    char role[16];
    uint16_t type;

    if (n != 3) {
        if (c->bridge) {
            cl_out(c, "ERR\tBAD_REQUEST\t用法 login <用户> <密码>");
        } else {
            say(c, "用法：login <用户> <密码>");
        }
        return 0;
    }
    snprintf(cmd, sizeof cmd, "LOGIN\t%s\t%s", tok[1], tok[2]);

    if (cl_call(c, cmd, &type, resp, sizeof resp) != EXP6_OK) {
        report_net_err(c, EXP6_ERR_IO);
        return 0;
    }
    if (type != EXP6_PKT_CONTROL_RESP || strncmp(resp, "OK\t", 3) != 0) {
        report_server_err(c, resp);
        return 0;
    }
    if (sscanf(resp + 3, "WELCOME\t%64[^\t]\t%15s", u, role) == 2) {
        c->logged_in = 1;
        c->is_admin  = (strcmp(role, "admin") == 0);
        snprintf(c->user, sizeof c->user, "%s", u);
    }
    report_ok(c, resp, "登录成功");
    return 0;
}

static int do_logout(struct client *c, char **tok, int n)
{
    char resp[CL_BUF];
    uint16_t type;

    (void)tok;
    (void)n;
    if (cl_call(c, "LOGOUT", &type, resp, sizeof resp) != EXP6_OK) {
        report_net_err(c, EXP6_ERR_IO);
        return 0;
    }
    if (type != EXP6_PKT_CONTROL_RESP || strncmp(resp, "OK", 2) != 0) {
        report_server_err(c, resp);
        return 0;
    }
    c->logged_in = 0;
    c->is_admin  = 0;
    c->user[0]   = '\0';
    report_ok(c, resp, "已登出");
    return 0;
}

static int do_list(struct client *c, char **tok, int n)
{
    char resp[CL_BUF];
    uint16_t type;
    int count = 0;
    int i;

    (void)tok;
    (void)n;

    if (cl_call(c, "LIST", &type, resp, sizeof resp) != EXP6_OK) {
        report_net_err(c, EXP6_ERR_IO);
        return 0;
    }
    if (type != EXP6_PKT_CONTROL_RESP || strncmp(resp, "OK\tCOUNT\t", 9) != 0) {
        report_server_err(c, resp);
        return 0;
    }
    count = atoi(resp + 9);

    if (!c->bridge) {
        printf("%-4s %-24s %10s  %-20s %-9s %-14s %s\n",
               "ID", "名称", "字节数", "类型", "属主", "SHA-256", "修改时间");
        printf("--------------------------------------------------------------------------"
               "------------------\n");
    }

    for (i = 0; i < count; i++) {
        char row[CL_BUF];
        unsigned id = 0;
        char name[EXP6_NAME_MAX + 1] = "";
        unsigned long long size = 0;
        char owner[CL_USER_MAX + 1] = "";
        unsigned long long mtime = 0;
        char sha[65] = "";
        char mime[EXP6_MIME_MAX + 1] = "";

        if (cl_recv_payload(c, &type, row, sizeof row) != EXP6_OK) {
            report_net_err(c, EXP6_ERR_IO);
            return 0;
        }
        if (sscanf(row,
                   "FILE\t%u\t%200[^\t]\t%llu\t%64[^\t]\t%llu\t%64[^\t]\t%63s",
                   &id, name, &size, owner, &mtime, sha, mime) != 7) {
            continue;
        }
        if (c->bridge) {
            cl_out(c, "%s", row);
        } else {
            char ts[32];
            time_t t = (time_t)mtime;
            struct tm tmv;
            localtime_r(&t, &tmv);
            strftime(ts, sizeof ts, "%m-%d %H:%M", &tmv);
            printf("%-4u %-24s %10llu  %-20s %-9s %.12s…  %s\n",
                   id, name, size, mime, owner, sha, ts);
        }
    }

    if (c->bridge) {
        cl_out(c, "OK\tCOUNT\t%d", count);
    } else {
        printf("--------------------------------------------------------------------------"
               "------------------\n");
        printf("共 %d 个文件\n", count);
        fflush(stdout);
    }
    return 0;
}

static int do_query(struct client *c, char **tok, int n)
{
    char cmd[EXP6_NAME_MAX + 32];
    char resp[CL_BUF];
    uint16_t type;

    if (n != 2) {
        if (c->bridge) {
            cl_out(c, "ERR\tBAD_REQUEST\t用法 query <文件名>");
        } else {
            say(c, "用法：query <文件名>");
        }
        return 0;
    }
    snprintf(cmd, sizeof cmd, "QUERY\t%s", tok[1]);
    if (cl_call(c, cmd, &type, resp, sizeof resp) != EXP6_OK) {
        report_net_err(c, EXP6_ERR_IO);
        return 0;
    }
    if (type != EXP6_PKT_CONTROL_RESP || strncmp(resp, "OK\t", 3) != 0) {
        report_server_err(c, resp);
        return 0;
    }
    if (c->bridge) {
        cl_out(c, "%s", resp);
    } else {
        printf("%s\n", resp);
        fflush(stdout);
    }
    return 0;
}

static int do_delete(struct client *c, char **tok, int n)
{
    char cmd[EXP6_NAME_MAX + 32];
    char resp[CL_BUF];
    uint16_t type;

    if (n != 2) {
        if (c->bridge) {
            cl_out(c, "ERR\tBAD_REQUEST\t用法 delete <文件名>");
        } else {
            say(c, "用法：delete <文件名>");
        }
        return 0;
    }
    snprintf(cmd, sizeof cmd, "DELETE\t%s", tok[1]);
    if (cl_call(c, cmd, &type, resp, sizeof resp) != EXP6_OK) {
        report_net_err(c, EXP6_ERR_IO);
        return 0;
    }
    if (type != EXP6_PKT_CONTROL_RESP || strncmp(resp, "OK\t", 3) != 0) {
        report_server_err(c, resp);
        return 0;
    }
    report_ok(c, resp, "删除成功");
    return 0;
}

static int do_verify(struct client *c, char **tok, int n)
{
    char cmd[EXP6_NAME_MAX + 32];
    char resp[CL_BUF];
    uint16_t type;

    if (n != 2) {
        if (c->bridge) {
            cl_out(c, "ERR\tBAD_REQUEST\t用法 verify <文件名>");
        } else {
            say(c, "用法：verify <文件名>");
        }
        return 0;
    }
    snprintf(cmd, sizeof cmd, "VERIFY\t%s", tok[1]);
    if (cl_call(c, cmd, &type, resp, sizeof resp) != EXP6_OK) {
        report_net_err(c, EXP6_ERR_IO);
        return 0;
    }
    if (type != EXP6_PKT_CONTROL_RESP || strncmp(resp, "OK\t", 3) != 0) {
        report_server_err(c, resp);
        return 0;
    }
    if (c->bridge) {
        cl_out(c, "%s", resp);
    } else {
        printf("%s\n", resp);
        fflush(stdout);
    }
    return 0;
}

static int do_upload(struct client *c, char **tok, int n)
{
    const char *remote;

    if (n < 2) {
        if (c->bridge) {
            cl_out(c, "ERR\tBAD_REQUEST\t用法 upload <本地文件> [远端名]");
        } else {
            say(c, "用法：upload <本地文件> [远端名]");
        }
        return 0;
    }
    remote = (n >= 3) ? tok[2] : tok[1];
    (void)cl_upload(c, tok[1], remote);
    return 0;
}

static int do_download(struct client *c, char **tok, int n)
{
    if (n != 3) {
        if (c->bridge) {
            cl_out(c, "ERR\tBAD_REQUEST\t用法 download <远端名> <本地路径>");
        } else {
            say(c, "用法：download <远端名> <本地路径>");
        }
        return 0;
    }
    (void)cl_download(c, tok[1], tok[2]);
    return 0;
}

static int do_ping(struct client *c, char **tok, int n)
{
    char resp[CL_BUF];
    uint16_t type;

    (void)tok;
    (void)n;
    if (cl_call(c, "PING", &type, resp, sizeof resp) != EXP6_OK) {
        report_net_err(c, EXP6_ERR_IO);
        return 0;
    }
    report_ok(c, resp, "服务端在线");
    return 0;
}

static int do_help(struct client *c, char **tok, int n);

static int do_exit(struct client *c, char **tok, int n)
{
    char resp[CL_BUF];
    uint16_t type;

    (void)tok;
    (void)n;
    (void)cl_call(c, "EXIT", &type, resp, sizeof resp);
    return 1;
}

/* ---------------- 分发 ---------------- */

struct cli_cmd {
    const char *name;
    int (*fn)(struct client *, char **, int);
};

static const struct cli_cmd g_cli[] = {
    { "login",    do_login    },
    { "logout",   do_logout   },
    { "list",     do_list     },
    { "query",    do_query    },
    { "delete",   do_delete   },
    { "verify",   do_verify   },
    { "upload",   do_upload   },
    { "download", do_download },
    { "ping",     do_ping     },
    { "help",     do_help     },
    { "exit",     do_exit     },
    { "quit",     do_exit     },
    { NULL,       NULL        }
};

static int do_help(struct client *c, char **tok, int n)
{
    (void)tok;
    (void)n;
    if (c->bridge) {
        cl_out(c, "ERR\tBAD_REQUEST\tcommands: login logout list query delete verify upload download ping exit");
        return 0;
    }
    printf(
        "可用命令：\n"
        "  login <用户> <密码>            登录\n"
        "  logout                         登出\n"
        "  list                           列出服务器文件\n"
        "  query <文件名>                 查看单个文件元信息\n"
        "  delete <文件名>                删除（仅本人或管理员）\n"
        "  verify <文件名>                服务端重算 SHA-256 并比对\n"
        "  upload <本地> [远端名]         上传\n"
        "  download <远端名> <本地路径>   下载并本地复核 SHA-256\n"
        "  ping                           探活\n"
        "  exit                           退出\n");
    fflush(stdout);
    return 0;
}

static int split_ws(char *s, char *tok[], int max)
{
    int n = 0;
    char *p = strtok(s, " \t");

    while (p != NULL && n < max) {
        tok[n++] = p;
        p = strtok(NULL, " \t");
    }
    return n;
}

int cl_exec_line(struct client *c, char *line)
{
    char *tok[8];
    int n;
    int i;

    n = split_ws(line, tok, 8);
    if (n == 0) {
        return 0;
    }
    for (i = 0; g_cli[i].name != NULL; i++) {
        if (strcmp(g_cli[i].name, tok[0]) == 0) {
            return g_cli[i].fn(c, tok, n);
        }
    }

    if (c->bridge) {
        cl_out(c, "ERR\tUNKNOWN_CMD\t%s", tok[0]);
    } else {
        printf("未知命令：%s（输入 help 查看用法）\n", tok[0]);
        fflush(stdout);
    }
    return 0;
}
