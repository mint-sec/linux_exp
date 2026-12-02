#ifndef EXP6_PROTOCOL_DEFS_H
#define EXP6_PROTOCOL_DEFS_H

/* ============================================================
 * protocol_defs.h —— 服务端与客户端唯一的“线上格式契约”
 *
 * 这里只放“两端必须完全一致”的东西：常量、类型、字段偏移。
 * 一旦这里改了，两端必须同时重新编译，否则协议不兼容。
 *
 * 设计要点：帧头是“定长 10 字节的字节序列”，不是 C 结构体。
 * 原因见文件末尾的 _Static_assert。
 * ============================================================ */

#include <stdint.h>
#include <stddef.h>

/* ---------- 帧头常量 ---------- */
#define EXP6_PROTO_MAGIC     0x4E465431u   /* 'N' 'F' 'T' '1' */
#define EXP6_HDR_LEN         10u           /* 帧头定长：4 + 2 + 4 */
#define EXP6_MAX_PAYLOAD     65536u        /* 单帧载荷上限，含控制与文件数据 */

/* 帧头三个字段在 10 字节缓冲中的偏移（显式序列化时用） */
#define EXP6_HDR_OFF_MAGIC   0u
#define EXP6_HDR_OFF_TYPE    4u
#define EXP6_HDR_OFF_LENGTH  6u

/* ---------- Type ---------- */
#define EXP6_PKT_CONTROL_REQ   1u
#define EXP6_PKT_CONTROL_RESP  2u
#define EXP6_PKT_FILE_DATA     3u
#define EXP6_PKT_ERROR         4u

#define EXP6_PKT_TYPE_MIN      1u
#define EXP6_PKT_TYPE_MAX      4u

/* ---------- FILE_DATA 载荷内部布局 ----------
 * transfer_id(4) + offset(8) + data_length(4) + binary_data
 * 大文件按块切开，每块一个 FILE_DATA 帧，offset 是块在文件中的字节位置。
 */
#define EXP6_FILE_HDR_LEN      16u         /* 4 + 8 + 4 */
#define EXP6_FILE_OFF_TID      0u
#define EXP6_FILE_OFF_OFFSET   4u
#define EXP6_FILE_OFF_DATALEN  12u
#define EXP6_FILE_MAX_DATA     32768u     /* 单块最大字节数 */

/* 文件类型（MIME）字段最大长度 */
#define EXP6_MIME_MAX          63u

/* 文件名字段的最大长度（两端共同遵守） */
#define EXP6_NAME_MAX          200u

/* 单文件大小上限：超过此值的上传在开始前就被拒绝，
 * 防止一个客户端声明 10TB 就把磁盘占满。 */
#define EXP6_MAX_FILE_SIZE  (4ULL * 1024ULL * 1024ULL * 1024ULL)

/* 单次 send/recv 的套接字超时（秒），两端一致。
 * 配合下面的心跳使用：客户端每 20 秒发一次 KEEPALIVE，
 * 服务端 60 秒收不到任何帧就断开并释放会话。
 * 这样客户端被强杀后，账号最多占用 60 秒（原来是 300 秒）。 */
#define EXP6_IO_TIMEOUT_S      60

/* 客户端心跳间隔（秒）。必须明显小于 EXP6_IO_TIMEOUT_S */
#define EXP6_KEEPALIVE_S       20

/* 控制消息的字段分隔符（UTF-8 制表符） */
#define EXP6_FIELD_SEP         '\t'

/* ============================================================
 * 编译期契约检查
 * 这些断言在编译时求值。数字对不上就编译失败，
 * 而不是等到运行时才发现两端布局不一致。
 * ============================================================ */

_Static_assert(EXP6_HDR_LEN == 10u,
               "帧头必须是 10 字节");
_Static_assert(EXP6_HDR_OFF_TYPE + 2u == EXP6_HDR_OFF_LENGTH,
               "type 字段必须紧接在 magic 后面，中间不留空");
_Static_assert(EXP6_HDR_OFF_LENGTH + 4u == EXP6_HDR_LEN,
               "length 字段必须正好结束在帧头末尾");
_Static_assert(EXP6_FILE_HDR_LEN == 4u + 8u + 4u,
               "FILE_DATA 头必须是 4 + 8 + 4 = 16 字节");
_Static_assert(EXP6_FILE_HDR_LEN + EXP6_FILE_MAX_DATA <= EXP6_MAX_PAYLOAD,
               "一个满块的 FILE_DATA 帧不能超过单帧载荷上限");
_Static_assert(sizeof(uint16_t) == 2u && sizeof(uint32_t) == 4u && sizeof(uint64_t) == 8u,
               "整型宽度不符合协议假设（2/4/8 字节）");

/* ---------- 帧头的“内存表示” ----------
 * 注意：这个结构体只用于在代码里传值，绝不能直接 send() 它。
 * 下面这条断言就是证据。
 */
typedef struct {
    uint32_t magic;
    uint16_t type;
    uint32_t length;
} exp6_frame_hdr_t;

_Static_assert(sizeof(exp6_frame_hdr_t) == 12u,
               "结构体因对齐插入 2 字节填充洞，sizeof 是 12 而非 10 —— "
               "这正是禁止直接 send 结构体、必须显式序列化的原因");

#endif /* EXP6_PROTOCOL_DEFS_H */
