# 程序文件说明
统计口径：**有效行** = 去掉空行与注释后的行数（含单独成行的花括号）。
本表由脚本按实际文件重新统计生成。

## 公共层 common/
| 文件 | 总行 | 有效行 | 作用 |
|---|---|---|---|
| `common/common.h` | 133 | 98 | 返回码枚举、strerror、日志、十六进制、大端读写 put/get 16/32/64 |
| `common/protocol_defs.h` | 101 | 48 | 两端唯一的线上格式契约：Magic、帧头、Type、字段偏移、MIME/文件名/超时/单文件上限，以及 7 条编译期断言 |
| **小计** | **234** | **146** | |

## 服务端 server/
| 文件 | 总行 | 有效行 | 作用 |
|---|---|---|---|
| `server/auth.c` | 237 | 196 | 用户表载入、默认账号、口令校验、LOGIN/LOGOUT、会话登记 |
| `server/file_manager.c` | 642 | 544 | 元数据表、文件名校验、MIME 嗅探、LIST/QUERY/DELETE、7 列持久化 |
| `server/logger.c` | 65 | 54 | log_mutex 保护的线程安全日志 |
| `server/main.c` | 58 | 48 | 命令行参数、SIGPIPE 忽略、日志初始化 |
| `server/protocol.c` | 191 | 143 | send_all / recv_all / send_frame / recv_frame 与帧头序列化 |
| `server/server.c` | 535 | 438 | accept 主循环、Worker、命令分发、在线会话表、应答辅助 |
| `server/storage.c` | 207 | 174 | EVP SHA-256（内存/文件）、原子写、行读取、write_all |
| `server/transfer.c` | 465 | 401 | 上传/下载状态机、临时文件、原子 rename、VERIFY、大小与摘要校验 |
| `server/auth.h` | 23 | 8 | 认证接口与命令表 |
| `server/file_manager.h` | 56 | 29 | file_meta（含 mime）与接口 |
| `server/logger.h` | 10 | 6 | 日志接口 |
| `server/protocol.h` | 38 | 14 | 帧收发接口声明 |
| `server/server.h` | 93 | 51 | 配置、conn_ctx、命令表结构、在线表与应答辅助声明 |
| `server/storage.h` | 33 | 11 | 存储原语接口 |
| `server/transfer.h` | 23 | 10 | 传输接口与命令表 |
| **小计** | **2676** | **2127** | |

## 客户端 client/
| 文件 | 总行 | 有效行 | 作用 |
|---|---|---|---|
| `client/client.c` | 613 | 519 | 连接管理、发送锁、心跳线程、命令分发、双模式输出 |
| `client/crypto.c` | 99 | 90 | 客户端 EVP SHA-256 |
| `client/main.c` | 89 | 78 | 参数解析、心跳启动/停止、主输入循环 |
| `client/protocol.c` | 191 | 143 | 与客户端对称的帧收发实现 |
| `client/transfer.c` | 336 | 293 | 上传/下载分块、进度上报、本地三重复核 |
| `client/client.h` | 52 | 31 | struct client（含心跳字段）与接口 |
| `client/crypto.h` | 11 | 7 | 摘要接口 |
| `client/protocol.h` | 38 | 14 | 帧收发接口 |
| `client/transfer.h` | 9 | 6 | 传输接口 |
| **小计** | **1438** | **1181** | |

## 图形界面 gui/
| 文件 | 总行 | 有效行 | 作用 |
|---|---|---|---|
| `gui/app.py` | 393 | 324 | 登录页与主界面、事件泵、各按钮业务 |
| `gui/client_bridge.py` | 163 | 135 | subprocess 托管 C 客户端，按行收发，进度回调 |
| `gui/widgets.py` | 135 | 110 | FileTable（含类型列）、StatusBar、大小/时间/MIME 标签格式化 |
| **小计** | **691** | **569** | |

## 测试 tests/
| 文件 | 总行 | 有效行 | 作用 |
|---|---|---|---|
| `tests/test_protocol.c` | 486 | 351 | 协议层 13 组 34 项断言（socketpair 造半包粘包） |
| `tests/gui_shots.py` | 72 | 55 | 驱动真实 GUI 走完整流程并逐步截图 |
| `tests/qa_probe.py` | 453 | 384 | 16 项缺陷探针，输出 BUG/RISK/OK 三档判定 |
| `tests/run_acceptance.py` | 618 | 515 | 18 项功能验收，自管服务端，输出 Markdown 记录 |
| `tests/test_bridge.py` | 95 | 70 | 不开 Tk 单独验证 GUI 桥接层 |
| `tests/test_heartbeat.py` | 211 | 173 | 心跳有效性：C 客户端保活 vs 裸连接超时被踢 |
| `tests/test_mime.py` | 231 | 189 | 12 项文件类型测试：魔数、扩展名、改名欺骗、旧格式兼容 |
| **小计** | **2166** | **1737** | |

## 合计

| 总行 | 有效行 |
|---|---|
| 7205 | 5760 |

## 关键调用关系

```
server_run()                        主线程
 ├─ auth_init / fm_init / transfer_init
 ├─ make_listener()                 socket→SO_REUSEADDR→bind→listen
 └─ for(;;) accept()
      ├─ online_mutex 内判上限、计数++、分配 cid
      ├─ set_io_timeout()           SO_RCVTIMEO/SO_SNDTIMEO + TCP_NODELAY
      ├─ calloc(conn_ctx)
      └─ pthread_create(detached, worker_main, ctx)

worker_main()                       Worker 线程
 ├─ for(;;) exp6_recv_frame()
 │    ├─ FILE_DATA   -> exp6_transfer_on_data()
 │    ├─ CONTROL_REQ -> handle_control()  遍历 g_tables[]
 │    │                   core(PING/EXIT/KEEPALIVE) / auth / file_manager / transfer
 │    └─ 其他        -> 回 BAD_TYPE
 └─ online_release() + ctx_release() + 计数-- + free(ctx)
```

客户端发送路径（所有发送都必须过锁）：

```
cl_send_ctrl ─┐
FILE_DATA  ───┼─> cl_tx_frame() ──[g_tx_mutex]──> exp6_send_frame()
KEEPALIVE  ───┘
```
