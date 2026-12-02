#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>

#include "common.h"
#include "server.h"
#include "file_manager.h"
#include "storage.h"
#include "logger.h"

/* file_mutex   ：保护元数据表本身
 * persist_mutex：串行化落盘。落盘时只持 persist_mutex + 短暂持 file_mutex
 *                取快照，真正的文件 I/O 不持 file_mutex。
 */
static pthread_mutex_t g_file_mutex    = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_persist_mutex = PTHREAD_MUTEX_INITIALIZER;

static struct file_meta g_files[EXP6_MAX_FILES];
static int              g_file_count = 0;
static uint32_t         g_next_id = 1;

static char g_files_dir[PATH_MAX];
static char g_files_path[PATH_MAX];

int fm_valid_name(const char *name)
{
    size_t i;
    size_t n;

    if (name == NULL) {
        return -1;
    }
    n = strlen(name);
    if (n == 0 || n > EXP6_NAME_MAX) {
        return -1;
    }
    if (name[0] == '.') {
        return -1;                      /* 拒绝 . .. .foo */
    }
    if (strstr(name, "..") != NULL) {
        return -1;
    }
    for (i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)name[i];
        if (ch < 0x20 || ch == 0x7F) {
            return -1;                  /* 控制字符 */
        }
        if (ch == '/' || ch == '\\') {
            return -1;                  /* 路径分隔符 */
        }
        if (ch == '\t' || ch == '\n' || ch == '\r') {
            return -1;                  /* 协议字段分隔符 */
        }
    }
    return 0;
}

int fm_path(uint32_t id, char *out, size_t cap)
{
    if (out == NULL) {
        return -1;
    }
    if (snprintf(out, cap, "%s/%u.dat", g_files_dir, (unsigned)id) >= (int)cap) {
        return -1;
    }
    return 0;
}

int fm_lookup(const char *name, struct file_meta *out)
{
    int i;
    int found = -1;

    if (name == NULL) {
        return -1;
    }

    pthread_mutex_lock(&g_file_mutex);
    for (i = 0; i < g_file_count; i++) {
        if (strcmp(g_files[i].name, name) == 0) {
            if (out != NULL) {
                *out = g_files[i];
            }
            found = 0;
            break;
        }
    }
    pthread_mutex_unlock(&g_file_mutex);
    return found;
}

int fm_count(void)
{
    int n;
    pthread_mutex_lock(&g_file_mutex);
    n = g_file_count;
    pthread_mutex_unlock(&g_file_mutex);
    return n;
}

int fm_snapshot(struct file_meta *out, int cap)
{
    int n;

    if (out == NULL || cap <= 0) {
        return 0;
    }
    pthread_mutex_lock(&g_file_mutex);
    n = (g_file_count < cap) ? g_file_count : cap;
    memcpy(out, g_files, (size_t)n * sizeof g_files[0]);
    pthread_mutex_unlock(&g_file_mutex);
    return n;
}

/* ---------------- 落盘 ---------------- */

static int dump_locked(char *buf, size_t cap, size_t *out_len)
{
    size_t off = 0;
    int i;

    /* 调用方已持 g_file_mutex */
    for (i = 0; i < g_file_count; i++) {
        int n = snprintf(buf + off, cap - off, "%u\t%s\t%llu\t%s\t%s\t%llu\n",
                         (unsigned)g_files[i].id,
                         g_files[i].name,
                         (unsigned long long)g_files[i].size,
                         g_files[i].sha256,
                         g_files[i].owner,
                         (unsigned long long)g_files[i].mtime);
        if (n < 0) {
            return -1;
        }
        if ((size_t)n >= cap - off) {
            return -1;
        }
        off += (size_t)n;
    }
    *out_len = off;
    return 0;
}

int fm_persist(void)
{
    char *buf;
    size_t len = 0;
    int rc;

    buf = (char *)malloc(EXP6_MAX_FILES * 512u + 1u);
    if (buf == NULL) {
        return -1;
    }

    pthread_mutex_lock(&g_persist_mutex);

    pthread_mutex_lock(&g_file_mutex);
    rc = dump_locked(buf, EXP6_MAX_FILES * 512u + 1u, &len);
    pthread_mutex_unlock(&g_file_mutex);

    if (rc == 0) {
        rc = exp6_atomic_write(g_files_path, buf, len);
    }

    pthread_mutex_unlock(&g_persist_mutex);
    free(buf);
    return rc;
}

/* ---------------- 载入 ---------------- */

static void load_files(void)
{
    FILE *fp;
    char line[1024];
    int dropped = 0;

    fp = fopen(g_files_path, "r");
    if (fp == NULL) {
        return;
    }

    while (g_file_count < EXP6_MAX_FILES && exp6_read_line(fp, line, sizeof line) == 0) {
        char *field[6];
        int nf = 0;
        char *p = line;
        struct file_meta *m;
        char path[PATH_MAX];

        while (nf < 6) {
            char *t;
            field[nf++] = p;
            t = strchr(p, '\t');
            if (t == NULL) {
                break;
            }
            *t = '\0';
            p = t + 1;
        }
        if (nf != 6) {
            continue;
        }
        if (fm_valid_name(field[1]) != 0) {
            continue;
        }

        m = &g_files[g_file_count];
        memset(m, 0, sizeof *m);
        m->id   = (uint32_t)strtoul(field[0], NULL, 10);
        snprintf(m->name,   sizeof m->name,   "%s", field[1]);
        m->size = (uint64_t)strtoull(field[2], NULL, 10);
        snprintf(m->sha256, sizeof m->sha256, "%s", field[3]);
        snprintf(m->owner,  sizeof m->owner,  "%s", field[4]);
        m->mtime = (uint64_t)strtoull(field[5], NULL, 10);

        /* 元数据存在但物理文件缺失：丢弃该条，避免 LIST 出幽灵文件 */
        if (fm_path(m->id, path, sizeof path) != 0 || access(path, R_OK) != 0) {
            dropped++;
            continue;
        }

        if (m->id >= g_next_id) {
            g_next_id = m->id + 1;
        }
        g_file_count++;
    }
    (void)fclose(fp);

    if (dropped > 0) {
        log_event("载入文件元数据时丢弃 %d 条（物理文件缺失）", dropped);
    }
}

int fm_init(const char *files_dir, const char *data_dir)
{
    if (files_dir == NULL || data_dir == NULL) {
        return -1;
    }
    if (snprintf(g_files_dir, sizeof g_files_dir, "%s", files_dir)
            >= (int)sizeof g_files_dir) {
        return -1;
    }
    if (snprintf(g_files_path, sizeof g_files_path, "%s/files.txt", data_dir)
            >= (int)sizeof g_files_path) {
        return -1;
    }

    load_files();
    log_event("文件元数据载入完成：共 %d 个文件", g_file_count);
    return 0;
}

/* ---------------- 增删 ---------------- */

int fm_add(const char *name, uint64_t size, const char *sha,
           const char *owner, struct file_meta *out)
{
    struct file_meta rec;
    int i;

    if (name == NULL || sha == NULL || owner == NULL) {
        return -1;
    }
    if (fm_valid_name(name) != 0) {
        return -1;
    }

    memset(&rec, 0, sizeof rec);
    rec.id    = g_next_id;
    rec.size  = size;
    rec.mtime = (uint64_t)time(NULL);
    snprintf(rec.name,   sizeof rec.name,   "%s", name);
    snprintf(rec.sha256, sizeof rec.sha256, "%s", sha);
    snprintf(rec.owner,  sizeof rec.owner,  "%s", owner);

    pthread_mutex_lock(&g_file_mutex);
    for (i = 0; i < g_file_count; i++) {
        if (strcmp(g_files[i].name, name) == 0) {
            pthread_mutex_unlock(&g_file_mutex);
            return -2;                  /* 不允许同名覆盖 */
        }
    }
    if (g_file_count >= EXP6_MAX_FILES) {
        pthread_mutex_unlock(&g_file_mutex);
        return -1;
    }
    rec.id = g_next_id++;
    g_files[g_file_count++] = rec;
    pthread_mutex_unlock(&g_file_mutex);

    if (out != NULL) {
        *out = rec;
    }
    return fm_persist();
}

int fm_delete(const char *name, const char *user, int is_admin,
              struct file_meta *out)
{
    int i;
    int idx = -1;
    struct file_meta victim;
    char path[PATH_MAX];

    if (name == NULL || user == NULL) {
        return -1;
    }

    pthread_mutex_lock(&g_file_mutex);
    for (i = 0; i < g_file_count; i++) {
        if (strcmp(g_files[i].name, name) == 0) {
            idx = i;
            break;
        }
    }
    if (idx < 0) {
        pthread_mutex_unlock(&g_file_mutex);
        return -1;
    }
    /* 普通用户只能删自己的文件；管理员不限 */
    if (!is_admin && strcmp(g_files[idx].owner, user) != 0) {
        if (out != NULL) {
            *out = g_files[idx];        /* 回填属主，供调用方记录越权尝试 */
        }
        pthread_mutex_unlock(&g_file_mutex);
        return -2;
    }

    victim = g_files[idx];
    memmove(&g_files[idx], &g_files[idx + 1],
            (size_t)(g_file_count - idx - 1) * sizeof g_files[0]);
    g_file_count--;
    pthread_mutex_unlock(&g_file_mutex);

    if (fm_path(victim.id, path, sizeof path) == 0 && unlink(path) != 0) {
        log_event("删除物理文件失败 %s: %s", path, strerror(errno));
    }
    if (fm_persist() != 0) {
        log_event("删除后元数据落盘失败");
    }
    if (out != NULL) {
        *out = victim;
    }
    return 0;
}

/* ---------------- 命令 ---------------- */

#define EXP6_FM_TOKEN "FILE"

static int cmd_list(struct conn_ctx *c, char **tok, int ntok)
{
    struct file_meta *snap;
    char line[EXP6_MAX_PAYLOAD];
    char head[64];
    int n;
    int i;

    (void)tok;
    (void)ntok;

    if (exp6_require_login(c) != 0) {
        return 0;
    }

    snap = (struct file_meta *)calloc(EXP6_MAX_FILES, sizeof *snap);
    if (snap == NULL) {
        return exp6_reply_err(c, "IO_ERROR", "服务器内存不足");
    }
    n = fm_snapshot(snap, EXP6_MAX_FILES);

    snprintf(head, sizeof head, "COUNT\t%d", n);
    if (exp6_reply_ok(c, head) != EXP6_OK) {
        free(snap);
        return EXP6_ERR_IO;
    }

    for (i = 0; i < n; i++) {
        int rc;
        snprintf(line, sizeof line, "%s\t%u\t%s\t%llu\t%s\t%llu\t%s",
                 EXP6_FM_TOKEN,
                 (unsigned)snap[i].id,
                 snap[i].name,
                 (unsigned long long)snap[i].size,
                 snap[i].owner,
                 (unsigned long long)snap[i].mtime,
                 snap[i].sha256);
        rc = exp6_send_ctrl(c, EXP6_PKT_CONTROL_RESP, line);
        if (rc != EXP6_OK) {
            free(snap);
            return rc;
        }
    }

    free(snap);
    return 0;
}

static int cmd_query(struct conn_ctx *c, char **tok, int ntok)
{
    struct file_meta m;
    char line[EXP6_MAX_PAYLOAD];

    if (exp6_require_login(c) != 0) {
        return 0;
    }
    if (ntok != 2) {
        return exp6_reply_err(c, "BAD_REQUEST", "QUERY 需要 1 个文件名");
    }
    if (fm_lookup(tok[1], &m) != 0) {
        return exp6_reply_err(c, "NO_SUCH_FILE", tok[1]);
    }

    snprintf(line, sizeof line, "%s\t%u\t%s\t%llu\t%s\t%llu\t%s",
             EXP6_FM_TOKEN,
             (unsigned)m.id, m.name,
             (unsigned long long)m.size,
             m.owner,
             (unsigned long long)m.mtime,
             m.sha256);
    return exp6_reply_ok(c, line);
}

static int cmd_delete(struct conn_ctx *c, char **tok, int ntok)
{
    struct file_meta victim;
    char line[EXP6_MAX_PAYLOAD];
    int rc;

    if (exp6_require_login(c) != 0) {
        return 0;
    }
    if (ntok != 2) {
        return exp6_reply_err(c, "BAD_REQUEST", "DELETE 需要 1 个文件名");
    }

    rc = fm_delete(tok[1], c->user, c->is_admin, &victim);
    if (rc == -2) {
        log_event("连接 #%d 用户 %s 越权删除 %s（属主 %s）被拒绝",
                  c->cid, c->user, tok[1], victim.owner);
        return exp6_reply_err(c, "PERM_DENIED", "只能删除自己上传的文件");
    }
    if (rc != 0) {
        return exp6_reply_err(c, "NO_SUCH_FILE", tok[1]);
    }

    log_event("连接 #%d 用户 %s 删除文件 %s（%llu 字节）",
              c->cid, c->user, victim.name, (unsigned long long)victim.size);

    snprintf(line, sizeof line, "DELETED\t%s", victim.name);
    return exp6_reply_ok(c, line);
}

const struct cmd_entry exp6_fm_cmds[] = {
    { "LIST",   cmd_list   },
    { "QUERY",  cmd_query  },
    { "DELETE", cmd_delete },
    { NULL,     NULL       }
};
