# linux_exp

成都大学《Linux 程序设计》课程实验代码仓库。

## 目录结构

```
linux_exp/
├── exp5/   实验五  System V IPC / 共享内存环形队列
└── exp6/   实验六  TCP 多线程文件传输管理系统
```

每个实验都是独立可构建的子项目，各自带 `Makefile` 与 `README.md`。

## 实验五：System V IPC

共享内存环形队列 + 信号量 + 分片重组，另有 Tkinter 演示界面。

```bash
cd exp5
make
./ipc_init        # 初始化共享内存与信号量
./sender          # 发送端
./receiver        # 接收端
make clean
```

说明见 `exp5/_archive/README.md` 与源码注释。

## 实验六：TCP 多线程文件传输管理系统

C/S 架构：C11 + POSIX Socket + pthread 服务端，C11 客户端，
Python 3.10 + Tkinter 图形界面（通过子进程桥接 C 客户端）。

```bash
cd exp6
make                # 编译服务端 + 客户端 + 协议测试
make test           # 协议层单元测试（两套实现各 34 项）
make test-all       # 协议测试 + 18 项完整验收测试

./server/exp6_server --port 9000     # 终端 1：启动服务端
./client/exp6_client                 # 终端 2：命令行客户端
python3 gui/app.py                   # 图形客户端（需图形显示）
```

依赖：`gcc`、`make`、`libssl-dev`（EVP SHA-256）、`python3-tk`。

详见 `exp6/README.md` 与 `exp6/docs/`。

## 仓库约定

- **不提交编译产物**：`*.o`、可执行文件、`__pycache__` 均由 `.gitignore` 排除，
  克隆后用 `make` 重新生成。
- **分支流程**：改动在 `feature/*` 分支上完成，验证后合并回 `main`。
- 提交信息用中文，首行是 `<类型>: <一句话说明>`，
  类型取 `feat` / `fix` / `chore` / `docs` / `test`。

## 环境

Ubuntu 22.04 LTS / gcc 11.4 / GNU Make 4.3 / Python 3.10 / OpenSSL 3.0
