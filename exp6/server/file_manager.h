#ifndef EXP6_FILE_MANAGER_H
#define EXP6_FILE_MANAGER_H

#include <stdint.h>
#include <stddef.h>

#include "server.h"

#define EXP6_MAX_FILES 256

/* 一个文件的元数据。物理文件按 id 存为 files/<id>.dat，
 * 客户端提供的文件名只作为元数据保存，绝不参与路径拼接。 */
struct file_meta {
    uint32_t id;
    char     name[EXP6_NAME_MAX + 1];
    uint64_t size;
    char     sha256[65];
    char     owner[EXP6_USER_MAX + 1];
    uint64_t mtime;
    char     mime[EXP6_MIME_MAX + 1];      /* 如 image/png */
};

int  fm_init(const char *files_dir, const char *data_dir);

/* 文件名校验：拒绝空名、超长、路径分隔符、控制字符、'..'、开头 '.'。
 * 物理存储已按 id 隔离，这里是纵深防御。 */
int  fm_valid_name(const char *name);

/* 按名字查元数据，找到返回 0 */
int  fm_lookup(const char *name, struct file_meta *out);

/* 把 id 映射为物理路径 files/<id>.dat */
int  fm_path(uint32_t id, char *out, size_t cap);

/* 登记新文件；同名已存在返回 -2。成功返回 0 并填 out。 */
int  fm_add(const char *name, uint64_t size, const char *sha,
            const char *owner, const char *mime, struct file_meta *out);

/* 识别文件类型：魔数 > 扩展名 > 无 NUL 视为文本 > octet-stream。
 * path 可为 NULL（此时只看扩展名）。返回值是静态字符串，不需要释放。 */
const char *fm_detect_mime(const char *path, const char *name);

/* 删除；无权限返回 -2，不存在返回 -1。成功返回 0 并填 out。 */
int  fm_delete(const char *name, const char *user, int is_admin,
               struct file_meta *out);

/* 取元数据快照（表内顺序），返回条数 */
int  fm_snapshot(struct file_meta *out, int cap);
int  fm_count(void);

/* 把元数据表原子落盘到 data/files.txt */
int  fm_persist(void);

extern const struct cmd_entry exp6_fm_cmds[];

#endif /* EXP6_FILE_MANAGER_H */
