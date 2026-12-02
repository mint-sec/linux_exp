# 程序文件说明

统计口径：**有效行** = 去掉空行与注释后的行数（含单独成行的花括号）。

## 一、公共层 common/

| 文件 | 总行 | 有效行 | 作用 |
|---|---|---|---|
| `protocol_defs.h` | 88 | 45 | 两端唯一的线上格式契约：Magic、帧头长度、Type 枚举、字段偏移、FILE_DATA 布局、文件名与超时上限，以及 7 条 `_Static_assert` 编译期检查 |
| `common.h` | 133 | 98 | 返回码枚举、`exp6_strerror`、日志函数、十六进制工具、大端读写 `exp6_put/get_u16/u32/u64` |

关键点：
- `EXP6_PROTO_MAGIC = 0x4E465431`，`EXP6_HDR_LEN = 10`，`EXP6_MAX_PAYLOAD = 65536`
- `_Static_assert(sizeof(exp6_frame_hdr_t) == 12)` —— 用编译期断言证明"结构体有 2 字节填充洞，
  不能直接 send"，这就是本项目采用显式序列化的理由
- 大端读写统一走 `memcpy` 到局部变量再 `htonl/htons`，避免未对齐访问与严格别名问题

## 二、服务端 server/

| 文件 | 总行 | 有效行 | 作用 |
|---|---|---|---|
| `main.c` | 58 | 48 | 解析 `--port`/`--root`，忽略 SIGPIPE，初始化日志，调用 `server_run` |
| `server.c` | 415 | 352 | 整套连接模型与命令分发 |
| `server.h` | 84 | 48 | 配置结构、`conn_ctx` 连接上下文、命令表结构、应答辅助声明 |
| `protocol.c` | 191 | 143 | `send_all`/`recv_all`/`send_frame`/`recv_frame` 与帧头序列化 |
| `protocol.h` | 38 | 14 | 上述接口声明 |
| `auth.c` | 203 | 168 | 用户表载入、默认账号生成、口令校验、LOGIN/LOGOUT 命令 |
| `auth.h` | 23 | 8 | 接口与命令表声明 |
| `file_manager.c` | 463 | 390 | 文件元数据表、文件名校验、LIST/QUERY/DELETE、持久化 |
| `file_manager.h` | 51 | 27 | `file_meta` 结构与接口 |
| `transfer.c` | 434 | 376 | 上传/下载状态机、临时文件、SHA-256 校验、原子 rename、VERIFY |
| `transfer.h` | 19 | 9 | 接口与命令表声明 |
| `storage.c` | 207 | 174 | EVP SHA-256（内存/文件）、原子写、行读取、`write_all` |
| `storage.h` | 33 | 11 | 接口 |
| `logger.c` | 65 | 54 | `log_mutex` 保护的线程安全日志，同时写 stderr 与文件 |
| `logger.h` | 10 | 6 | 接口 |
| **小计** | **2294** | **1828** | |

### server.c 的核心结构

```
server_run()                      主线程
 ├─ mkdir data/ files/
 ├─ auth_init() / fm_init() / transfer_init()
 ├─ make_listener()                socket→setsockopt(SO_REUSEADDR)→bind→listen
 └─ for(;;)
      ├─ accept()                  EINTR 重试
      ├─ online_mutex 内判上限、计数++、分配 cid
      ├─ set_io_timeout()          SO_RCVTIMEO/SO_SNDTIMEO + TCP_NODELAY
      ├─ calloc(conn_ctx)           每连接独立上下文
      └─ pthread_create(detached, worker_main, ctx)

worker_main()                     Worker 线程
 ├─ malloc(64KB+1) 载荷缓冲
 ├─ for(;;) exp6_recv_frame()
 │    ├─ FILE_DATA  -> exp6_transfer_on_data()
 │    ├─ CONTROL_REQ -> handle_control()
 │    │                 遍历 g_tables[]（core / auth / fm / transfer）查找命令
 │    └─ 其他类型    -> 回 BAD_TYPE
 └─ ctx_release() + online_mutex 内计数-- + free(ctx)
```

### 命令表机制

每个模块导出一张以 `{NULL, NULL}` 结尾的 `exp6_cmds` 表：

```c
const struct cmd_entry exp6_auth_cmds[] = {
    { "LOGIN",  cmd_login  },
    { "LOGOUT", cmd_logout },
    { NULL,     NULL       }
};
```

`server.c` 只维护一张表指针数组 `g_tables[]`，新增模块只需加一行，
分发逻辑本身完全不用改。

## 三、客户端 client/

| 文件 | 总行 | 有效行 | 作用 |
|---|---|---|---|
| `main.c` | 82 | 73 | 解析 `--host/--port/--bridge`，主输入循环 |
| `client.c` | 536 | 468 | 连接管理、命令分发、双模式输出、各命令实现 |
| `client.h` | 41 | 25 | `struct client` 与接口 |
| `protocol.c` | 191 | 143 | 与客户端对称的帧收发实现 |
| `protocol.h` | 38 | 14 | 接口 |
| `transfer.c` | 336 | 293 | 上传/下载分块传输、进度上报、本地复核 |
| `transfer.h` | 9 | 6 | 接口 |
| `crypto.c` | 99 | 90 | 客户端 EVP SHA-256 |
| `crypto.h` | 11 | 7 | 接口 |
| **小计** | **1343** | **1119** | |

客户端下载的三重复核：

1. 收到的总字节数必须等于服务端声明的 `size`
2. 对落盘的 `<local>.part` 重新计算 SHA-256，必须等于服务端声明的摘要
3. 两项都通过才 `rename` 成目标文件；任何一步失败都 `unlink` 临时文件

## 四、图形界面 gui/

| 文件 | 总行 | 有效行 | 作用 |
|---|---|---|---|
| `app.py` | 393 | 324 | 登录页与主界面、事件泵、各按钮业务 |
| `client_bridge.py` | 163 | 135 | `subprocess` 托管 C 客户端，按行收发，进度回调 |
| `widgets.py` | 103 | 80 | `FileTable`（Treeview）、`StatusBar`、大小与时间格式化 |
| **小计** | **659** | **539** | |

线程模型：

```
Tk 主线程 ── 提交 ──> 后台线程 ── client.call() ──> C 客户端进程 ──> 服务端
    ^                                                       │
    └──────── root.after(80ms) 轮询 queue.Queue <───────────┘
```

界面线程绝不直接收发网络数据；`busy` 标志防止并发提交；
上传/删除成功后自动刷新列表。

## 五、测试 tests/

| 文件 | 总行 | 有效行 | 作用 |
|---|---|---|---|
| `test_protocol.c` | 486 | 351 | 协议层 13 组 34 项断言，用 `socketpair` 造半包/粘包 |
| `run_acceptance.py` | 616 | 513 | 18 项完整验收，自己拉起/重启服务端，输出 Markdown 记录 |
| `test_bridge.py` | 95 | 70 | 不开 Tk，单独验证 GUI 桥接层 |
| `gui_shots.py` | 72 | 55 | 驱动真实 GUI 走完整流程并逐步截图 |
| **小计** | **1269** | **989** | |
