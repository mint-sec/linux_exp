#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <pthread.h>

#include "common.h"
#include "protocol.h"
#include "server.h"
#include "transfer.h"
#include "file_manager.h"
#include "storage.h"
#include "logger.h"

static char            g_files_dir[PATH_MAX];
static pthread_mutex_t g_tid_mutex = PTHREAD_MUTEX_INITIALIZER;
static uint32_t        g_tid_seq = 0;

static uint32_t next_tid(void)
{
    uint32_t v;
    pthread_mutex_lock(&g_tid_mutex);
    v = ++g_tid_seq;
    pthread_mutex_unlock(&g_tid_mutex);
    return v;
}

static void cleanup_stale_tmp(void)
{
    DIR *d;
    struct dirent *e;
    int n = 0;

    d = opendir(g_files_dir);
    if (d == NULL) {
        return;
    }
    while ((e = readdir(d)) != NULL) {
        char path[PATH_MAX];
        if (strncmp(e->d_name, ".tmp_", 5) != 0) {
            continue;
        }
        if (snprintf(path, sizeof path, "%s/%s", g_files_dir, e->d_name)
                >= (int)sizeof path) {
            continue;
        }
        if (unlink(path) == 0) {
            n++;
        }
    }
    (void)closedir(d);

    if (n > 0) {
        log_event("启动时清理残留临时文件 %d 个", n);
    }
}

int transfer_init(const char *files_dir)
{
    if (files_dir == NULL) {
        return -1;
    }
    if (snprintf(g_files_dir, sizeof g_files_dir, "%s", files_dir)
            >= (int)sizeof g_files_dir) {
        return -1;
    }
    cleanup_stale_tmp();
    return 0;
}

/* 放弃当前上传并删除临时文件 */
static void upload_abort(struct conn_ctx *c)
{
    if (c->up_fd >= 0) {
        close(c->up_fd);
        c->up_fd = -1;
    }
    if (c->up_tmp[0] != '\0') {
        (void)unlink(c->up_tmp);
        c->up_tmp[0] = '\0';
    }
    c->up_active = 0;
    c->up_got_size = 0;
}

/* 供 LOGOUT 等模块调用：清理未完成的上传与下载状态 */
void exp6_transfer_abort(struct conn_ctx *c)
{
    if (c == NULL) {
        return;
    }
    upload_abort(c);
    c->down_tid = 0;
}

/* ---------------- 上传 ---------------- */

static int cmd_upload(struct conn_ctx *c, char **tok, int ntok)
{
    struct file_meta exist;
    char path[PATH_MAX];
    char head[64];
    uint64_t size;
    uint32_t tid;
    int fd;
    size_t i;

    if (exp6_require_login(c) != 0) {
        return 0;
    }
    if (ntok != 4) {
        return exp6_reply_err(c, "BAD_REQUEST", "UPLOAD 需要 文件名 大小 摘要");
    }
    if (c->up_active) {
        return exp6_reply_err(c, "BAD_REQUEST", "已有未完成的上传");
    }
    if (fm_valid_name(tok[1]) != 0) {
        return exp6_reply_err(c, "BAD_NAME", "文件名非法");
    }
    if (strlen(tok[3]) != 64u) {
        return exp6_reply_err(c, "BAD_REQUEST", "摘要必须是 64 位小写十六进制");
    }
    for (i = 0; i < 64u; i++) {
        char ch = tok[3][i];
        int hex = (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
        if (!hex) {
            return exp6_reply_err(c, "BAD_REQUEST", "摘要必须是小写十六进制");
        }
    }

    /* 严格校验大小字段。
     * strtoull 的坑：对 "abc" 返回 0 且不置错，对 "10xyz" 只解析到 10，
     * 对 "-5" 会回绕成一个极大的无符号数。三种都必须拒绝。 */
    if (tok[2][0] == '-') {
        return exp6_reply_err(c, "BAD_REQUEST", "大小不能为负数");
    }
    {
        char *end = NULL;
        errno = 0;
        size = strtoull(tok[2], &end, 10);
        if (end == NULL || *end != '\0' || errno == ERANGE) {
            return exp6_reply_err(c, "BAD_REQUEST", "大小必须是十进制整数");
        }
    }
    if (size > EXP6_MAX_FILE_SIZE) {
        char d[96];
        snprintf(d, sizeof d, "单文件上限 %llu 字节",
                 (unsigned long long)EXP6_MAX_FILE_SIZE);
        return exp6_reply_err(c, "TOO_LARGE", d);
    }
    if (fm_lookup(tok[1], &exist) == 0) {
        return exp6_reply_err(c, "EXISTS", "同名文件已存在，不允许覆盖");
    }

    tid = next_tid();
    if (snprintf(path, sizeof path, "%s/.tmp_%d_%u.part",
                 g_files_dir, c->cid, (unsigned)tid) >= (int)sizeof path) {
        return exp6_reply_err(c, "IO_ERROR", "临时文件路径过长");
    }

    fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (fd < 0) {
        log_event("连接 #%d 创建临时文件失败 %s: %s", c->cid, path, strerror(errno));
        return exp6_reply_err(c, "IO_ERROR", "无法创建临时文件");
    }

    c->up_active      = 1;
    c->up_tid         = tid;
    c->up_fd          = fd;
    c->up_got_size    = 0;
    c->up_expect_size = size;
    snprintf(c->up_tmp,       sizeof c->up_tmp,       "%s", path);
    snprintf(c->up_name,      sizeof c->up_name,      "%s", tok[1]);
    snprintf(c->up_expect_sha, sizeof c->up_expect_sha, "%s", tok[3]);

    log_event("连接 #%d 用户 %s 开始上传 %s（声明 %llu 字节，tid=%u）",
              c->cid, c->user, c->up_name,
              (unsigned long long)size, (unsigned)tid);

    snprintf(head, sizeof head, "%u", (unsigned)tid);
    return exp6_reply_ok(c, head);
}

int exp6_transfer_on_data(struct conn_ctx *c, const unsigned char *payload, uint32_t plen)
{
    const unsigned char *data;
    uint32_t tid;
    uint32_t dlen;
    uint64_t off;

    if (plen < EXP6_FILE_HDR_LEN) {
        return exp6_reply_err(c, "BAD_REQUEST", "FILE_DATA 载荷过短");
    }
    if (!c->up_active) {
        return exp6_reply_err(c, "BAD_REQUEST", "当前没有进行中的上传");
    }

    tid  = exp6_get_u32(payload + EXP6_FILE_OFF_TID);
    off  = exp6_get_u64(payload + EXP6_FILE_OFF_OFFSET);
    dlen = exp6_get_u32(payload + EXP6_FILE_OFF_DATALEN);

    if (tid != c->up_tid) {
        return exp6_reply_err(c, "BAD_TRANSFER", "transfer_id 不匹配");
    }
    if (dlen != plen - EXP6_FILE_HDR_LEN) {
        return exp6_reply_err(c, "BAD_REQUEST", "data_length 与载荷长度不符");
    }
    if (dlen > EXP6_FILE_MAX_DATA) {
        return exp6_reply_err(c, "BAD_REQUEST", "单块超过 32768 字节");
    }
    if (off != c->up_got_size) {
        return exp6_reply_err(c, "BAD_OFFSET", "偏移不连续（不支持断点续传）");
    }
    if (c->up_got_size + (uint64_t)dlen > c->up_expect_size) {
        return exp6_reply_err(c, "BAD_REQUEST", "写入超过声明的大小");
    }

    data = payload + EXP6_FILE_HDR_LEN;
    if (dlen > 0 && exp6_write_all(c->up_fd, data, dlen) != 0) {
        log_event("连接 #%d 写临时文件失败: %s", c->cid, strerror(errno));
        return exp6_reply_err(c, "IO_ERROR", "写临时文件失败");
    }
    c->up_got_size += (uint64_t)dlen;
    return 0;      /* 数据帧不逐帧应答，避免把吞吐量砍半 */
}

static int cmd_upload_finish(struct conn_ctx *c, char **tok, int ntok)
{
    struct file_meta rec;
    struct stat st;
    char got_sha[65];
    char target[PATH_MAX];
    char head[320];
    uint32_t tid;
    int rc;

    if (exp6_require_login(c) != 0) {
        return 0;
    }
    if (ntok != 2) {
        return exp6_reply_err(c, "BAD_REQUEST", "UPLOAD_FINISH 需要 transfer_id");
    }
    if (!c->up_active) {
        return exp6_reply_err(c, "BAD_REQUEST", "当前没有进行中的上传");
    }

    tid = (uint32_t)strtoul(tok[1], NULL, 10);
    if (tid != c->up_tid) {
        return exp6_reply_err(c, "BAD_TRANSFER", "transfer_id 不匹配");
    }

    if (fsync(c->up_fd) != 0) {
        log_event("连接 #%d fsync 临时文件失败: %s", c->cid, strerror(errno));
    }
    if (fstat(c->up_fd, &st) != 0) {
        upload_abort(c);
        return exp6_reply_err(c, "IO_ERROR", "无法读取临时文件状态");
    }
    close(c->up_fd);
    c->up_fd = -1;

    if ((uint64_t)st.st_size != c->up_expect_size) {
        char d[128];
        snprintf(d, sizeof d, "应为 %llu 字节，实收 %lld 字节",
                 (unsigned long long)c->up_expect_size, (long long)st.st_size);
        log_event("连接 #%d 上传 %s 大小不符：%s", c->cid, c->up_name, d);
        upload_abort(c);
        return exp6_reply_err(c, "SIZE_MISMATCH", d);
    }

    /* 摘要针对“已落盘的内容”重新计算，而不是复用客户端声明值 */
    if (exp6_sha256_file(c->up_tmp, got_sha) != 0) {
        upload_abort(c);
        return exp6_reply_err(c, "IO_ERROR", "无法计算临时文件摘要");
    }
    if (strcmp(got_sha, c->up_expect_sha) != 0) {
        log_event("连接 #%d 上传 %s 摘要不符：声明 %s 实算 %s",
                  c->cid, c->up_name, c->up_expect_sha, got_sha);
        upload_abort(c);
        return exp6_reply_err(c, "CHECKSUM_MISMATCH", "文件摘要与声明不一致");
    }

    /* 类型在提交时确定：临时文件已在磁盘上，读文件头即可 */
    rc = fm_add(c->up_name, c->up_expect_size, got_sha, c->user,
                fm_detect_mime(c->up_tmp, c->up_name), &rec);
    if (rc == -2) {
        upload_abort(c);
        return exp6_reply_err(c, "EXISTS", "同名文件已存在，不允许覆盖");
    }
    if (rc != 0) {
        upload_abort(c);
        return exp6_reply_err(c, "IO_ERROR", "登记元数据失败");
    }

    if (fm_path(rec.id, target, sizeof target) != 0) {
        upload_abort(c);
        (void)fm_delete(rec.name, c->user, 1, NULL);
        return exp6_reply_err(c, "IO_ERROR", "目标路径过长");
    }

    /* 同目录内 rename 是原子操作：要么旧文件在，要么新文件在，不会有半截 */
    if (rename(c->up_tmp, target) != 0) {
        log_event("连接 #%d 重命名失败 %s -> %s: %s",
                  c->cid, c->up_tmp, target, strerror(errno));
        upload_abort(c);
        (void)fm_delete(rec.name, c->user, 1, NULL);
        return exp6_reply_err(c, "IO_ERROR", "提交文件失败");
    }
    c->up_tmp[0] = '\0';
    c->up_active = 0;

    log_event("连接 #%d 用户 %s 上传完成 %s（id=%u，%llu 字节，sha256=%s）",
              c->cid, c->user, rec.name, (unsigned)rec.id,
              (unsigned long long)rec.size, got_sha);

    snprintf(head, sizeof head, "STORED\t%s\t%llu\t%s",
             rec.name, (unsigned long long)rec.size, got_sha);
    return exp6_reply_ok(c, head);
}

/* ---------------- 下载 ---------------- */

static int cmd_download(struct conn_ctx *c, char **tok, int ntok)
{
    struct file_meta m;
    unsigned char *buf;
    char path[PATH_MAX];
    char head[320];
    uint64_t off = 0;
    uint32_t tid;
    ssize_t n;
    int fd;

    if (exp6_require_login(c) != 0) {
        return 0;
    }
    if (ntok != 2) {
        return exp6_reply_err(c, "BAD_REQUEST", "DOWNLOAD 需要 1 个文件名");
    }
    if (fm_lookup(tok[1], &m) != 0) {
        return exp6_reply_err(c, "NO_SUCH_FILE", tok[1]);
    }
    if (fm_path(m.id, path, sizeof path) != 0) {
        return exp6_reply_err(c, "IO_ERROR", "路径过长");
    }

    fd = open(path, O_RDONLY);
    if (fd < 0) {
        log_event("连接 #%d 打开 %s 失败: %s", c->cid, path, strerror(errno));
        return exp6_reply_err(c, "IO_ERROR", "服务端无法读取该文件");
    }

    tid = next_tid();
    buf = (unsigned char *)malloc(EXP6_FILE_HDR_LEN + EXP6_FILE_MAX_DATA);
    if (buf == NULL) {
        close(fd);
        return exp6_reply_err(c, "IO_ERROR", "服务器内存不足");
    }

    /* 先把元信息告知客户端，客户端据此准备文件并校验 */
    snprintf(head, sizeof head, "%u\t%llu\t%s",
             (unsigned)tid, (unsigned long long)m.size, m.sha256);
    if (exp6_reply_ok(c, head) != EXP6_OK) {
        free(buf);
        close(fd);
        return EXP6_ERR_IO;
    }

    while ((n = read(fd, buf + EXP6_FILE_HDR_LEN, EXP6_FILE_MAX_DATA)) > 0) {
        int rc;
        exp6_put_u32(buf + EXP6_FILE_OFF_TID,      tid);
        exp6_put_u64(buf + EXP6_FILE_OFF_OFFSET,   off);
        exp6_put_u32(buf + EXP6_FILE_OFF_DATALEN,  (uint32_t)n);
        rc = exp6_send_frame(c->fd, EXP6_PKT_FILE_DATA, buf,
                             (uint32_t)(EXP6_FILE_HDR_LEN + (uint32_t)n));
        if (rc != EXP6_OK) {
            free(buf);
            close(fd);
            return rc;
        }
        off += (uint64_t)n;
    }

    free(buf);
    close(fd);

    if (off != m.size) {
        log_event("连接 #%d 下载 %s 时文件长度变化（元数据 %llu，实发 %llu）",
                  c->cid, m.name,
                  (unsigned long long)m.size, (unsigned long long)off);
        return exp6_reply_err(c, "IO_ERROR", "文件在传输过程中被改动");
    }

    c->down_tid = tid;
    log_event("连接 #%d 用户 %s 下载 %s（id=%u，%llu 字节）",
              c->cid, c->user, m.name, (unsigned)m.id, (unsigned long long)m.size);

    snprintf(head, sizeof head, "TRANSFER_END\t%u", (unsigned)tid);
    return exp6_reply_ok(c, head);
}

static int cmd_download_finish(struct conn_ctx *c, char **tok, int ntok)
{
    uint32_t tid;

    if (exp6_require_login(c) != 0) {
        return 0;
    }
    if (ntok != 2) {
        return exp6_reply_err(c, "BAD_REQUEST", "DOWNLOAD_FINISH 需要 transfer_id");
    }
    tid = (uint32_t)strtoul(tok[1], NULL, 10);
    if (tid != c->down_tid) {
        return exp6_reply_err(c, "BAD_TRANSFER", "transfer_id 不匹配");
    }
    c->down_tid = 0;
    return exp6_reply_ok(c, "BYE");
}

/* ---------------- 校验 ---------------- */

static int cmd_verify(struct conn_ctx *c, char **tok, int ntok)
{
    struct file_meta m;
    char got[65];
    char path[PATH_MAX];
    char head[EXP6_NAME_MAX + 96];

    if (exp6_require_login(c) != 0) {
        return 0;
    }
    if (ntok != 2) {
        return exp6_reply_err(c, "BAD_REQUEST", "VERIFY 需要 1 个文件名");
    }
    if (fm_lookup(tok[1], &m) != 0) {
        return exp6_reply_err(c, "NO_SUCH_FILE", tok[1]);
    }
    if (fm_path(m.id, path, sizeof path) != 0) {
        return exp6_reply_err(c, "IO_ERROR", "路径过长");
    }
    if (exp6_sha256_file(path, got) != 0) {
        return exp6_reply_err(c, "IO_ERROR", "无法读取文件");
    }

    snprintf(head, sizeof head, "%s\t%s\t%s",
             (strcmp(got, m.sha256) == 0) ? "MATCH" : "MISMATCH", m.name, got);
    log_event("连接 #%d 用户 %s 校验 %s：%s",
              c->cid, c->user, m.name,
              (strcmp(got, m.sha256) == 0) ? "一致" : "不一致");
    return exp6_reply_ok(c, head);
}

const struct cmd_entry exp6_transfer_cmds[] = {
    { "UPLOAD",          cmd_upload          },
    { "UPLOAD_FINISH",   cmd_upload_finish   },
    { "DOWNLOAD",        cmd_download        },
    { "DOWNLOAD_FINISH", cmd_download_finish },
    { "VERIFY",          cmd_verify          },
    { NULL,              NULL                }
};
