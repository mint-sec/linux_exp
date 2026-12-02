#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "client.h"

int main(int argc, char **argv)
{
    struct client c;
    char line[1024];
    const char *host = "127.0.0.1";
    unsigned short port = 9000;
    int bridge = 0;
    int i;

    memset(&c, 0, sizeof c);
    c.fd = -1;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--host") == 0 && i + 1 < argc) {
            host = argv[++i];
        } else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            long p = strtol(argv[++i], NULL, 10);
            if (p < 1 || p > 65535) {
                fprintf(stderr, "端口非法：%s\n", argv[i]);
                return EXIT_FAILURE;
            }
            port = (unsigned short)p;
        } else if (strcmp(argv[i], "--bridge") == 0) {
            bridge = 1;
        } else {
            fprintf(stderr,
                    "用法：%s [--host 127.0.0.1] [--port 9000] [--bridge]\n"
                    "  --bridge  GUI 桥接模式：stdin 逐行收命令，stdout 逐行回结果\n",
                    argv[0]);
            return EXIT_FAILURE;
        }
    }

    c.bridge = bridge;
    if (cl_connect(&c, host, port) != 0) {
        return EXIT_FAILURE;
    }

    if (c.bridge) {
        /* 行缓冲：Python 侧 fgets 才能及时拿到每一行 */
        setvbuf(stdout, NULL, _IOLBF, 0);
        printf("READY\t%s\t%u\n", c.host, (unsigned)c.port);
        fflush(stdout);
    } else {
        printf("已连接 %s:%u\n输入 help 查看命令，exit 退出\n",
               c.host, (unsigned)c.port);
        fflush(stdout);
    }

    for (;;) {
        char *nl;
        if (!c.bridge) {
            printf("exp6> ");
            fflush(stdout);
        }
        if (fgets(line, sizeof line, stdin) == NULL) {
            break;
        }
        nl = strchr(line, '\n');
        if (nl != NULL) {
            *nl = '\0';
        }
        if (cl_exec_line(&c, line) == 1) {
            break;
        }
        if (c.bridge) {
            fflush(stdout);
        }
    }

    cl_close(&c);
    if (!c.bridge) {
        printf("已断开连接\n");
    }
    return EXIT_SUCCESS;
}
