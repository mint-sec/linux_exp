#include <errno.h>
#include <fcntl.h>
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

/* ============================================================
 * MIME 类型识别
 *
 * 三级判定，优先级从高到低：
 *   1. 魔数嗅探   —— 读文件头 512 字节。把 a.txt 改名成 a.png 骗不过这一级
 *   2. 扩展名映射 —— 文本类文件通常没有魔数，只能靠名字
 *   3. 无 NUL 字节 —— 连扩展名都没有的文本也能认出来
 * 全部失败则 application/octet-stream
 * ============================================================ */

static const char *mime_from_magic(const unsigned char *b, size_t n)
{
    static const unsigned char PNG[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    static const unsigned char PDF[4] = {'%', 'P', 'D', 'F'};
    static const unsigned char ELF[4] = {0x7F, 'E', 'L', 'F'};
    static const unsigned char XZ[6]  = {0xFD, '7', 'z', 'X', 'Z', 0x00};
    static const unsigned char SQL[6] = {'S', 'Q', 'L', 'i', 't', 'e'};

    if (n >= 8 && memcmp(b, PNG, 8) == 0) {
        return "image/png";
    }
    if (n >= 3 && b[0] == 0xFF && b[1] == 0xD8 && b[2] == 0xFF) {
        return "image/jpeg";
    }
    if (n >= 6 && (memcmp(b, "GIF87a", 6) == 0 || memcmp(b, "GIF89a", 6) == 0)) {
        return "image/gif";
    }
    if (n >= 2 && b[0] == 'B' && b[1] == 'M') {
        return "image/bmp";
    }
    if (n >= 4 && memcmp(b, PDF, 4) == 0) {
        return "application/pdf";
    }
    /* ZIP 有四种起始标记：普通包、空包、跨卷 */
    if (n >= 4 && b[0] == 'P' && b[1] == 'K'
        && (b[2] == 0x03 || b[2] == 0x05 || b[2] == 0x07)) {
        return "application/zip";
    }
    if (n >= 2 && b[0] == 0x1F && b[1] == 0x8B) {
        return "application/gzip";
    }
    if (n >= 4 && memcmp(b, ELF, 4) == 0) {
        return "application/x-elf";
    }
    if (n >= 6 && memcmp(b, XZ, 6) == 0) {
        return "application/x-xz";
    }
    if (n >= 6 && memcmp(b, SQL, 6) == 0) {
        return "application/x-sqlite3";
    }
    if (n >= 2 && b[0] == 'M' && b[1] == 'Z') {
        return "application/x-msdownload";
    }
    if (n >= 12 && memcmp(b, "RIFF", 4) == 0 && memcmp(b + 8, "WAVE", 4) == 0) {
        return "audio/wav";
    }
    /* MP4/MOV：偏移 4 处是 "ftyp" */
    if (n >= 12 && memcmp(b + 4, "ftyp", 4) == 0) {
        return "video/mp4";
    }
    if (n >= 4 && memcmp(b, "OggS", 4) == 0) {
        return "audio/ogg";
    }
    if (n >= 3 && memcmp(b, "ID3", 3) == 0) {
        return "audio/mpeg";
    }
    return NULL;
}

static const char *mime_from_ext(const char *name)
{
    static const struct { const char *ext; const char *mime; } tab[] = {
        {"txt", "text/plain"},        {"log", "text/plain"},
        {"csv", "text/csv"},          {"md",  "text/markdown"},
        {"c",   "text/x-c"},          {"h",   "text/x-c"},
        {"cc",  "text/x-c"},          {"cpp", "text/x-c"},
        {"py",  "text/x-python"},     {"sh",  "text/x-shellscript"},
        {"json","application/json"},  {"xml", "application/xml"},
        {"html","text/html"},         {"htm", "text/html"},
        {"css", "text/css"},          {"js",  "text/javascript"},
        {"png", "image/png"},         {"jpg", "image/jpeg"},
        {"jpeg","image/jpeg"},        {"gif", "image/gif"},
        {"bmp", "image/bmp"},         {"webp","image/webp"},
        {"pdf", "application/pdf"},   {"zip", "application/zip"},
        {"gz",  "application/gzip"},  {"xz",  "application/x-xz"},
        {"tar", "application/x-tar"}, {"mp4", "video/mp4"},
        {"mp3", "audio/mpeg"},
        /* 常见二进制后缀：显式映射，避免落到下面的文本启发式 */
        {"bin", "application/octet-stream"},
        {"dat", "application/octet-stream"},
        {"img", "application/octet-stream"},
        {"so",  "application/x-sharedlib"},
        {"o",   "application/x-object"},
        {"a",   "application/x-archive"},
        {"exe", "application/x-msdownload"},
        {"dll", "application/x-msdownload"},
        {"7z",  "application/x-7z-compressed"},
        {"rar", "application/vnd.rar"},
        {"deb", "application/vnd.debian.binary-package"},
        {"wasm","application/wasm"},
        {NULL, NULL}
    };
    const char *dot;
    char ext[16];
    size_t i;
    int k;

    if (name == NULL) {
        return NULL;
    }
    dot = strrchr(name, '.');
    if (dot == NULL || dot == name || dot[1] == '\0') {
        return NULL;
    }
    dot++;
    for (k = 0; dot[k] != '\0' && k < 15; k++) {
        char ch = dot[k];
        if (ch >= 'A' && ch <= 'Z') {
            ch = (char)(ch - 'A' + 'a');
        }
        ext[k] = ch;
    }
    ext[k] = '\0';

    for (i = 0; tab[i].ext != NULL; i++) {
        if (strcmp(tab[i].ext, ext) == 0) {
            return tab[i].mime;
        }
    }
    return NULL;
}

const char *fm_detect_mime(const char *path, const char *name)
{
    unsigned char buf[512];
    const char *m;
    ssize_t n = 0;
    ssize_t i;
    size_t bad;
    int fd;

    if (path != NULL) {
        fd = open(path, O_RDONLY);
        if (fd >= 0) {
            n = read(fd, buf, sizeof buf);
            (void)close(fd);
            if (n < 0) {
                n = 0;
            }
            if (n > 0) {
                m = mime_from_magic(buf, (size_t)n);
                if (m != NULL) {
                    return m;
                }
            }
        }
    }

    m = mime_from_ext(name);
    if (m != NULL) {
        return m;
    }

    /* 没有魔数也没有认识的扩展名：判断是不是纯文本。
     *
     * 只排除 NUL 是不够的：随机二进制里，512 字节中一个 NUL 都没有的
     * 概率约为 (255/256)^512 ≈ 13%，会被误判成文本（实测踩到过）。
     * 所以改为看「不合格字节」的占比：可打印 ASCII、常见空白、
     * 以及 UTF-8 高位字节算合格；不合格超过 5% 就判为二进制。
     * 随机数据的不合格率约 11%，稳定超过阈值。 */
    bad = 0;
    for (i = 0; i < n; i++) {
        unsigned char ch = buf[i];
        int okch = (ch >= 0x20 && ch <= 0x7E)
                || ch == 0x09 || ch == 0x0A || ch == 0x0D
                || ch >= 0x80;
        if (!okch) {
            bad++;
        }
    }
    if (n > 0 && bad * 20 <= (size_t)n) {
        return "text/plain";
    }
    return "application/octet-stream";
}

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
        int n = snprintf(buf + off, cap - off,
                         "%u\t%s\t%llu\t%s\t%s\t%llu\t%s\n",
                         (unsigned)g_files[i].id,
                         g_files[i].name,
                         (unsigned long long)g_files[i].size,
                         g_files[i].sha256,
                         g_files[i].owner,
                         (unsigned long long)g_files[i].mtime,
                         g_files[i].mime);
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
        char *field[7];
        int nf = 0;
        char *p = line;
        struct file_meta *m;
        char path[PATH_MAX];

        while (nf < 7) {
            char *t;
            field[nf++] = p;
            t = strchr(p, '\t');
            if (t == NULL) {
                break;
            }
            *t = '\0';
            p = t + 1;
        }
        /* 7 列是新格式；6 列是加了 mime 之前的旧数据，仍然接受，
         * 否则升级一次就把历史文件全丢了 */
        if (nf < 6) {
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

        if (nf >= 7) {
            snprintf(m->mime, sizeof m->mime, "%s", field[6]);
        } else {
            /* 旧格式没有 mime 列，按扩展名/魔数补出来 */
            snprintf(m->mime, sizeof m->mime, "%s", fm_detect_mime(path, m->name));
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
           const char *owner, const char *mime, struct file_meta *out)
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
    snprintf(rec.mime,   sizeof rec.mime,
             "%s", (mime == NULL) ? "application/octet-stream" : mime);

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
        snprintf(line, sizeof line, "%s\t%u\t%s\t%llu\t%s\t%llu\t%s\t%s",
                 EXP6_FM_TOKEN,
                 (unsigned)snap[i].id,
                 snap[i].name,
                 (unsigned long long)snap[i].size,
                 snap[i].owner,
                 (unsigned long long)snap[i].mtime,
                 snap[i].sha256,
                 snap[i].mime);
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

    snprintf(line, sizeof line, "%s\t%u\t%s\t%llu\t%s\t%llu\t%s\t%s",
             EXP6_FM_TOKEN,
             (unsigned)m.id, m.name,
             (unsigned long long)m.size,
             m.owner,
             (unsigned long long)m.mtime,
             m.sha256,
             m.mime);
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
