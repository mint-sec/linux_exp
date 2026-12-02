#ifndef EXP6_CLIENT_PROTOCOL_H
#define EXP6_CLIENT_PROTOCOL_H

/* ============================================================
 * client/protocol.h —— 客户端侧帧收发接口
 *
 * 只做“字节流 <-> 帧”的搬运，不懂登录、不懂文件。
 * 所有函数返回 EXP6_OK(0) 或负数错误码（见 common.h）。
 *
 * 重要约定：除 EXP6_ERR_IO / EXP6_ERR_TIMEOUT / EXP6_ERR_PEER_CLOSED
 * 之外，其余错误（BAD_MAGIC / BAD_LENGTH / BAD_TYPE）都意味着
 * 字节流位置已经对不上，**连接不可再用，调用方必须关闭它**。
 * ============================================================ */

#include <stdint.h>
#include <stddef.h>
#include "protocol_defs.h"

/* 发满 len 字节。处理部分发送与 EINTR；对端断开时返回 EXP6_ERR_IO。 */
int exp6_send_all(int fd, const void *buf, size_t len);

/* 收满 len 字节。处理部分接收与 EINTR；对端关闭返回 EXP6_ERR_PEER_CLOSED。 */
int exp6_recv_all(int fd, void *buf, size_t len);

/* 发一整帧（帧头 + 载荷）。len 不得超过 EXP6_MAX_PAYLOAD。 */
int exp6_send_frame(int fd, uint16_t type, const void *payload, uint32_t len);

/* 收一整帧。payload 容量 cap，实际长度写回 out_len。
 * 若 len > cap 返回 EXP6_ERR_BAD_LENGTH（此时载荷未消费，流已错位）。 */
int exp6_recv_frame(int fd, uint16_t *type, void *payload, uint32_t cap, uint32_t *out_len);

/* 显式序列化 / 反序列化帧头，总是写满 EXP6_HDR_LEN 字节。 */
size_t exp6_frame_hdr_encode(unsigned char out[EXP6_HDR_LEN],
                             uint32_t magic, uint16_t type, uint32_t len);
int exp6_frame_hdr_decode(const unsigned char in[EXP6_HDR_LEN],
                          uint32_t *magic, uint16_t *type, uint32_t *len);

#endif /* EXP6_CLIENT_PROTOCOL_H */
