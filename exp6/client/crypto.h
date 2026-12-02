#ifndef EXP6_CLIENT_CRYPTO_H
#define EXP6_CLIENT_CRYPTO_H

#include <stdint.h>
#include <stddef.h>

/* 客户端侧 SHA-256：上传前算摘要，下载后复核内容 */
int cl_sha256_buf(const void *data, size_t len, char out_hex[65]);
int cl_sha256_file(const char *path, char out_hex[65]);

#endif /* EXP6_CLIENT_CRYPTO_H */
