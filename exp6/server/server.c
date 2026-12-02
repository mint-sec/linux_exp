#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>

#include "common.h"
#include "protocol.h"
#include "server.h"
#include "logger.h"
#include "auth.h"
#include "file_manager.h"
#include "transfer.h"

/* ---------------- 全局状态 ---------------- */
static char           g_files_dir[PATH_MAX];
static char           g_data_dir[PATH_MAX];
static unsigned short g_port;

/* online_mutex：保护在线连接计数与连接序号 */
static pthread_mutex_t g_online_mutex = PTHREAD_MUTEX_INITIALIZER;
static int             g_online = 0;
static int             g_cid_seq = 0;

const char *server_files_dir(void) { return g_files_dir; }
const char *server_data_dir(void)  { return g_data_dir; }
unsigned short server_listen_port(void) { return g_port; }

/* ============================================================
 * 在线会话表
 *
 * 原来的实现只有一个 g_online 计数，谁登录过完全没记录，
 * 所以同一账号可以从任意多个终端同时登录。
 * 这里补一张真正的表：检查“该账号是否已有会话”与“登记新会话”
 * 必须在同一次加锁内完成，否则两个并发登录会同时通过检查。
 * ============================================================ */

struct online_slot {
    int    used;
    int    cid;
    char   user[EXP6_USER_MAX + 1];
    char   peer[64];
    time_t since;
};

static struct online_slot g_sessions[EXP6_MAX_CONN];

int online_register(const char *user, int cid, const char *peer)
{
    int i;
    int slot = -1;
    int rc = 0;

    if (user == NULL || user[0] == '\0') {
        return -1;
    }

    pthread_mutex_lock(&g_online_mutex);

    for (i = 0; i < EXP6_MAX_CONN; i++) {
        if (g_sessions[i].used && strcmp(g_sessions[i].user, user) == 0) {
            rc = -1;                    /* 该账号已有有效会话 */
            break;
        }
        if (!g_sessions[i].used && slot < 0) {
            slot = i;
        }
    }

    if (rc == 0) {
        if (slot < 0) {
            rc = -2;                    /* 会话表已满 */
        } else {
            g_sessions[slot].used = 1;
            g_sessions[slot].cid  = cid;
            g_sessions[slot].since = time(NULL);
            snprintf(g_sessions[slot].user, sizeof g_sessions[slot].user,
                     "%s", user);
            snprintf(g_sessions[slot].peer, sizeof g_sessions[slot].peer,
                     "%s", (peer == NULL) ? "-" : peer);
        }
    }

    pthread_mutex_unlock(&g_online_mutex);
    return rc;
}

void online_release(const char *user)
{
    int i;

    if (user == NULL) {
        return;
    }
    pthread_mutex_lock(&g_online_mutex);
    for (i = 0; i < EXP6_MAX_CONN; i++) {
        if (g_sessions[i].used && strcmp(g_sessions[i].user, user) == 0) {
            g_sessions[i].used = 0;
            g_sessions[i].user[0] = '\0';
            break;
        }
    }
    pthread_mutex_unlock(&g_online_mutex);
}

int online_count(void)
{
    int i;
    int n = 0;

    pthread_mutex_lock(&g_online_mutex);
    for (i = 0; i < EXP6_MAX_CONN; i++) {
        if (g_sessions[i].used) {
            n++;
        }
    }
    pthread_mutex_unlock(&g_online_mutex);
    return n;
}

/* ---------------- 发送辅助 ---------------- */

int exp6_send_ctrl(struct conn_ctx *c, uint16_t type, const char *s)
{
    size_t n = (s == NULL) ? 0u : strlen(s);
    if (n > EXP6_MAX_PAYLOAD) {
        n = EXP6_MAX_PAYLOAD;
    }
    return exp6_send_frame(c->fd, type, s, (uint32_t)n);
}

/* 成功应答：载荷为 "OK" 或 "OK\t<tail>" */
int exp6_reply_ok(struct conn_ctx *c, const char *tail)
{
    char buf[EXP6_MAX_PAYLOAD];
    int n;

    if (tail == NULL) {
        return exp6_send_ctrl(c, EXP6_PKT_CONTROL_RESP, "OK");
    }
    n = snprintf(buf, sizeof buf, "OK\t%s", tail);
    if (n < 0) {
        return EXP6_ERR_IO;
    }
    if ((size_t)n >= sizeof buf) {
        n = (int)sizeof buf - 1;
    }
    return exp6_send_ctrl(c, EXP6_PKT_CONTROL_RESP, buf);
}

/* 失败应答：使用独立的 ERROR 帧类型，载荷 "ERR\t<code>\t<detail>" */
int exp6_reply_err(struct conn_ctx *c, const char *code, const char *detail)
{
    char buf[256];

    if (detail == NULL) {
        snprintf(buf, sizeof buf, "ERR\t%s", code);
    } else {
        snprintf(buf, sizeof buf, "ERR\t%s\t%s", code, detail);
    }
    return exp6_send_ctrl(c, EXP6_PKT_ERROR, buf);
}

int exp6_require_login(struct conn_ctx *c)
{
    if (c->logged_in) {
        return 0;
    }
    (void)exp6_reply_err(c, "NOT_LOGGED_IN", "请先登录");
    return -1;
}

/* 把 "CMD\ta\tb" 原地切成 token；返回 token 个数 */
static int split_tokens(char *s, char *tok[], int max)
{
    int n = 0;
    char *p = s;

    while (n < max && p != NULL && *p != '\0') {
        char *t;
        tok[n++] = p;
        t = strchr(p, EXP6_FIELD_SEP);
        if (t == NULL) {
            break;
        }
        *t = '\0';
        p = t + 1;
    }
    return n;
}

/* ---------------- 核心命令 ---------------- */

static int cmd_ping(struct conn_ctx *c, char **tok, int ntok)
{
    (void)tok;
    (void)ntok;
    return exp6_reply_ok(c, "PONG");
}

static int cmd_exit(struct conn_ctx *c, char **tok, int ntok)
{
    (void)tok;
    (void)ntok;
    (void)exp6_reply_ok(c, "BYE");
    return EXP6_CMD_CLOSE;
}

/* 心跳：客户端定期发来，服务端只刷新 recv 计时器，不回任何帧。
 *
 * 为什么不能复用 PING：PING 必回 PONG，而客户端在上传期间根本不读
 * socket，PONG 会堆在接收缓冲区，上传结束时被当成 UPLOAD_FINISH 的
 * 应答读走，整个会话随即错位。所以心跳必须是单向无应答的。 */
static int cmd_keepalive(struct conn_ctx *c, char **tok, int ntok)
{
    (void)c;
    (void)tok;
    (void)ntok;
    return 0;
}

const struct cmd_entry exp6_core_cmds[] = {
    { "KEEPALIVE", cmd_keepalive },
    { "PING", cmd_ping },
    { "EXIT", cmd_exit },
    { NULL,   NULL     }
};

/* 所有模块的命令表在此汇总 */
static const struct cmd_entry *const g_tables[] = {
    exp6_core_cmds,
    exp6_auth_cmds,
    exp6_fm_cmds,
    exp6_transfer_cmds,
    NULL
};

static int handle_control(struct conn_ctx *c, char *payload, uint32_t plen)
{
    char *tok[8];
    int ntok;
    int t;
    int i;

    payload[plen] = '\0';
    ntok = split_tokens(payload, tok, 8);
    if (ntok < 1) {
        (void)exp6_reply_err(c, "BAD_REQUEST", "空命令");
        return 0;
    }

    for (t = 0; g_tables[t] != NULL; t++) {
        for (i = 0; g_tables[t][i].name != NULL; i++) {
            if (strcmp(g_tables[t][i].name, tok[0]) == 0) {
                return g_tables[t][i].fn(c, tok, ntok);
            }
        }
    }
    (void)exp6_reply_err(c, "UNKNOWN_CMD", tok[0]);
    return 0;
}

/* ---------------- Worker ---------------- */

static void ctx_release(struct conn_ctx *c)
{
    if (c->up_active) {
        if (c->up_fd >= 0) {
            close(c->up_fd);        /* 未完成的上传：清掉临时文件 */
        }
        if (c->up_tmp[0] != '\0') {
            (void)unlink(c->up_tmp);
        }
        c->up_active = 0;
    }
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
}

static void *worker_main(void *arg)
{
    struct conn_ctx *c = (struct conn_ctx *)arg;
    char *payload;
    uint16_t type;
    uint32_t plen;
    int rc;

    payload = (char *)malloc((size_t)EXP6_MAX_PAYLOAD + 1u);
    if (payload == NULL) {
        log_event("连接 #%d 内存不足，直接断开", c->cid);
        ctx_release(c);
        pthread_mutex_lock(&g_online_mutex);
        g_online--;
        pthread_mutex_unlock(&g_online_mutex);
        free(c);
        return NULL;
    }

    log_event("连接 #%d %s 开始服务", c->cid, c->peer);

    for (;;) {
        type = 0;
        plen = 0;
        rc = exp6_recv_frame(c->fd, &type, payload, EXP6_MAX_PAYLOAD, &plen);

        if (rc == EXP6_ERR_PEER_CLOSED) {
            log_event("连接 #%d %s 对端正常关闭", c->cid, c->peer);
            break;
        }
        if (rc == EXP6_ERR_TIMEOUT) {
            log_event("连接 #%d %s 空闲超时，断开", c->cid, c->peer);
            break;
        }
        if (rc != EXP6_OK) {
            /* Magic/Length/Type 错误意味着字节流已错位，无法恢复 */
            log_event("连接 #%d %s 收帧失败（%s），断开", c->cid, c->peer, exp6_strerror(rc));
            break;
        }

        if (type == EXP6_PKT_FILE_DATA) {
            rc = exp6_transfer_on_data(c, (const unsigned char *)payload, plen);
            if (rc < 0) {
                log_event("连接 #%d %s 文件数据帧处理失败，断开", c->cid, c->peer);
                break;
            }
            continue;
        }
        if (type != EXP6_PKT_CONTROL_REQ) {
            (void)exp6_reply_err(c, "BAD_TYPE", "期望 CONTROL_REQ 或 FILE_DATA");
            continue;
        }

        rc = handle_control(c, payload, plen);
        if (rc == EXP6_CMD_CLOSE) {
            log_event("连接 #%d %s 请求退出", c->cid, c->peer);
            break;
        }
        if (rc < 0) {
            log_event("连接 #%d %s 发送失败（%s），断开", c->cid, c->peer, exp6_strerror(rc));
            break;
        }
    }

    free(payload);
    ctx_release(c);

    /* 连接一旦结束就释放该账号的会话，否则用户要等到超时才
     * 能在别的终端重新登录。online_release 自己加锁，不能放在
     * 下面 g_online_mutex 的临界区里，否则自锁。 */
    if (c->logged_in) {
        online_release(c->user);
    }

    pthread_mutex_lock(&g_online_mutex);
    g_online--;
    if (c->logged_in) {
        log_event("连接 #%d %s 用户 %s 断开，当前在线 %d",
                  c->cid, c->peer, c->user, g_online);
    } else {
        log_event("连接 #%d %s 结束，当前在线 %d", c->cid, c->peer, g_online);
    }
    pthread_mutex_unlock(&g_online_mutex);

    free(c);
    return NULL;
}

/* ---------------- 主线程：listen / accept ---------------- */

static void set_io_timeout(int fd, int sec)
{
    struct timeval tv;
    tv.tv_sec = sec;
    tv.tv_usec = 0;
    int one = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

    /* 帧头只有 10 字节。若放任 Nagle 算法，小包会等对端延迟 ACK，
     * 与逐块发送的 FILE_DATA 叠加后吞吐量会明显下降。 */
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
}

static int make_listener(unsigned short port)
{
    int fd;
    int opt = 1;
    struct sockaddr_in addr;

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        exp6_log_errno("socket");
        return -1;
    }
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof opt);

    memset(&addr, 0, sizeof addr);
    addr.sin_family      = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port        = htons(port);

    if (bind(fd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        exp6_log_errno("bind");
        close(fd);
        return -1;
    }
    if (listen(fd, 16) < 0) {
        exp6_log_errno("listen");
        close(fd);
        return -1;
    }
    return fd;
}

int server_run(const struct server_config *cfg)
{
    int lfd;
    struct conn_ctx *c;
    pthread_t tid;
    pthread_attr_t attr;

    snprintf(g_data_dir,  sizeof g_data_dir,  "%s/data",  cfg->root);
    snprintf(g_files_dir, sizeof g_files_dir, "%s/files", cfg->root);
    g_port = cfg->port;

    if (mkdir(g_data_dir, 0755) != 0 && errno != EEXIST) {
        exp6_log_errno(g_data_dir);
        return -1;
    }
    if (mkdir(g_files_dir, 0755) != 0 && errno != EEXIST) {
        exp6_log_errno(g_files_dir);
        return -1;
    }
    if (auth_init(g_data_dir) != 0) {
        log_event("用户表初始化失败");
        return -1;
    }
    if (fm_init(g_files_dir, g_data_dir) != 0) {
        log_event("文件元数据初始化失败");
        return -1;
    }
    if (transfer_init(g_files_dir) != 0) {
        log_event("传输模块初始化失败");
        return -1;
    }

    if (pthread_attr_init(&attr) != 0) {
        return -1;
    }
    (void)pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);

    lfd = make_listener(g_port);
    if (lfd < 0) {
        pthread_attr_destroy(&attr);
        return -1;
    }

    log_event("服务端已启动，监听 0.0.0.0:%u，数据目录 %s，文件目录 %s",
              (unsigned)g_port, g_data_dir, g_files_dir);

    for (;;) {
        struct sockaddr_in peer;
        socklen_t plen = sizeof peer;
        int fd;
        int cid;

        fd = accept(lfd, (struct sockaddr *)&peer, &plen);
        if (fd < 0) {
            if (errno == EINTR) {
                continue;
            }
            exp6_log_errno("accept");
            break;
        }

        pthread_mutex_lock(&g_online_mutex);
        if (g_online >= EXP6_MAX_CONN) {
            pthread_mutex_unlock(&g_online_mutex);
            (void)exp6_send_frame(fd, EXP6_PKT_ERROR,
                                  "ERR\tSERVER_FULL\t在线连接已达上限",
                                  (uint32_t)strlen("ERR\tSERVER_FULL\t在线连接已达上限"));
            close(fd);
            log_event("拒绝新连接：在线已达上限 %d", EXP6_MAX_CONN);
            continue;
        }
        g_online++;
        cid = ++g_cid_seq;
        log_event("接受连接 #%d %s:%u，当前在线 %d",
                  cid, inet_ntoa(peer.sin_addr), (unsigned)ntohs(peer.sin_port), g_online);
        pthread_mutex_unlock(&g_online_mutex);

        set_io_timeout(fd, EXP6_IO_TIMEOUT_S);

        c = (struct conn_ctx *)calloc(1, sizeof *c);
        if (c == NULL) {
            close(fd);
            pthread_mutex_lock(&g_online_mutex);
            g_online--;
            pthread_mutex_unlock(&g_online_mutex);
            log_event("连接 #%d 上下文分配失败", cid);
            continue;
        }
        c->fd = fd;
        c->cid = cid;
        c->up_fd = -1;
        snprintf(c->peer, sizeof c->peer, "%s:%u",
                 inet_ntoa(peer.sin_addr), (unsigned)ntohs(peer.sin_port));

        if (pthread_create(&tid, &attr, worker_main, c) != 0) {
            close(fd);
            free(c);
            pthread_mutex_lock(&g_online_mutex);
            g_online--;
            pthread_mutex_unlock(&g_online_mutex);
            log_event("连接 #%d 线程创建失败", cid);
            continue;
        }
    }

    pthread_attr_destroy(&attr);
    close(lfd);
    return 0;
}
