#ifndef EXP6_AUTH_H
#define EXP6_AUTH_H

#include "server.h"

/* 载入用户表；文件不存在时生成默认账号：
 *   admin / admin123  (管理员，可删除他人文件)
 *   user1 / 123456    (普通用户)
 *   user2 / 123456    (普通用户)
 */
int auth_init(const char *data_dir);

/* 校验口令并填充 ctx 的会话字段。成功返回 0，失败返回 -1。
 * 刻意不区分“用户不存在”与“密码错误”，避免账号枚举。 */
int auth_login(struct conn_ctx *ctx, const char *user, const char *pass);

/* 清空 ctx 的会话字段 */
void auth_logout(struct conn_ctx *ctx);

/* 本模块注册的命令：LOGIN / LOGOUT */
extern const struct cmd_entry exp6_auth_cmds[];

#endif /* EXP6_AUTH_H */
