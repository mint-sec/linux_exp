#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <pthread.h>

#include "common.h"
#include "server.h"
#include "auth.h"
#include "storage.h"
#include "transfer.h"
#include "logger.h"

#define EXP6_MAX_USERS 32

struct user_rec {
    char name[EXP6_USER_MAX + 1];
    char hash[65];          /* sha256(口令) 的十六进制 */
    int  is_admin;
};

/* user_mutex：保护用户表。与 online/file/log 三把锁互不嵌套。 */
static pthread_mutex_t g_user_mutex = PTHREAD_MUTEX_INITIALIZER;
static struct user_rec  g_users[EXP6_MAX_USERS];
static int              g_user_count = 0;
static char             g_users_path[PATH_MAX];

static int load_users(void)
{
    FILE *fp;
    char line[256];
    int n = 0;

    fp = fopen(g_users_path, "r");
    if (fp == NULL) {
        return -1;
    }

    while (n < EXP6_MAX_USERS && exp6_read_line(fp, line, sizeof line) == 0) {
        char *name = line;
        char *hash = strchr(name, '\t');
        char *role;

        if (hash == NULL) {
            continue;
        }
        *hash++ = '\0';
        role = strchr(hash, '\t');
        if (role == NULL) {
            continue;
        }
        *role++ = '\0';

        snprintf(g_users[n].name, sizeof g_users[n].name, "%s", name);
        snprintf(g_users[n].hash, sizeof g_users[n].hash, "%s", hash);
        g_users[n].is_admin = (strcmp(role, "admin") == 0) ? 1 : 0;
        n++;
    }
    (void)fclose(fp);

    g_user_count = n;
    return (n > 0) ? 0 : -1;
}

static int create_default_users(void)
{
    static const struct { const char *name; const char *pass; int admin; } defs[] = {
        { "admin", "admin123", 1 },
        { "user1", "123456",   0 },
        { "user2", "123456",   0 }
    };
    char buf[512];
    size_t off = 0;
    size_t i;

    for (i = 0; i < sizeof defs / sizeof defs[0]; i++) {
        char hex[65];
        if (exp6_sha256_buf(defs[i].pass, strlen(defs[i].pass), hex) != 0) {
            return -1;
        }
        off += (size_t)snprintf(buf + off, sizeof buf - off, "%s\t%s\t%s\n",
                                defs[i].name, hex,
                                defs[i].admin ? "admin" : "user");
    }
    return exp6_atomic_write(g_users_path, buf, off);
}

int auth_init(const char *data_dir)
{
    if (data_dir == NULL) {
        return -1;
    }
    if (snprintf(g_users_path, sizeof g_users_path, "%s/users.txt", data_dir)
            >= (int)sizeof g_users_path) {
        return -1;
    }

    if (load_users() == 0) {
        return 0;
    }

    /* 首次运行：生成默认账号后重新载入 */
    if (create_default_users() != 0) {
        return -1;
    }
    if (load_users() != 0) {
        return -1;
    }

    log_event("已生成默认用户表 %s（admin/admin123, user1/123456, user2/123456）",
              g_users_path);
    return 0;
}

int auth_login(struct conn_ctx *ctx, const char *user, const char *pass)
{
    char hash[65];
    int i;
    int matched = 0;
    int is_admin = 0;
    int rc;

    if (ctx == NULL || user == NULL || pass == NULL || user[0] == '\0') {
        return -1;
    }
    if (exp6_sha256_buf(pass, strlen(pass), hash) != 0) {
        return -1;
    }

    pthread_mutex_lock(&g_user_mutex);
    for (i = 0; i < g_user_count; i++) {
        if (strcmp(g_users[i].name, user) == 0) {
            /* 教学实现：口令摘要直接比对。真实系统应由恒定时间比较 +
             * 带盐的 scrypt/argon2 取代，此处不追求抗侧信道。 */
            if (strcmp(g_users[i].hash, hash) == 0) {
                matched  = 1;
                is_admin = g_users[i].is_admin;
            }
            break;
        }
    }
    pthread_mutex_unlock(&g_user_mutex);

    if (!matched) {
        return -1;
    }

    /* 会话唯一性：同一账号同一时刻只能有一个有效会话。
     * 检查与登记在同一次加锁内完成，并发登录不会都通过。 */
    rc = online_register(user, ctx->cid, ctx->peer);
    if (rc == -1) {
        return -2;                      /* 已在其他终端登录 */
    }
    if (rc != 0) {
        return -3;                      /* 会话表满 */
    }

    ctx->logged_in = 1;
    ctx->is_admin  = is_admin;
    snprintf(ctx->user, sizeof ctx->user, "%s", user);
    return 0;
}

void auth_logout(struct conn_ctx *ctx)
{
    if (ctx == NULL) {
        return;
    }
    if (ctx->logged_in) {
        online_release(ctx->user);      /* 主动登出立刻释放会话 */
    }
    ctx->logged_in = 0;
    ctx->is_admin  = 0;
    ctx->user[0]   = '\0';
}

/* ---------------- 命令处理 ---------------- */

static int cmd_login(struct conn_ctx *c, char **tok, int ntok)
{
    char tail[160];
    int rc;

    if (c->logged_in) {
        return exp6_reply_err(c, "ALREADY_LOGGED_IN", c->user);
    }
    if (ntok != 3) {
        return exp6_reply_err(c, "BAD_REQUEST", "LOGIN 需要 3 个字段");
    }
    if (strlen(tok[1]) > EXP6_USER_MAX || strlen(tok[2]) > 128) {
        return exp6_reply_err(c, "BAD_REQUEST", "用户名或口令过长");
    }

    rc = auth_login(c, tok[1], tok[2]);
    if (rc == -2) {
        log_event("连接 #%d %s 账号 %s 已在其他终端登录，拒绝重复登录",
                  c->cid, c->peer, tok[1]);
        return exp6_reply_err(c, "ALREADY_ONLINE", "该账号已在其他终端登录");
    }
    if (rc == -3) {
        return exp6_reply_err(c, "SERVER_FULL", "会话表已满");
    }
    if (rc != 0) {
        log_event("连接 #%d %s 登录失败（用户名或口令错误，尝试用户=%s）",
                  c->cid, c->peer, tok[1]);
        return exp6_reply_err(c, "AUTH_FAILED", "用户名或密码错误");
    }

    log_event("连接 #%d %s 登录成功 用户=%s 角色=%s",
              c->cid, c->peer, c->user, c->is_admin ? "admin" : "user");

    snprintf(tail, sizeof tail, "WELCOME\t%s\t%s",
             c->user, c->is_admin ? "admin" : "user");
    return exp6_reply_ok(c, tail);
}

static int cmd_logout(struct conn_ctx *c, char **tok, int ntok)
{
    (void)tok;
    (void)ntok;

    if (!c->logged_in) {
        return exp6_reply_err(c, "NOT_LOGGED_IN", "尚未登录");
    }
    log_event("连接 #%d %s 用户 %s 注销", c->cid, c->peer, c->user);
    /* 必须先清理未完成的传输：否则这条连接会一直卡在
     * “已有未完成的上传”，之后无法再发起任何上传。 */
    exp6_transfer_abort(c);
    auth_logout(c);
    return exp6_reply_ok(c, "BYE");
}

const struct cmd_entry exp6_auth_cmds[] = {
    { "LOGIN",  cmd_login  },
    { "LOGOUT", cmd_logout },
    { NULL,     NULL       }
};
