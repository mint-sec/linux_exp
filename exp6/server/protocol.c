#include <errno.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <unistd.h>

#include "common.h"
#include "protocol.h"

/* ============================================================
 * 帧头：显式序列化，绝不对结构体整体 send
 *
 * 线上 10 字节布局（大端）：
 *   偏移 0..3   magic   uint32  0x4E465431
 *   偏移 4..5   type    uint16
 *   偏移 6..9   length  uint32
 * ============================================================ */

size_t exp6_frame_hdr_encode(unsigned char out[EXP6_HDR_LEN],
                             uint32_t magic, uint16_t type, uint32_t len)
{
    exp6_put_u32(out + EXP6_HDR_OFF_MAGIC,  magic);
    exp6_put_u16(out + EXP6_HDR_OFF_TYPE,   type);
    exp6_put_u32(out + EXP6_HDR_OFF_LENGTH, len);
    return EXP6_HDR_LEN;
}

int exp6_frame_hdr_decode(const unsigned char in[EXP6_HDR_LEN],
                          uint32_t *magic, uint16_t *type, uint32_t *len)
{
    if (in == NULL || magic == NULL || type == NULL || len == NULL) {
        return EXP6_ERR_PARAM;
    }
    *magic = exp6_get_u32(in + EXP6_HDR_OFF_MAGIC);
    *type  = exp6_get_u16(in + EXP6_HDR_OFF_TYPE);
    *len   = exp6_get_u32(in + EXP6_HDR_OFF_LENGTH);
    return EXP6_OK;
}

/* ============================================================
 * 字节流层：send_all / recv_all
 *
 * TCP 是字节流，没有消息边界。send 可能只发出了一部分，
 * recv 可能只收回了一部分。这两个函数就是把这层不确定性吃掉。
 * ============================================================ */

int exp6_send_all(int fd, const void *buf, size_t len)
{
    const unsigned char *p = (const unsigned char *)buf;
    size_t off = 0;

    if (len > 0 && buf == NULL) {
        return EXP6_ERR_PARAM;
    }

    while (off < len) {
        /* MSG_NOSIGNAL：对端已关闭时返回 EPIPE 而不是收到 SIGPIPE 被杀。
         * 服务端是被多线程共用的进程，绝不能因为一个客户端断开就整个退出。 */
        ssize_t n = send(fd, p + off, len - off, MSG_NOSIGNAL);

        if (n < 0) {
            if (errno == EINTR) {
                continue;                       /* 被信号打断，重试 */
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return EXP6_ERR_TIMEOUT;        /* 设了发送超时且已到时 */
            }
            return EXP6_ERR_IO;
        }
        if (n == 0) {
            return EXP6_ERR_IO;                 /* 理论上不会发生 */
        }
        off += (size_t)n;
    }
    return EXP6_OK;
}

int exp6_recv_all(int fd, void *buf, size_t len)
{
    unsigned char *p = (unsigned char *)buf;
    size_t off = 0;

    if (len > 0 && buf == NULL) {
        return EXP6_ERR_PARAM;
    }

    while (off < len) {
        ssize_t n = recv(fd, p + off, len - off, 0);

        if (n < 0) {
            if (errno == EINTR) {
                continue;                       /* 被信号打断，重试 */
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return EXP6_ERR_TIMEOUT;        /* SO_RCVTIMEO 到时 */
            }
            return EXP6_ERR_IO;
        }
        if (n == 0) {
            return EXP6_ERR_PEER_CLOSED;        /* 对端有序关闭 */
        }
        off += (size_t)n;
    }
    return EXP6_OK;
}

/* ============================================================
 * 帧层：send_frame / recv_frame
 * ============================================================ */

int exp6_send_frame(int fd, uint16_t type, const void *payload, uint32_t len)
{
    unsigned char hdr[EXP6_HDR_LEN];
    int rc;

    if (type < EXP6_PKT_TYPE_MIN || type > EXP6_PKT_TYPE_MAX) {
        return EXP6_ERR_BAD_TYPE;
    }
    if (len > EXP6_MAX_PAYLOAD) {
        return EXP6_ERR_BAD_LENGTH;
    }
    if (len > 0 && payload == NULL) {
        return EXP6_ERR_PARAM;
    }

    exp6_frame_hdr_encode(hdr, EXP6_PROTO_MAGIC, type, len);

    /* 帧头与载荷分两次发送。接收端靠 recv_all 的循环自己拼起来，
     * 所以这里不需要一次性拼成一个大缓冲。 */
    rc = exp6_send_all(fd, hdr, EXP6_HDR_LEN);
    if (rc != EXP6_OK) {
        return rc;
    }
    if (len > 0) {
        rc = exp6_send_all(fd, payload, len);
        if (rc != EXP6_OK) {
            return rc;
        }
    }
    return EXP6_OK;
}

int exp6_recv_frame(int fd, uint16_t *type, void *payload, uint32_t cap, uint32_t *out_len)
{
    unsigned char hdr[EXP6_HDR_LEN];
    uint32_t magic = 0, len = 0;
    uint16_t t = 0;
    int rc;

    if (type == NULL || out_len == NULL) {
        return EXP6_ERR_PARAM;
    }
    if (payload == NULL && cap != 0) {
        return EXP6_ERR_PARAM;
    }

    /* 第一步：先收满固定 10 字节帧头 */
    rc = exp6_recv_all(fd, hdr, EXP6_HDR_LEN);
    if (rc != EXP6_OK) {
        return rc;
    }

    /* 第二步：解析并校验，全部通过才去收载荷 */
    rc = exp6_frame_hdr_decode(hdr, &magic, &t, &len);
    if (rc != EXP6_OK) {
        return rc;
    }
    if (magic != EXP6_PROTO_MAGIC) {
        return EXP6_ERR_BAD_MAGIC;
    }
    if (t < EXP6_PKT_TYPE_MIN || t > EXP6_PKT_TYPE_MAX) {
        return EXP6_ERR_BAD_TYPE;
    }
    if (len > EXP6_MAX_PAYLOAD) {
        return EXP6_ERR_BAD_LENGTH;
    }
    if (len > cap) {
        return EXP6_ERR_BAD_LENGTH;             /* 调用方缓冲装不下，拒绝接收 */
    }

    /* 第三步：收载荷 */
    if (len > 0) {
        rc = exp6_recv_all(fd, payload, len);
        if (rc != EXP6_OK) {
            return rc;
        }
    }

    *type = t;
    *out_len = len;
    return EXP6_OK;
}
