#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <openssl/evp.h>

#include "storage.h"

/* ---------------- SHA-256（OpenSSL 3.0 EVP API） ----------------
 * 刻意不使用已被弃用的 SHA256_Init/Update/Final 组合。
 */

static void hex32(const unsigned char *md, char out_hex[65])
{
    static const char d[] = "0123456789abcdef";
    int i;

    for (i = 0; i < 32; i++) {
        out_hex[2 * i]     = d[(md[i] >> 4) & 0x0F];
        out_hex[2 * i + 1] = d[md[i] & 0x0F];
    }
    out_hex[64] = '\0';
}

int exp6_sha256_buf(const void *data, size_t len, char out_hex[65])
{
    EVP_MD_CTX *ctx;
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int mdlen = 0;
    int ok;

    if (out_hex == NULL || (len > 0 && data == NULL)) {
        return -1;
    }

    ctx = EVP_MD_CTX_new();
    if (ctx == NULL) {
        return -1;
    }

    ok = (EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) == 1)
      && (EVP_DigestUpdate(ctx, data, len) == 1)
      && (EVP_DigestFinal_ex(ctx, md, &mdlen) == 1);

    EVP_MD_CTX_free(ctx);

    if (ok == 0 || mdlen != 32u) {
        return -1;
    }
    hex32(md, out_hex);
    return 0;
}

int exp6_sha256_file(const char *path, char out_hex[65])
{
    unsigned char buf[32768];
    EVP_MD_CTX *ctx;
    unsigned char md[EVP_MAX_MD_SIZE];
    unsigned int mdlen = 0;
    ssize_t n;
    int fd;
    int ok = 1;

    if (path == NULL || out_hex == NULL) {
        return -1;
    }

    fd = open(path, O_RDONLY);
    if (fd < 0) {
        return -1;
    }

    ctx = EVP_MD_CTX_new();
    if (ctx == NULL) {
        close(fd);
        return -1;
    }
    if (EVP_DigestInit_ex(ctx, EVP_sha256(), NULL) != 1) {
        ok = 0;
    }

    while (ok == 1) {
        n = read(fd, buf, sizeof buf);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            ok = 0;
            break;
        }
        if (n == 0) {
            break;
        }
        if (EVP_DigestUpdate(ctx, buf, (size_t)n) != 1) {
            ok = 0;
        }
    }

    if (ok == 1 && EVP_DigestFinal_ex(ctx, md, &mdlen) != 1) {
        ok = 0;
    }
    EVP_MD_CTX_free(ctx);
    close(fd);

    if (ok == 0 || mdlen != 32u) {
        return -1;
    }
    hex32(md, out_hex);
    return 0;
}

/* ---------------- 原子写 ---------------- */

int exp6_write_all(int fd, const void *buf, size_t len)
{
    const unsigned char *p = (const unsigned char *)buf;
    size_t off = 0;

    if (len > 0 && buf == NULL) {
        return -1;
    }
    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

int exp6_atomic_write(const char *path, const void *data, size_t len)
{
    char tmp[PATH_MAX];
    int fd;
    int rc;

    if (path == NULL) {
        return -1;
    }
    if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp) {
        return -1;
    }

    fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        return -1;
    }

    rc = exp6_write_all(fd, data, len);
    if (rc == 0 && fsync(fd) != 0) {
        rc = -1;
    }
    if (close(fd) != 0) {
        rc = -1;
    }
    if (rc != 0) {
        (void)unlink(tmp);
        return -1;
    }
    if (rename(tmp, path) != 0) {
        (void)unlink(tmp);
        return -1;
    }
    return 0;
}

/* ---------------- 行读取 ---------------- */

int exp6_read_line(FILE *fp, char *buf, size_t cap)
{
    char *p;
    size_t n;

    if (fp == NULL || buf == NULL || cap < 2) {
        return -1;
    }

    for (;;) {
        if (fgets(buf, (int)cap, fp) == NULL) {
            return -1;
        }
        n = strlen(buf);
        while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r')) {
            buf[--n] = '\0';
        }
        p = buf;
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == '\0' || *p == '#') {
            continue;                 /* 空行与注释行跳过 */
        }
        if (p != buf) {
            memmove(buf, p, strlen(p) + 1);
        }
        return 0;
    }
}
