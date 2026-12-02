#ifndef EXP6_COMMON_H
#define EXP6_COMMON_H

/* ============================================================
 * common.h —— 返回码、日志、大端读写工具
 *
 * 全部用 static inline 放在头文件里：common/ 目录按任务书
 * 结构不放 .c 文件，所以这些只能内联。
 * static inline 未使用时 GCC 不会告警（static 非 inline 会）。
 * ============================================================ */

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <errno.h>
#include <arpa/inet.h>

/* ---------- 返回码：0 成功，负数为错误 ---------- */
enum {
    EXP6_OK             =  0,
    EXP6_ERR_PARAM      = -1,   /* 调用方参数非法 */
    EXP6_ERR_IO         = -2,   /* 系统调用失败，详情看 errno */
    EXP6_ERR_PEER_CLOSED = -3,  /* 对端正常关闭连接（recv 返回 0） */
    EXP6_ERR_TIMEOUT    = -4,   /* 超时或非阻塞下无数据（EAGAIN/EWOULDBLOCK） */
    EXP6_ERR_BAD_MAGIC  = -5,   /* 帧头 Magic 不对 */
    EXP6_ERR_BAD_LENGTH = -6,   /* 长度字段非法或超出缓冲/协议上限 */
    EXP6_ERR_BAD_TYPE   = -7    /* Type 不在 1..4 范围内 */
};

static inline const char *exp6_strerror(int code)
{
    switch (code) {
    case EXP6_OK:              return "成功";
    case EXP6_ERR_PARAM:       return "参数非法";
    case EXP6_ERR_IO:          return "IO 错误";
    case EXP6_ERR_PEER_CLOSED: return "对端关闭连接";
    case EXP6_ERR_TIMEOUT:     return "超时";
    case EXP6_ERR_BAD_MAGIC:   return "非法 Magic";
    case EXP6_ERR_BAD_LENGTH:  return "非法 Length";
    case EXP6_ERR_BAD_TYPE:    return "非法 Type";
    default:                   return "未知错误";
    }
}

/* ---------- 日志 ---------- */
static inline void exp6_log(const char *fmt, ...)
{
    va_list ap;
    fputs("[exp6] ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

/* 带 errno 的失败日志。先把 errno 存下来，避免中途被覆盖。 */
static inline void exp6_log_errno(const char *what)
{
    int saved = errno;
    fprintf(stderr, "[exp6] %s: %s\n", what, strerror(saved));
}

/* ---------- 二进制转十六进制（调试用） ---------- */
static inline const char *exp6_hex(const uint8_t *in, size_t n, char *out)
{
    static const char d[] = "0123456789abcdef";
    size_t i;
    for (i = 0; i < n; i++) {
        out[2 * i]     = d[(in[i] >> 4) & 0x0F];
        out[2 * i + 1] = d[in[i] & 0x0F];
    }
    out[2 * n] = '\0';
    return out;
}

/* ============================================================
 * 大端（网络字节序）读写
 *
 * 为什么不直接 *(uint32_t*)p = htonl(v)？
 *   1. p 可能未对齐，部分架构会崩；
 *   2. 违反 C 的严格别名规则，开启优化可能被编译器改写。
 * 所以统一 memcpy 到局部变量再交换，编译器会优化成单条指令。
 * ============================================================ */

static inline void exp6_put_u16(unsigned char *p, uint16_t v)
{
    uint16_t x = htons(v);
    memcpy(p, &x, 2);
}

static inline void exp6_put_u32(unsigned char *p, uint32_t v)
{
    uint32_t x = htonl(v);
    memcpy(p, &x, 4);
}

static inline void exp6_put_u64(unsigned char *p, uint64_t v)
{
    /* 标准库没有 htonll，手动按大端写 8 字节 */
    int i;
    for (i = 7; i >= 0; i--) {
        p[i] = (unsigned char)(v & 0xFFu);
        v >>= 8;
    }
}

static inline uint16_t exp6_get_u16(const unsigned char *p)
{
    uint16_t x;
    memcpy(&x, p, 2);
    return ntohs(x);
}

static inline uint32_t exp6_get_u32(const unsigned char *p)
{
    uint32_t x;
    memcpy(&x, p, 4);
    return ntohl(x);
}

static inline uint64_t exp6_get_u64(const unsigned char *p)
{
    uint64_t v = 0;
    int i;
    for (i = 0; i < 8; i++) {
        v = (v << 8) | (uint64_t)p[i];
    }
    return v;
}

#endif /* EXP6_COMMON_H */
