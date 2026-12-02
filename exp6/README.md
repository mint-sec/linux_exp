# 实验六 TCP 多线程文件传输管理系统

成都大学《Linux 程序设计》实验六。C/S 架构：服务端用 C11 + POSIX Socket + pthread，
客户端核心用 C11，图形界面用 Python 3.10 + Tkinter 通过子进程桥接 C 客户端。

## 一、运行环境

| 项目 | 版本 |
|---|---|
| 操作系统 | Ubuntu 22.04.5 LTS (jammy)，内核 6.8 |
| 编译器 | gcc 11.4.0，`-std=c11` |
| 构建工具 | GNU Make 4.3 |
| 图形界面 | Python 3.10.12 + Tkinter (Tk 8.6) |
| 摘要算法 | OpenSSL 3.0.2（EVP SHA-256） |

## 二、构建

```bash
cd ~/linux_exp/exp6
make            # 编译服务端 + 客户端 + 协议测试
make test       # 协议层单元测试（服务端/客户端两套实现各 34 项）
make sanitize   # ASan + UBSan 重编译并跑协议测试
make test-all   # 协议单元测试 + 完整验收测试（含 100MB 大文件）
make clean      # 清理产物
```

编译器选项：`-std=c11 -Wall -Wextra -Werror -g -O0`，链接 `-lpthread -lcrypto`。
`-Werror` 是刻意加的：本项目全程要求零警告，避免"只是警告"变成运行期缺陷。

## 三、运行

### 3.1 启动服务端

```bash
cd ~/linux_exp/exp6
./server/exp6_server --port 9000 --root .
```

默认端口 9000，默认根目录 `.`（其下需有 `data/` 与 `files/`，程序会自动创建）。
启动后日志同时输出到终端和 `data/server.log`。

### 3.2 命令行客户端

```bash
./client/exp6_client                       # 交互模式，默认连 127.0.0.1:9000
./client/exp6_client --host 127.0.0.1 --port 9000
./client/exp6_client --bridge              # GUI 桥接模式
```

交互模式命令：

```
login <用户> <密码>          登录
logout                       登出
list                         列出服务器文件
query <文件名>               查看单个文件元信息
delete <文件名>              删除（仅本人或管理员）
verify <文件名>              服务端重算 SHA-256 并比对
upload <本地> [远端名]       上传
download <远端名> <本地路径> 下载并本地复核 SHA-256
ping                         探活
exit                         退出
```

### 3.3 图形客户端

```bash
python3 gui/app.py
```

需要可用的图形显示。若通过 SSH 在虚拟机桌面之外操作，可用虚拟显示：

```bash
Xvfb :99 -screen 0 1280x820x24 &
DISPLAY=:99 python3 gui/app.py
```

默认账号：

| 账号 | 密码 | 角色 |
|---|---|---|
| `admin` | `admin123` | 管理员（可删除任意文件） |
| `user1` | `123456` | 普通用户（只能删自己的文件） |
| `user2` | `123456` | 普通用户 |

首次启动服务端时会自动生成 `data/users.txt`，口令以 SHA-256 摘要保存，不存明文。

## 四、目录结构

```
exp6/
├── server/        服务端：accept 主线程 + 每连接一个 pthread Worker
├── client/        C 客户端：交互模式 / GUI 桥接模式
├── gui/           Tkinter 图形界面，subprocess 桥接 C 客户端
├── common/        两端共享的协议契约与工具
├── data/          用户表、文件元数据、服务端日志（运行时生成）
├── files/         服务端文件实体，按 id 存为 <id>.dat
├── tests/         单元测试与验收脚本
├── docs/          测试记录、程序说明、操作过程、分析与截图
└── Makefile
```

各文件职责见 `docs/file-guide.md`。

## 五、应用层协议

### 5.1 帧格式

固定 10 字节帧头 + 载荷，多字节整数一律网络字节序（大端）：

| 偏移 | 长度 | 字段 | 说明 |
|---|---|---|---|
| 0 | 4 | Magic | 固定 `0x4E465431`（"NFT1"） |
| 4 | 2 | Type | 1=CONTROL_REQ 2=CONTROL_RESP 3=FILE_DATA 4=ERROR |
| 6 | 4 | Length | 载荷字节数，上限 65536 |

载荷上限 65536 字节。

帧头用**显式序列化**写成 10 字节数组，而不是直接 `send` 结构体。原因：
`struct { uint32_t; uint16_t; uint32_t; }` 在 x86-64 上 `sizeof` 是 **12**（`uint16` 后有
2 字节对齐填充），直接发送会多发 2 个字节，两端立刻错位。`common/protocol_defs.h`
里用 `_Static_assert(sizeof(exp6_frame_hdr_t) == 12)` 把这个坑钉成编译期事实。

### 5.2 FILE_DATA 载荷

| 偏移 | 长度 | 字段 |
|---|---|---|
| 0 | 4 | transfer_id |
| 4 | 8 | offset（块在文件中的字节位置） |
| 12 | 4 | data_length（≤ 32768） |
| 16 | n | 二进制数据 |

文件内容全程按二进制字节处理，不经过任何字符串函数。

### 5.3 控制消息

UTF-8 文本，制表符分隔，`CMD<TAB>字段...`。

成功应答是 `CONTROL_RESP`，载荷 `OK<TAB>...`；
失败应答是 `ERROR` 帧，载荷 `ERR<TAB><错误码><TAB><说明>`。

主要流程：

```
LOGIN      -> OK  WELCOME <user> <role>
LIST       -> OK  COUNT <n>          随后 n 帧  FILE <id> <name> <size> <owner> <mtime> <sha256> <mime>
QUERY      -> OK  FILE <id> <name> <size> <owner> <mtime> <sha256> <mime>
UPLOAD     -> OK  <tid>             随后若干 FILE_DATA 帧
UPLOAD_FINISH(tid) -> OK STORED <name> <size> <sha256>
DOWNLOAD   -> OK  <tid> <size> <sha256>  随后若干 FILE_DATA 帧，再 CONTROL_RESP TRANSFER_END <tid>
DOWNLOAD_FINISH(tid) -> OK BYE
VERIFY     -> OK  MATCH|MISMATCH <name> <sha256>
DELETE     -> OK  DELETED <name>
LOGOUT     -> OK  BYE
EXIT       -> OK  BYE（随后服务端关闭连接）
PING       -> OK  PONG
KEEPALIVE  -> （无应答，仅刷新服务端 recv 计时器）
```

错误码：`AUTH_FAILED` `ALREADY_LOGGED_IN` `NOT_LOGGED_IN` `BAD_REQUEST` `BAD_NAME`
`UNKNOWN_CMD` `NO_SUCH_FILE` `EXISTS` `PERM_DENIED` `CHECKSUM_MISMATCH`
`SIZE_MISMATCH` `BAD_OFFSET` `BAD_TRANSFER` `IO_ERROR` `SERVER_FULL` `BAD_TYPE`
`ALREADY_ONLINE`（同一账号已在其他终端登录）
`TOO_LARGE`（超过单文件 4 GiB 上限）

### 5.4 GUI 桥接协议

GUI 用 `subprocess.Popen` 启动常驻的 `exp6_client --bridge`，
stdin 写命令、stdout 读结果，一行一条：

```
READY    <host> <port>          子进程就绪
PROGRESS <done> <total>         传输进度（中间行）
FILE     ...                    列表数据（中间行）
OK       ...                    成功（终止行）
ERR      <code> <msg>           失败（终止行）
```

一条命令必然以恰好一个 `OK` 或 `ERR` 行结束。

### 5.5 文件元数据与类型

服务端为每个文件保存 7 个字段，落盘在 `data/files.txt`：

```
id <TAB> name <TAB> size <TAB> sha256 <TAB> owner <TAB> mtime <TAB> mime
```

文件类型 `mime` 在上传提交时确定，识别分三级，**优先级从高到低**：

| 级别 | 依据 | 说明 |
|---|---|---|
| 1 | 魔数嗅探 | 读文件头 512 字节，覆盖 PNG/JPEG/GIF/BMP/PDF/ZIP/GZIP/ELF/XZ/SQLite/PE/WAV/MP4/OGG/MP3 |
| 2 | 扩展名映射 | 文本类没有魔数，只能靠名字（md/json/xml/py/c/sh/...） |
| 3 | 无 NUL 字节 | 连扩展名都没有的纯文本也能认成 `text/plain` |
| 兜底 | — | `application/octet-stream` |

**为什么魔数优先**：把 `a.png` 改名成 `a.txt` 骗不过识别（已测）。
反过来，真实 PNG 被命名成 `a.dat` 也能靠魔数认出来。

**已知取舍**：一个纯文本文件如果命名为 `.png`，会被识别成 `image/png`——
无魔数时信任扩展名。这是有意选择，见 `docs/analysis.md`。

**向后兼容**：元数据从 6 列扩到 7 列时，载入器仍接受 6 列的旧记录，
并按魔数/扩展名补出 `mime`，不会因为升级丢掉历史文件。

## 六、服务端设计要点

- **连接模型**：一个进程、一个 `accept` 主线程、每连接一个 `pthread` Worker，立即 `detach`。
- **连接上下文**：每连接 `malloc` 独立 `conn_ctx`，Worker 独占并负责释放。
  刻意不用固定槽位数组——槽位会被复用，线程可能拿到已归还的槽位，产生竞态。
- **四把锁**：`user_mutex`（用户表）、`online_mutex`（在线计数）、`file_mutex`（元数据表）、
  `log_mutex`（日志）。四者互不嵌套；持锁区只操作内存结构，**不在持 `file_mutex` 时做文件 I/O**。
  元数据落盘时先在锁内取快照，出锁后再写，另用 `persist_mutex` 串行化，避免旧快照覆盖新快照。
- **文件存储**：物理文件按 `files/<id>.dat` 存放，客户端提供的文件名只作为元数据，
  **绝不参与路径拼接**，从根上消除路径穿越。另有文件名校验作为纵深防御。
- **上传提交**：写 `files/.tmp_<cid>_<tid>.part`，完成后对**已落盘内容**重算 SHA-256，
  与客户端声明比对，通过才登记元数据并 `rename` 到最终路径（同目录 rename 原子）。
  任何失败或断连都会删除临时文件；启动时还会清理上次遗留的 `.tmp_*`。
- **超时与心跳**：接受连接后设置 `SO_RCVTIMEO`/`SO_SNDTIMEO` = 60 秒；
  同时开启 `TCP_NODELAY`，避免 10 字节帧头被 Nagle 拖延。
  客户端每 20 秒发一次 `KEEPALIVE` 保活，服务端收到后**只刷新计时器、不回包**。
  这样客户端被强杀时，账号最多占用 60 秒就能在别处重新登录。

## 七、安全相关说明

- 口令以 SHA-256 摘要存储，不存明文。**这是教学实现**：
  真实系统应使用带盐的 scrypt/argon2 并做恒定时间比较。本项目不追求抗侧信道。
- 登录失败不区分"用户不存在"与"密码错误"，避免账号枚举。
- 删除权限：普通用户只能删自己上传的文件，管理员可删任意文件。
- 文件名拒绝 `..`、`/`、`\`、控制字符、开头 `.`、超长。

## 八、测试

```bash
make test        # 协议层 34 项（两套实现各跑一遍）
make test-all    # 协议测试 + 18 项验收测试
```

验收测试结果见 `docs/test-record.md`，18 项全部通过，
包含两个客户端并发、100MB 大文件、上传中断、非法帧、粘包半包、
越权删除、路径穿越、服务端重启恢复等。

本机实测吞吐（100MB，回环地址，C 客户端）：

| 方向 | 耗时 | 吞吐 |
|---|---|---|
| 上传 | 2.22 s | 约 45 MiB/s |
| 下载 | 1.82 s | 约 55 MiB/s |

## 九、已知限制

1. **不支持断点续传**：按任务书要求，FILE_DATA 的 offset 必须严格连续。
0. **单账号单会话**：同一账号同一时刻只能有一个有效会话，
   第二个终端登录会被拒 `ALREADY_ONLINE`。客户端靠心跳在 60 秒内释放会话。
2. **同名文件不允许覆盖**：再次上传同名文件返回 `EXISTS`。
3. **未实现 IPv6**：`getaddrinfo` 调用限制了 `AF_INET`。
4. **依赖 Linux 的 `MSG_NOSIGNAL`**：为纯 POSIX 移植需改为进程级 `signal(SIGPIPE, SIG_IGN)`。
5. **代码规模超出任务书目标**：服务端有效代码约 1828 行（目标 500–700），
   客户端约 1119 行（目标 400–600）。原因是任务书同时要求
   "不允许为了减少代码量省略必要的错误处理"——本项目优先满足错误处理，
   每个系统调用都检查返回值，详见 `docs/analysis.md`。
6. **口令摘要无盐**：见第七节说明。
