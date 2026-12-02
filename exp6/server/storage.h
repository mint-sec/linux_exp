#ifndef EXP6_STORAGE_H
#define EXP6_STORAGE_H

/* ============================================================
 * storage —— 持久化与摘要原语
 *
 * 服务端结构里没有独立的 crypto 模块，因此 SHA-256 与原子写
 * 这类“底层存储原语”统一收在这里：认证要算口令摘要，
 * 传输要算文件摘要，元数据要原子落盘。
 * ============================================================ */

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

/* 计算内存块的 SHA-256，输出 64 位小写十六进制 + '\0' */
int exp6_sha256_buf(const void *data, size_t len, char out_hex[65]);

/* 计算文件的 SHA-256（分块读，不整文件载入内存） */
int exp6_sha256_file(const char *path, char out_hex[65]);

/* 原子写：先写 <path>.tmp 并 fsync，再 rename 覆盖。
 * rename 在同一文件系统内是原子的，因此不会出现写了一半的元数据文件。 */
int exp6_atomic_write(const char *path, const void *data, size_t len);

/* 读一行，去掉行尾 \r\n；跳过空行与 # 注释行。
 * 返回 0 成功读到一行，-1 表示 EOF 或出错。 */
int exp6_read_line(FILE *fp, char *buf, size_t cap);

/* 写满 len 字节到文件描述符，处理部分写与 EINTR */
int exp6_write_all(int fd, const void *buf, size_t len);

#endif /* EXP6_STORAGE_H */
