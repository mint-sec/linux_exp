/* ============================================================
 * tests/test_protocol.c —— 阶段一：协议层单元测试
 *
 * 传输介质用 socketpair(AF_UNIX, SOCK_STREAM)：
 *   - 它是真实的流式套接字，同样会出现半包与粘包；
 *   - 但不需要 TCP 端口和监听，协议错误不会与网络错误混淆。
 *
 * 同一份测试源代码编译两次：一次链接 server/protocol.c，
 * 一次链接 client/protocol.c，证明两套实现行为一致。
 * ============================================================ */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <signal.h>
#include <pthread.h>
#include <sys/types.h>
#include <sys/socket.h>

#include "common.h"
#include "protocol.h"

static int g_pass = 0;
static int g_fail = 0;

static void check(int cond, const char *what)
{
    if (cond) {
        g_pass++;
        printf("  [PASS] %s\n", what);
    } else {
        g_fail++;
        printf("  [FAIL] %s\n", what);
    }
}

static int make_pair(int sv[2])
{
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        exp6_log_errno("socketpair");
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------
 * T01 帧头序列化：必须是定长 10 字节的字节序列
 * ------------------------------------------------------------ */
static void t01_hdr(void)
{
    unsigned char buf[EXP6_HDR_LEN];
    /* 期望：4E 46 54 31 | 00 01 | 01 02 03 04 */
    static const unsigned char expect[10] = {
        0x4E, 0x46, 0x54, 0x31,
        0x00, 0x01,
        0x01, 0x02, 0x03, 0x04
    };
    uint32_t magic = 0, len = 0;
    uint16_t type = 0;
    size_t n;

    printf("\n[T01] 帧头显式序列化\n");

    n = exp6_frame_hdr_encode(buf, EXP6_PROTO_MAGIC, EXP6_PKT_CONTROL_REQ, 0x01020304u);
    check(n == EXP6_HDR_LEN, "encode 恰好写 10 字节");
    check(memcmp(buf, expect, sizeof expect) == 0, "字节序列为大端且字段偏移正确");

    /* 这一条是这个设计存在的理由：结构体直接 send 会多发 2 字节填充。 */
    check(sizeof(exp6_frame_hdr_t) == 12u,
          "结构体 sizeof 是 12（含 2 字节填充洞），故不能直接 send");

    check(exp6_frame_hdr_decode(buf, &magic, &type, &len) == EXP6_OK, "decode 返回成功");
    check(magic == EXP6_PROTO_MAGIC && type == EXP6_PKT_CONTROL_REQ && len == 0x01020304u,
          "decode 回读与写入一致");
}

/* ------------------------------------------------------------
 * T02 正常帧往返
 * ------------------------------------------------------------ */
static void t02_roundtrip(void)
{
    int sv[2];
    char payload[256];
    uint16_t type = 0;
    uint32_t got = 0;
    const char *msg = "LOGIN\tadmin\tadmin123";
    uint32_t len = (uint32_t)strlen(msg);
    int rc;

    printf("\n[T02] 正常帧往返\n");
    if (make_pair(sv) != 0) { check(0, "socketpair 建立失败"); return; }

    rc = exp6_send_frame(sv[0], EXP6_PKT_CONTROL_REQ, msg, len);
    check(rc == EXP6_OK, "send_frame 成功");

    rc = exp6_recv_frame(sv[1], &type, payload, (uint32_t)sizeof payload, &got);
    check(rc == EXP6_OK, "recv_frame 成功");
    check(type == EXP6_PKT_CONTROL_REQ, "Type 正确");
    check(got == len && memcmp(payload, msg, len) == 0, "载荷逐字节一致");

    close(sv[0]);
    close(sv[1]);
}

/* ------------------------------------------------------------
 * T03 半包：帧头拆成两次 write，载荷也拆成两次
 * ------------------------------------------------------------ */
static void t03_half_packet(void)
{
    int sv[2];
    unsigned char hdr[EXP6_HDR_LEN];
    char payload[64];
    uint16_t type = 0;
    uint32_t got = 0;
    ssize_t w;
    int rc;
    const char *body = "abcdefghijkl";   /* 12 字节 */

    printf("\n[T03] 半包：帧头拆 3+7，载荷拆 4+8\n");
    if (make_pair(sv) != 0) { check(0, "socketpair 建立失败"); return; }

    exp6_frame_hdr_encode(hdr, EXP6_PROTO_MAGIC, EXP6_PKT_CONTROL_RESP, 12);

    w = send(sv[0], hdr, 3, MSG_NOSIGNAL);          check(w == 3, "帧头前 3 字节发出");
    w = send(sv[0], hdr + 3, 7, MSG_NOSIGNAL);      check(w == 7, "帧头剩余 7 字节发出");
    w = send(sv[0], body, 4, MSG_NOSIGNAL);         check(w == 4, "载荷前 4 字节发出");
    w = send(sv[0], body + 4, 8, MSG_NOSIGNAL);     check(w == 8, "载荷剩余 8 字节发出");

    rc = exp6_recv_frame(sv[1], &type, payload, (uint32_t)sizeof payload, &got);
    check(rc == EXP6_OK, "recv_frame 跨 4 次 write 拼出整帧");
    check(got == 12 && memcmp(payload, body, 12) == 0, "载荷内容完整");

    close(sv[0]);
    close(sv[1]);
}

/* ------------------------------------------------------------
 * T04 粘包：两整帧一次 write 发出
 * ------------------------------------------------------------ */
static void t04_sticky(void)
{
    int sv[2];
    unsigned char buf[10 + 5 + 10 + 3];
    char payload[64];
    uint16_t type = 0;
    uint32_t got = 0;
    ssize_t w;
    int rc;

    printf("\n[T04] 粘包：一次 write 写两整帧\n");
    if (make_pair(sv) != 0) { check(0, "socketpair 建立失败"); return; }

    exp6_frame_hdr_encode(buf, EXP6_PROTO_MAGIC, EXP6_PKT_CONTROL_REQ, 5);
    memcpy(buf + 10, "AAAAA", 5);
    exp6_frame_hdr_encode(buf + 15, EXP6_PROTO_MAGIC, EXP6_PKT_CONTROL_RESP, 3);
    memcpy(buf + 25, "BBB", 3);

    w = send(sv[0], buf, sizeof buf, MSG_NOSIGNAL);
    check(w == (ssize_t)sizeof buf, "28 字节一次写出");

    rc = exp6_recv_frame(sv[1], &type, payload, (uint32_t)sizeof payload, &got);
    check(rc == EXP6_OK && type == EXP6_PKT_CONTROL_REQ
              && got == 5 && memcmp(payload, "AAAAA", 5) == 0,
          "第一帧：CONTROL_REQ + AAAAA");

    rc = exp6_recv_frame(sv[1], &type, payload, (uint32_t)sizeof payload, &got);
    check(rc == EXP6_OK && type == EXP6_PKT_CONTROL_RESP
              && got == 3 && memcmp(payload, "BBB", 3) == 0,
          "第二帧：CONTROL_RESP + BBB，未越界到上一帧");

    close(sv[0]);
    close(sv[1]);
}

/* ------------------------------------------------------------
 * T05 / T06 / T07 三类非法帧
 * ------------------------------------------------------------ */
static void t05_bad_magic(void)
{
    int sv[2];
    unsigned char hdr[EXP6_HDR_LEN];
    char payload[64];
    uint16_t type = 0;
    uint32_t got = 0;
    int rc;

    printf("\n[T05] 非法 Magic\n");
    if (make_pair(sv) != 0) { check(0, "socketpair 建立失败"); return; }

    exp6_frame_hdr_encode(hdr, 0xDEADBEEFu, EXP6_PKT_CONTROL_REQ, 4);
    (void)send(sv[0], hdr, sizeof hdr, MSG_NOSIGNAL);
    (void)send(sv[0], "ZZZZ", 4, MSG_NOSIGNAL);

    rc = exp6_recv_frame(sv[1], &type, payload, (uint32_t)sizeof payload, &got);
    check(rc == EXP6_ERR_BAD_MAGIC, "Magic 错 → 返回 EXP6_ERR_BAD_MAGIC");

    close(sv[0]);
    close(sv[1]);
}

static void t06_bad_length(void)
{
    int sv[2];
    unsigned char hdr[EXP6_HDR_LEN];
    char payload[64];
    uint16_t type = 0;
    uint32_t got = 0;
    int rc;

    printf("\n[T06] 非法 Length（超过单帧上限）\n");
    if (make_pair(sv) != 0) { check(0, "socketpair 建立失败"); return; }

    /* 声明 65537 字节，超过 EXP6_MAX_PAYLOAD(65536) */
    exp6_frame_hdr_encode(hdr, EXP6_PROTO_MAGIC, EXP6_PKT_CONTROL_REQ, EXP6_MAX_PAYLOAD + 1u);
    (void)send(sv[0], hdr, sizeof hdr, MSG_NOSIGNAL);

    rc = exp6_recv_frame(sv[1], &type, payload, (uint32_t)sizeof payload, &got);
    check(rc == EXP6_ERR_BAD_LENGTH, "Length 超协议上限 → 返回 EXP6_ERR_BAD_LENGTH");

    close(sv[0]);
    close(sv[1]);
}

static void t07_bad_type(void)
{
    int sv[2];
    unsigned char hdr[EXP6_HDR_LEN];
    char payload[64];
    uint16_t type = 0;
    uint32_t got = 0;
    int rc;

    printf("\n[T07] 非法 Type\n");
    if (make_pair(sv) != 0) { check(0, "socketpair 建立失败"); return; }

    exp6_frame_hdr_encode(hdr, EXP6_PROTO_MAGIC, 9u, 4);
    (void)send(sv[0], hdr, sizeof hdr, MSG_NOSIGNAL);

    rc = exp6_recv_frame(sv[1], &type, payload, (uint32_t)sizeof payload, &got);
    check(rc == EXP6_ERR_BAD_TYPE, "Type=9 不在 1..4 → 返回 EXP6_ERR_BAD_TYPE");

    close(sv[0]);
    close(sv[1]);
}

/* ------------------------------------------------------------
 * T08 合法帧但接收缓冲太小
 * ------------------------------------------------------------ */
static void t08_cap_too_small(void)
{
    int sv[2];
    unsigned char hdr[EXP6_HDR_LEN];
    char payload[8];
    uint16_t type = 0;
    uint32_t got = 0;
    int rc;

    printf("\n[T08] 载荷合法但调用方缓冲太小\n");
    if (make_pair(sv) != 0) { check(0, "socketpair 建立失败"); return; }

    exp6_frame_hdr_encode(hdr, EXP6_PROTO_MAGIC, EXP6_PKT_CONTROL_REQ, 32);
    (void)send(sv[0], hdr, sizeof hdr, MSG_NOSIGNAL);

    rc = exp6_recv_frame(sv[1], &type, payload, (uint32_t)sizeof payload, &got);
    check(rc == EXP6_ERR_BAD_LENGTH, "len(32) > cap(8) → 拒绝接收，返回 EXP6_ERR_BAD_LENGTH");

    close(sv[0]);
    close(sv[1]);
}

/* ------------------------------------------------------------
 * T09 对端关闭
 * ------------------------------------------------------------ */
static void t09_peer_closed(void)
{
    int sv[2];
    char payload[64];
    uint16_t type = 0;
    uint32_t got = 0;
    int rc;

    printf("\n[T09] 对端关闭连接\n");
    if (make_pair(sv) != 0) { check(0, "socketpair 建立失败"); return; }

    close(sv[0]);   /* 对端直接关掉，一个字节都不发 */

    rc = exp6_recv_frame(sv[1], &type, payload, (uint32_t)sizeof payload, &got);
    check(rc == EXP6_ERR_PEER_CLOSED, "recv 返回 0 → EXP6_ERR_PEER_CLOSED");

    close(sv[1]);
}

/* ------------------------------------------------------------
 * T10 零长度载荷帧（控制应答可能不带数据）
 * ------------------------------------------------------------ */
static void t10_zero_payload(void)
{
    int sv[2];
    uint16_t type = 0;
    uint32_t got = 12345;
    int rc;

    printf("\n[T10] 零长度载荷帧\n");
    if (make_pair(sv) != 0) { check(0, "socketpair 建立失败"); return; }

    rc = exp6_send_frame(sv[0], EXP6_PKT_CONTROL_RESP, NULL, 0);
    check(rc == EXP6_OK, "send_frame(len=0) 成功");

    rc = exp6_recv_frame(sv[1], &type, NULL, 0, &got);
    check(rc == EXP6_OK && got == 0, "recv_frame 收到 len=0，out_len 归零");
    check(type == EXP6_PKT_CONTROL_RESP, "Type 仍是 CONTROL_RESP");

    close(sv[0]);
    close(sv[1]);
}

/* ------------------------------------------------------------
 * T11 单帧载荷上限恰好 65536 字节
 * ------------------------------------------------------------ */
static void t11_max_payload(void)
{
    int sv[2];
    unsigned char *big;
    unsigned char *back;
    uint16_t type = 0;
    uint32_t got = 0;
    int rc;
    size_t i;

    printf("\n[T11] 载荷上限边界：恰好 %u 字节\n", (unsigned)EXP6_MAX_PAYLOAD);
    if (make_pair(sv) != 0) { check(0, "socketpair 建立失败"); return; }

    big  = (unsigned char *)malloc(EXP6_MAX_PAYLOAD);
    back = (unsigned char *)malloc(EXP6_MAX_PAYLOAD);
    if (big == NULL || back == NULL) {
        check(0, "malloc 失败");
        free(big); free(back);
        close(sv[0]); close(sv[1]);
        return;
    }

    /* 用可预测的非零、非文本模式填充，验证二进制安全 */
    for (i = 0; i < EXP6_MAX_PAYLOAD; i++) {
        big[i] = (unsigned char)(i * 7u + 3u);
    }

    rc = exp6_send_frame(sv[0], EXP6_PKT_FILE_DATA, big, EXP6_MAX_PAYLOAD);
    check(rc == EXP6_OK, "send_frame 65536 字节成功");

    rc = exp6_recv_frame(sv[1], &type, back, EXP6_MAX_PAYLOAD, &got);
    check(rc == EXP6_OK && got == EXP6_MAX_PAYLOAD, "recv_frame 收到 65536 字节");
    check(memcmp(big, back, EXP6_MAX_PAYLOAD) == 0, "含 0x00 与非文本字节，逐字节一致");

    free(big);
    free(back);
    close(sv[0]);
    close(sv[1]);
}

/* ------------------------------------------------------------
 * T12 超限发送必须被拒，且不得写出任何字节
 * ------------------------------------------------------------ */
static void t12_oversize_send_rejected(void)
{
    int sv[2];
    static unsigned char big[EXP6_MAX_PAYLOAD + 1];
    char payload[64];
    uint16_t type = 0;
    uint32_t got = 0;
    int rc;

    printf("\n[T12] 超限发送被拒且不留残留字节\n");
    if (make_pair(sv) != 0) { check(0, "socketpair 建立失败"); return; }

    rc = exp6_send_frame(sv[0], EXP6_PKT_FILE_DATA, big, EXP6_MAX_PAYLOAD + 1u);
    check(rc == EXP6_ERR_BAD_LENGTH, "len = MAX+1 → 发送前即被拒");

    /* 把发送端关掉：如果刚才真的写出了字节，接收端会先读到半帧而不是立即 EOF。
     * 立即得到 PEER_CLOSED 就证明一个字节都没写出去。 */
    close(sv[0]);
    rc = exp6_recv_frame(sv[1], &type, payload, (uint32_t)sizeof payload, &got);
    check(rc == EXP6_ERR_PEER_CLOSED, "接收端立即 EOF，证实未写出任何字节");

    close(sv[1]);
}

/* ------------------------------------------------------------
 * T13 EINTR：阻塞在 recv 中被信号打断后必须重试
 * ------------------------------------------------------------ */
static volatile sig_atomic_t g_sigcount = 0;

static void sig_handler(int sig)
{
    (void)sig;
    g_sigcount++;
}

struct eintr_arg {
    int fd;
};

static void *eintr_helper(void *p)
{
    struct eintr_arg *a = (struct eintr_arg *)p;

    usleep(150000);                    /* 确保主线程已经阻塞在 recv_all 里 */
    kill(getpid(), SIGUSR1);
    usleep(100000);                    /* 留出时间让它先吃一次 EINTR */
    (void)send(a->fd, "WXYZ", 4, MSG_NOSIGNAL);
    return NULL;
}

static void t13_eintr(void)
{
    int sv[2];
    struct sigaction sa;
    pthread_t th;
    struct eintr_arg arg;
    char buf[4];
    int rc;

    printf("\n[T13] EINTR：recv 被信号打断后重试\n");
    if (make_pair(sv) != 0) { check(0, "socketpair 建立失败"); return; }

    memset(&sa, 0, sizeof sa);
    sa.sa_handler = sig_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;                   /* 关键：不加 SA_RESTART，recv 才会返回 EINTR */
    if (sigaction(SIGUSR1, &sa, NULL) != 0) {
        check(0, "sigaction 失败");
        close(sv[0]); close(sv[1]);
        return;
    }

    arg.fd = sv[0];
    if (pthread_create(&th, NULL, eintr_helper, &arg) != 0) {
        check(0, "pthread_create 失败");
        close(sv[0]); close(sv[1]);
        return;
    }

    memset(buf, 0, sizeof buf);
    rc = exp6_recv_all(sv[1], buf, 4);
    check(rc == EXP6_OK, "recv_all 被信号打断后重试并最终返回成功");
    check(memcmp(buf, "WXYZ", 4) == 0, "重试后取回完整 4 字节");
    check(g_sigcount >= 1, "信号确实投递过（recv 有被中断的机会）");

    pthread_join(th, NULL);
    close(sv[0]);
    close(sv[1]);
    signal(SIGUSR1, SIG_DFL);
}

/* ------------------------------------------------------------ */

int main(void)
{
    printf("============================================================\n");
    printf(" 阶段一 协议层单元测试\n");
    printf(" 传输介质：socketpair(AF_UNIX, SOCK_STREAM) 真实字节流\n");
    printf(" 帧头 %u 字节 | Magic 0x%08X | 单帧载荷上限 %u 字节\n",
           (unsigned)EXP6_HDR_LEN, (unsigned)EXP6_PROTO_MAGIC,
           (unsigned)EXP6_MAX_PAYLOAD);
    printf("============================================================\n");

    t01_hdr();
    t02_roundtrip();
    t03_half_packet();
    t04_sticky();
    t05_bad_magic();
    t06_bad_length();
    t07_bad_type();
    t08_cap_too_small();
    t09_peer_closed();
    t10_zero_payload();
    t11_max_payload();
    t12_oversize_send_rejected();
    t13_eintr();

    printf("\n============================================================\n");
    printf(" 汇总：通过 %d 项，失败 %d 项\n", g_pass, g_fail);
    printf("============================================================\n");
    return (g_fail == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
