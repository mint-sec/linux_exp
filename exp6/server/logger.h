#ifndef EXP6_LOGGER_H
#define EXP6_LOGGER_H

/* 线程安全日志：同时写 stderr 与 data/server.log */

int  log_init(const char *path);
void log_close(void);
void log_event(const char *fmt, ...);

#endif /* EXP6_LOGGER_H */
