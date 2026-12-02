#ifndef EXP6_SERVER_H
#define EXP6_SERVER_H

#include <stdint.h>
#include <stddef.h>
#include <limits.h>
#include <pthread.h>

#include "protocol_defs.h"

/* ---------------- 可调参数 ---------------- */
#define EXP6_MAX_CONN        16      /* 同时在线连接上限 */
#define EXP6_USER_MAX        64

struct server_config {
    unsigned short port;
    const char    *root;     /* 项目根目录，其下需有 data/ 与 files/ */
};

/* ---------------- 每条连接的上下文 ----------------
 * 每个连接一份，由 accept 主线程 malloc，Worker 线程独占使用并负责 free。
 * 刻意不使用固定槽位数组：槽位会在连接断开后被复用，而线程可能尚未
 * 开始执行，会产生“拿到已被归还的槽位”的竞态。
 */
struct conn_ctx {
    int  fd;
    int  cid;                    /* 连接序号，仅用于日志 */
    char peer[64];               /* "ip:port" */

    /* 会话状态 */
    int  logged_in;
    char user[EXP6_USER_MAX + 1];
    int  is_admin;

    /* 当前上传上下文 */
    int      up_active;
    uint32_t up_tid;
    int      up_fd;
    char     up_tmp[PATH_MAX];
    char     up_name[EXP6_NAME_MAX + 1];
    uint64_t up_expect_size;
    uint64_t up_got_size;
    char     up_expect_sha[65];

    /* 当前下载的 transfer_id，用于 DOWNLOAD_FINISH 配对 */
    uint32_t down_tid;
};

/* ---------------- 命令分发 ----------------
 * 每个模块自带一张以 {NULL, NULL} 结尾的命令表，server.c 只负责
 * 把所有表串起来查找。新增模块不需要改动分发逻辑。
 *
 * 处理函数返回值：
 *   0               继续服务
 *   EXP6_CMD_CLOSE  处理完关闭连接
 *   负数            发送失败等错误，由 Worker 记录并断开
 */
#define EXP6_CMD_CLOSE 1

struct cmd_entry {
    const char *name;
    int (*fn)(struct conn_ctx *c, char **tok, int ntok);
};

extern const struct cmd_entry exp6_core_cmds[];
extern const struct cmd_entry exp6_auth_cmds[];
extern const struct cmd_entry exp6_fm_cmds[];
extern const struct cmd_entry exp6_transfer_cmds[];

/* ---------------- 应答辅助（各模块共用） ---------------- */
int exp6_send_ctrl(struct conn_ctx *c, uint16_t type, const char *s);
int exp6_reply_ok(struct conn_ctx *c, const char *tail);
int exp6_reply_err(struct conn_ctx *c, const char *code, const char *detail);

/* 未登录则回 NOT_LOGGED_IN 并返回 -1，已登录返回 0 */
int exp6_require_login(struct conn_ctx *c);

/* ---------------- 在线会话表 ----------------
 * 同一账号在同一时刻只允许一个有效会话。
 * 连接断开（Worker 退出）或主动 LOGOUT 时必须调用 online_release()。
 * 返回 0 成功；-1 该账号已在线；-2 会话表已满。
 */
int  online_register(const char *user, int cid, const char *peer);
void online_release(const char *user);
int  online_count(void);

/* ---------------- 服务端生命周期 ---------------- */
int            server_run(const struct server_config *cfg);
const char    *server_files_dir(void);
const char    *server_data_dir(void);
unsigned short server_listen_port(void);

#endif /* EXP6_SERVER_H */
