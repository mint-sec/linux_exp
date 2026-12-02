#include <stdio.h>
#include <stdarg.h>
#include <time.h>
#include <string.h>
#include <pthread.h>

#include "logger.h"

/* 一把独立的日志锁：绝不与 user/online/file 锁嵌套，避免死锁 */
static pthread_mutex_t g_log_mutex = PTHREAD_MUTEX_INITIALIZER;
static FILE *g_log_fp = NULL;

int log_init(const char *path)
{
    FILE *fp;

    if (path == NULL) {
        return -1;
    }
    fp = fopen(path, "a");
    if (fp == NULL) {
        return -1;
    }
    pthread_mutex_lock(&g_log_mutex);
    g_log_fp = fp;
    pthread_mutex_unlock(&g_log_mutex);
    return 0;
}

void log_close(void)
{
    pthread_mutex_lock(&g_log_mutex);
    if (g_log_fp != NULL) {
        fflush(g_log_fp);
        fclose(g_log_fp);
        g_log_fp = NULL;
    }
    pthread_mutex_unlock(&g_log_mutex);
}

void log_event(const char *fmt, ...)
{
    char msg[1024];
    char ts[32];
    time_t now;
    struct tm tmv;
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);

    now = time(NULL);
    localtime_r(&now, &tmv);
    strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", &tmv);

    /* 持锁只做内存格式化与写文件，不做网络 IO */
    pthread_mutex_lock(&g_log_mutex);
    fprintf(stderr, "[%s] %s\n", ts, msg);
    if (g_log_fp != NULL) {
        fprintf(g_log_fp, "[%s] %s\n", ts, msg);
        fflush(g_log_fp);
    }
    pthread_mutex_unlock(&g_log_mutex);
}
