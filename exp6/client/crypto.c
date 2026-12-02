#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <openssl/evp.h>

#include "crypto.h"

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

int cl_sha256_buf(const void *data, size_t len, char out_hex[65])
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

int cl_sha256_file(const char *path, char out_hex[65])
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
