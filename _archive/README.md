# _archive —— 归档目录（不参与交付，可整体删除）

本目录存放开发过程中产生、但最终交付不需要的东西。

## backups/
各阶段改动前的源码快照，用于回溯：

| 目录 | 内容 |
|---|---|
| `backup_stage0_20261121/` | 最初 4 槽 × 64 字节版本（未接信号量） |
| `backup_stage1_20261121/` | 统一结构与宏定义之前 |
| `backup_stage2_20261121/` | 接入信号量之前 |
| `backup_stage3_20261121/` | 分片之前 |
| `backup_stage4_20261121/` | GUI 之前 |
| `backup_stage5_20261121/` | 文件传输之前 |
| `backup_stage7_gui/` | 界面改成两栏之前 |
| `backup_stage8_pre4096/` | 扩到 64 × 4096 之前（4 × 64 规格） |

## legacy_demos/
阶段 0-3 的教学验证程序，用来一步步看清机制，交付时不使用：

| 程序 | 验证什么 |
|---|---|
| `01_create.c` | 建共享内存段、写 10 条，观察绕圈覆盖 |
| `02_read.c` | 附着到已有段、按 head→tail 读取 |
| `03_del.c` | `shmctl(IPC_RMID)` 删除段 |
| `04_sem_init.c` | `semget` + `semctl(SETVAL)` 建信号量集并设初值 |
| `05_block_test.c` | 计数为 0 时 `semop(-1)` 是睡住而不是报错 |
| `06_sem_demo.c` | 用 fork 演示“一个睡住、一个叫醒” |

编译：

```bash
cd ~/linux_exp/exp5/sysv && make        # 先生成 ipc.o
cd _archive/legacy_demos && ./build.sh  # 再编译这 6 个
```
