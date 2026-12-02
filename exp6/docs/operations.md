# 实验操作过程

以下命令均在 `~/linux_exp/exp6/` 下执行，Ubuntu 22.04.5 LTS。

## 一、环境核对

```bash
gcc --version | head -1          # gcc (Ubuntu 11.4.0-1ubuntu1~22.04.3) 11.4.0
python3 --version                # Python 3.10.12
python3 -c "import tkinter; print(tkinter.TkVersion)"   # 8.6
openssl version                  # OpenSSL 3.0.2
ls /usr/include/openssl/evp.h    # 存在，说明 libssl-dev 已装
```

## 二、编译

```bash
make clean
make
```

预期输出（三行 gcc 调用，无警告）：

```
gcc -std=c11 -Wall -Wextra -Werror -g -O0 -Icommon -D_GNU_SOURCE -Iserver -o server/exp6_server ...
gcc -std=c11 -Wall -Wextra -Werror -g -O0 -Icommon -D_GNU_SOURCE -Iclient -o client/exp6_client ...
gcc -std=c11 -Wall -Wextra -Werror -g -O0 -Icommon -D_GNU_SOURCE -Iserver -o tests/proto_server_test ...
```

## 三、协议层单元测试

```bash
make test
```

两套实现（服务端/客户端各一份 `protocol.c`）各跑 13 组 34 项断言，覆盖：
帧头序列化、正常往返、**半包**（帧头拆 3+7、载荷拆 4+8）、**粘包**（两帧一次 write）、
非法 Magic、非法 Length、非法 Type、接收缓冲不足、对端关闭、零长度载荷、
65536 字节上限、超限发送不写字节、EINTR 打断后重试。

预期结尾：`汇总：通过 34 项，失败 0 项`。

```bash
make sanitize    # ASan + UBSan + LeakSanitizer 重跑一遍
```

## 四、启动服务端

```bash
./server/exp6_server --port 9000
```

首次运行会在 `data/` 下生成 `users.txt`（含三个默认账号，口令为 SHA-256 摘要）。

另一个终端观察日志：

```bash
tail -f data/server.log
```

## 五、命令行客户端验证

```bash
./client/exp6_client
```

在 `exp6>` 提示符下依次输入：

```
login user1 123456      -> 登录成功
ping                    -> 服务端在线
list                    -> 列出服务器文件
upload /tmp/a.bin a.bin -> 上传，带百分比进度
verify a.bin            -> 校验一致
download a.bin /tmp/b.bin -> 下载完成并校验通过
delete a.bin            -> 删除成功
logout                  -> 已登出
exit
```

用 `sha256sum` 独立核对往返内容：

```bash
sha256sum /tmp/a.bin /tmp/b.bin      # 两个摘要必须相同
```

## 六、图形客户端

```bash
python3 gui/app.py
```

操作顺序：

1. 填服务器地址 `127.0.0.1`、端口 `9000`、用户名 `user1`、密码 `123456`，点"登录"
2. 主界面显示文件列表
3. 点"上传"，选择本地文件，观察进度条走到 100%，日志出现 `OK STORED ...`
4. 选中一行，点"下载"，选择保存位置，日志出现 `OK DOWNLOAD ...`
5. 选中一行，点"校验"，弹窗显示 MATCH
6. 选中一行，点"删除"，确认后列表刷新
7. 点"登出"回到登录界面

## 七、并发验证（两个客户端同时在线）

开两个终端：

```bash
# 终端 1
./client/exp6_client
login user1 123456

# 终端 2
./client/exp6_client
login user2 123456
```

两边交替执行 `list` / `upload`，服务端日志会看到：

```
接受连接 #1 ... 当前在线 1
接受连接 #2 ... 当前在线 2
```

断开一个后 `当前在线 1`。

## 八、完整验收测试

```bash
make test-all
```

或单独：

```bash
python3 tests/run_acceptance.py
```

脚本自己拉起服务端、跑完 18 项、把结果写到 `docs/测试记录.md`。
包含两个客户端并发上传/下载、100MB 大文件、上传中断、非法帧、
粘包半包、越权删除、路径穿越、服务端重启恢复等。

## 九、常见问题

| 现象 | 原因 | 处理 |
|---|---|---|
| `bind: Address already in use` | 上一个服务端没退干净 | `pkill -x exp6_server` |
| 客户端连不上 | 端口不是 9000 | 两端 `--port` 要一致 |
| GUI 报"找不到客户端程序" | 还没 `make` | 先 `make` |
| GUI 起不来、无显示 | 没有图形显示 | 用 `Xvfb :99` 再 `DISPLAY=:99 python3 gui/app.py` |
| 上传返回 `EXISTS` | 同名文件已存在 | 换名字，本项目不允许覆盖 |
| 上传返回 `CHECKSUM_MISMATCH` | 传输中文件被改动 | 重新上传 |
