#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <limits.h>
#include <unistd.h>

#include "common.h"
#include "server.h"
#include "logger.h"

int main(int argc, char **argv)
{
    struct server_config cfg;
    char log_path[PATH_MAX];
    int i;

    cfg.port = 9000;
    cfg.root = ".";

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            char *end = NULL;
            long p = strtol(argv[++i], &end, 10);
            if (end == NULL || *end != '\0' || p < 1 || p > 65535) {
                exp6_log("端口非法：%s（应为 1..65535）", argv[i]);
                return EXIT_FAILURE;
            }
            cfg.port = (unsigned short)p;
        } else if (strcmp(argv[i], "--root") == 0 && i + 1 < argc) {
            cfg.root = argv[++i];
        } else {
            fprintf(stderr, "用法：%s [--port 9000] [--root .]\n", argv[0]);
            return EXIT_FAILURE;
        }
    }

    /* 一个客户端断开绝不能把整个服务进程带走 */
    (void)signal(SIGPIPE, SIG_IGN);

    snprintf(log_path, sizeof log_path, "%s/data/server.log", cfg.root);
    if (log_init(log_path) != 0) {
        exp6_log("无法打开日志文件 %s，仅输出到 stderr", log_path);
    }

    log_event("==============================================");
    log_event("实验六 TCP 多线程文件传输服务端启动");
    log_event("进程 PID %ld，构建 %s %s", (long)getpid(), __DATE__, __TIME__);

    if (server_run(&cfg) != 0) {
        log_event("服务端异常退出");
        log_close();
        return EXIT_FAILURE;
    }

    log_close();
    return EXIT_SUCCESS;
}
