#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "common.h"
#include "protocol.h"
#include "client.h"
#include "transfer.h"
#include "crypto.h"

static void t_say(struct client *c, const char *fmt, ...)
{
    va_list ap;

    if (c->bridge) {
        return;
    }
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    fflush(stdout);
}

static void t_err(struct client *c, const char *code, const char *msg)
{
    if (c->bridge) {
        cl_out(c, "ERR\t%s\t%s", code, (msg == NULL) ? "" : msg);
    } else {
        printf("失败 [%s] %s\n", code, (msg == NULL) ? "" : msg);
        fflush(stdout);
    }
}

/* 服务端 ERR 载荷透传 */
static void t_server_err(struct client *c, const char *resp)
{
    if (c->bridge) {
        cl_out(c, "%s", resp);
        return;
    }
    printf("%s\n", resp);
    fflush(stdout);
}

static void t_progress(struct client *c, int *last, uint64_t done, uint64_t total)
{
    int pct = (total > 0) ? (int)(done * 100u / total) : 100;

    if (pct == *last) {
        return;
    }
    *last = pct;

    if (c->bridge) {
        cl_out(c, "PROGRESS\t%llu\t%llu", (unsigned long long)done,
               (unsigned long long)total);
    } else {
        printf("\r  %3d%%  %llu/%llu 字节", pct,
               (unsigned long long)done, (unsigned long long)total);
        fflush(stdout);
    }
}

/* ---------------- 上传 ---------------- */

int cl_upload(struct client *c, const char *local, const char *remote)
{
    struct stat st;
    char cmd[EXP6_NAME_MAX + 256];
    char resp[512];
    char sha[65];
    unsigned char *buf;
    uint64_t total;
    uint64_t done = 0;
    uint32_t tid;
    uint16_t type;
    int last = -1;
    int fd;
    int rc = 0;

    if (stat(local, &st) != 0) {
        t_err(c, "LOCAL_IO", strerror(errno));
        return -1;
    }
    if (!S_ISREG(st.st_mode)) {
        t_err(c, "LOCAL_IO", "不是普通文件");
        return -1;
    }
    total = (uint64_t)st.st_size;

    fd = open(local, O_RDONLY);
    if (fd < 0) {
        t_err(c, "LOCAL_IO", strerror(errno));
        return -1;
    }
    if (cl_sha256_file(local, sha) != 0) {
        close(fd);
        t_err(c, "LOCAL_IO", "无法计算本地文件摘要");
        return -1;
    }

    snprintf(cmd, sizeof cmd, "UPLOAD\t%s\t%llu\t%s",
             remote, (unsigned long long)total, sha);

    if (cl_call(c, cmd, &type, resp, sizeof resp) != EXP6_OK) {
        close(fd);
        t_err(c, "NETWORK", "发送 UPLOAD 请求失败");
        return -1;
    }
    if (type != EXP6_PKT_CONTROL_RESP || strncmp(resp, "OK\t", 3) != 0) {
        close(fd);
        t_server_err(c, resp);
        return -1;
    }
    tid = (uint32_t)strtoul(resp + 3, NULL, 10);

    buf = (unsigned char *)malloc(EXP6_FILE_HDR_LEN + EXP6_FILE_MAX_DATA);
    if (buf == NULL) {
        close(fd);
        t_err(c, "LOCAL_IO", "内存不足");
        return -1;
    }

    t_say(c, "开始上传 %s -> %s（%llu 字节）", local, remote,
          (unsigned long long)total);

    while (rc == 0) {
        ssize_t n = read(fd, buf + EXP6_FILE_HDR_LEN, EXP6_FILE_MAX_DATA);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            t_err(c, "LOCAL_IO", strerror(errno));
            rc = -1;
            break;
        }
        if (n == 0) {
            break;
        }

        exp6_put_u32(buf + EXP6_FILE_OFF_TID,     tid);
        exp6_put_u64(buf + EXP6_FILE_OFF_OFFSET,  done);
        exp6_put_u32(buf + EXP6_FILE_OFF_DATALEN, (uint32_t)n);

        /* 文件内容原样作为二进制字节发出，全程不经过任何字符串函数 */
        if (exp6_send_frame(c->fd, EXP6_PKT_FILE_DATA, buf,
                            (uint32_t)(EXP6_FILE_HDR_LEN + n)) != EXP6_OK) {
            t_err(c, "NETWORK", "发送文件数据失败");
            rc = -1;
            break;
        }
        done += (uint64_t)n;
        t_progress(c, &last, done, total);
    }
    free(buf);
    close(fd);

    if (rc != 0) {
        return -1;
    }
    if (done != total) {
        t_err(c, "LOCAL_IO", "本地文件在读取过程中被改动");
        return -1;
    }
    if (!c->bridge) {
        putchar('\n');
    }

    snprintf(cmd, sizeof cmd, "UPLOAD_FINISH\t%u", (unsigned)tid);
    if (cl_call(c, cmd, &type, resp, sizeof resp) != EXP6_OK) {
        t_err(c, "NETWORK", "发送 UPLOAD_FINISH 失败");
        return -1;
    }
    if (type != EXP6_PKT_CONTROL_RESP || strncmp(resp, "OK\t", 3) != 0) {
        t_server_err(c, resp);
        return -1;
    }

    if (c->bridge) {
        cl_out(c, "%s", resp);
    } else {
        t_say(c, "上传成功：%s", resp);
    }
    return 0;
}

/* ---------------- 下载 ---------------- */

int cl_download(struct client *c, const char *remote, const char *local)
{
    char cmd[EXP6_NAME_MAX + 32];
    char resp[512];
    char tmp[PATH_MAX];
    char expect[65];
    char got[65];
    unsigned char *buf;
    uint64_t total = 0;
    uint64_t done = 0;
    uint32_t tid = 0;
    uint32_t plen = 0;
    uint16_t type;
    FILE *fp;
    int last = -1;
    int ended = 0;
    int rc = 0;

    snprintf(cmd, sizeof cmd, "DOWNLOAD\t%s", remote);
    if (cl_call(c, cmd, &type, resp, sizeof resp) != EXP6_OK) {
        t_err(c, "NETWORK", "发送 DOWNLOAD 请求失败");
        return -1;
    }
    if (type != EXP6_PKT_CONTROL_RESP || strncmp(resp, "OK\t", 3) != 0) {
        t_server_err(c, resp);
        return -1;
    }
    if (sscanf(resp + 3, "%u\t%llu\t%64s", &tid, (unsigned long long *)&total, expect) != 3) {
        t_err(c, "PROTOCOL", "DOWNLOAD 应答格式异常");
        return -1;
    }

    if (snprintf(tmp, sizeof tmp, "%s.part", local) >= (int)sizeof tmp) {
        t_err(c, "LOCAL_IO", "本地路径过长");
        return -1;
    }
    fp = fopen(tmp, "wb");
    if (fp == NULL) {
        t_err(c, "LOCAL_IO", strerror(errno));
        return -1;
    }

    buf = (unsigned char *)malloc(EXP6_FILE_HDR_LEN + EXP6_FILE_MAX_DATA);
    if (buf == NULL) {
        fclose(fp);
        (void)unlink(tmp);
        t_err(c, "LOCAL_IO", "内存不足");
        return -1;
    }

    t_say(c, "开始下载 %s -> %s（%llu 字节）", remote, local,
          (unsigned long long)total);

    for (;;) {
        rc = exp6_recv_frame(c->fd, &type, buf,
                             EXP6_FILE_HDR_LEN + EXP6_FILE_MAX_DATA, &plen);
        if (rc != EXP6_OK) {
            t_err(c, "NETWORK", exp6_strerror(rc));
            break;
        }
        if (type == EXP6_PKT_FILE_DATA) {
            uint32_t gt = exp6_get_u32(buf + EXP6_FILE_OFF_TID);
            uint64_t go = exp6_get_u64(buf + EXP6_FILE_OFF_OFFSET);
            uint32_t dl = exp6_get_u32(buf + EXP6_FILE_OFF_DATALEN);

            if (gt != tid || go != done || dl != plen - EXP6_FILE_HDR_LEN) {
                t_err(c, "PROTOCOL", "数据帧 tid/offset/length 不一致");
                rc = -1;
                break;
            }
            /* 二进制原样落盘，不经过任何字符串处理 */
            if (dl > 0 && fwrite(buf + EXP6_FILE_HDR_LEN, 1, dl, fp) != dl) {
                t_err(c, "LOCAL_IO", "写本地文件失败");
                rc = -1;
                break;
            }
            done += (uint64_t)dl;
            t_progress(c, &last, done, total);
            continue;
        }
        /* 非数据帧：应是 OK\tTRANSFER_END\t<tid> 或 ERROR */
        buf[plen] = '\0';
        if (type == EXP6_PKT_CONTROL_RESP && strncmp((char *)buf, "OK\tTRANSFER_END", 15) == 0) {
            ended = 1;
            rc = 0;
        } else {
            t_server_err(c, (char *)buf);
            rc = -1;
        }
        break;
    }

    free(buf);
    if (fclose(fp) != 0 && rc == 0) {
        t_err(c, "LOCAL_IO", "关闭本地文件失败");
        rc = -1;
    }
    if (!c->bridge) {
        putchar('\n');
    }

    if (rc != 0 || !ended) {
        (void)unlink(tmp);
        return -1;
    }

    /* 三重复核：字节数、本地重算摘要、与服务端声明摘要比对 */
    if (done != total) {
        (void)unlink(tmp);
        t_err(c, "SIZE_MISMATCH", "收到的字节数与服务端声明不一致");
        return -1;
    }
    if (cl_sha256_file(tmp, got) != 0) {
        (void)unlink(tmp);
        t_err(c, "LOCAL_IO", "无法计算下载文件摘要");
        return -1;
    }
    if (strcmp(got, expect) != 0) {
        (void)unlink(tmp);
        t_err(c, "CHECKSUM_MISMATCH", "下载内容 SHA-256 与服务端不一致");
        return -1;
    }
    if (rename(tmp, local) != 0) {
        (void)unlink(tmp);
        t_err(c, "LOCAL_IO", strerror(errno));
        return -1;
    }

    snprintf(cmd, sizeof cmd, "DOWNLOAD_FINISH\t%u", (unsigned)tid);
    (void)cl_call(c, cmd, &type, resp, sizeof resp);

    if (c->bridge) {
        cl_out(c, "OK\tDOWNLOAD\t%s\t%llu\t%s",
               remote, (unsigned long long)total, got);
    } else {
        t_say(c, "下载完成并校验通过：%s（%llu 字节，sha256=%.16s…）",
              local, (unsigned long long)total, got);
    }
    return 0;
}
