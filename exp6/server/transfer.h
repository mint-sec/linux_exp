#ifndef EXP6_TRANSFER_H
#define EXP6_TRANSFER_H

#include <stdint.h>
#include <stddef.h>

#include "server.h"

/* 记下 files 目录并清理上次异常退出残留的 .tmp_* 文件 */
int transfer_init(const char *files_dir);

/* 处理一个 FILE_DATA 帧的载荷（tid/offset/data_length/data）。
 * 由 Worker 在收到 Type=FILE_DATA 时调用。成功返回 0，不单独回包。 */
int exp6_transfer_on_data(struct conn_ctx *c, const unsigned char *payload, uint32_t plen);

/* 放弃当前上传并清理临时文件。LOGOUT 时必须调用，
 * 否则连接会一直卡在“已有未完成的上传”状态。 */
void exp6_transfer_abort(struct conn_ctx *c);

/* 本模块注册的命令：UPLOAD / UPLOAD_FINISH / DOWNLOAD / DOWNLOAD_FINISH / VERIFY */
extern const struct cmd_entry exp6_transfer_cmds[];

#endif /* EXP6_TRANSFER_H */
