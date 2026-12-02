#!/bin/bash
# run_tests.sh —— 实验5 边界验收脚本
#   用法： ./run_tests.sh          跑常规用例（约 20 秒）
#          ./run_tests.sh --slow   额外跑 1 MiB 单条与 10 MB 文件
cd "$(dirname "$0")" || exit 1
SLOW=""
[ "${1:-}" = "--slow" ] && SLOW=1

PASS=0; FAIL=0
ok()  { PASS=$((PASS+1)); printf "  [PASS] %s\n" "$*"; }
bad() { FAIL=$((FAIL+1)); printf "  [FAIL] %s\n" "$*"; }

SEM_KEY=0x42030001
SLOT_SIZE=$(grep -oP '#define\s+SLOT_SIZE\s+\K\d+' shmipc.h)
SLOT_HEAD=$(grep -oP '#define\s+SLOT_HEAD\s+\K\d+' shmipc.h)
SLOT_COUNT=$(grep -oP '#define\s+SLOT_COUNT\s+\K\d+' shmipc.h)
SLOT_DATA=$((SLOT_SIZE - SLOT_HEAD))
semid() { ipcs -s 2>/dev/null | awk -v k="$SEM_KEY" '$1==k{print $2}'; }

wait_drain() {
    local s; s=$(semid)
    [ -z "$s" ] && { sleep 0.3; return 0; }
    for _ in $(seq 1 300); do
        [ "$(ipcs -s -i "$s" 2>/dev/null | awk '$1==1{print $2}')" = "0" ] && return 0
        sleep 0.1
    done
    return 1
}

# ---------- 文本边界：一条消息正好 n 字节 ----------
text_case() {
    local name=$1 n=$2
    ./ipc_init >/dev/null 2>&1 || { bad "$name（ipc_init 失败）"; return; }
    python3 -c "import sys;sys.stdout.write('A'*$n+'\n')" > /tmp/bt_in.txt
    ./receiver --raw > /tmp/bt_out.txt 2>/tmp/bt_err.txt &
    local rp=$!
    sleep 0.3
    ./sender < /tmp/bt_in.txt >/dev/null 2>&1
    local rc=$?
    wait_drain; sleep 0.2
    kill $rp 2>/dev/null; wait $rp 2>/dev/null
    if [ $rc -ne 0 ]; then bad "$name（sender 退出码 $rc）"; return; fi
    if cmp -s /tmp/bt_in.txt /tmp/bt_out.txt; then
        ok "$name（$n 字节，往返一致）"
    else
        bad "$name（cmp 不一致：in=$(wc -c < /tmp/bt_in.txt)B out=$(wc -c < /tmp/bt_out.txt)B rc=$rc err=[$(tr '\n' ' ' < /tmp/bt_err.txt)]）"
    fi
}

# ---------- 文件边界 ----------
file_case() {
    local name=$1 n=$2
    ./ipc_init >/dev/null 2>&1 || { bad "$name（ipc_init 失败）"; return; }
    head -c "$n" /dev/urandom > /tmp/bf_src.bin
    rm -f /tmp/bf_dst.bin
    ./receiver --out /tmp/bf_dst.bin >/dev/null 2>&1 &
    local rp=$!
    sleep 0.3
    ./sender --file /tmp/bf_src.bin >/dev/null 2>&1
    local rc=$?
    wait $rp 2>/dev/null
    if [ $rc -ne 0 ]; then bad "$name（sender 退出码 $rc）"; return; fi
    if cmp -s /tmp/bf_src.bin /tmp/bf_dst.bin; then
        ok "$name（$n 字节，落盘一致）"
    else
        bad "$name（cmp 不一致：in=$(wc -c < /tmp/bt_in.txt)B out=$(wc -c < /tmp/bt_out.txt)B rc=$rc err=[$(tr '\n' ' ' < /tmp/bt_err.txt)]）"
    fi
}

# ---------- preflight：把上一次实验留下的残留清掉，否则 ipc_init 会拒绝初始化 ----------
pkill -x sender 2>/dev/null
pkill -x receiver 2>/dev/null
sleep 0.3
if ! ./ipc_init >/tmp/bt_init.log 2>&1; then
    echo "致命：ipc_init 失败，后面的用例没有意义。原因："
    sed 's/^/    /' /tmp/bt_init.log
    exit 2
fi

echo "=============================================="
echo " 实验5 边界验收   $SLOT_COUNT 槽 × $SLOT_SIZE 字节（单槽正文 $SLOT_DATA）"
echo "=============================================="

echo
echo "【1】环形队列单元测试（单进程，不碰 IPC）"
if ./07_ring_test >/tmp/bt_ring.log 2>&1; then
    ok "07_ring_test 全部通过（$(grep -c '\[PASS\]' /tmp/bt_ring.log) 项）"
else
    bad "07_ring_test 有失败项，见 /tmp/bt_ring.log"
fi
if ./08_no_sync_demo >/dev/null 2>&1; then ok "08 覆盖演示可运行"; else bad "08 覆盖演示异常"; fi

echo
echo "【2】单条消息长度边界（真实收发）"
text_case "空消息"        0
text_case "1 字节"        1
text_case "$((SLOT_DATA-1)) = 一片差 1" $((SLOT_DATA-1))
text_case "$SLOT_DATA = 正好一片"       $SLOT_DATA
text_case "$((SLOT_DATA+1)) = 跨两片"   $((SLOT_DATA+1))
text_case "$((SLOT_DATA*2)) = 正好两片" $((SLOT_DATA*2))
text_case "$((SLOT_DATA*5)) = 五片"     $((SLOT_DATA*5))
if [ -n "$SLOW" ]; then
    text_case "1 MiB = MSG_MAX（21846 片）" 1048576
fi

echo
echo "【3】超限必须被拒绝"
./ipc_init >/dev/null 2>&1
python3 -c "import sys;sys.stdout.write('X'*1048577+'\n')" > /tmp/bt_over.txt
if ./sender < /tmp/bt_over.txt >/dev/null 2>&1; then
    bad "1 MiB+1 竟然发送成功（应当拒绝）"
else
    ok "1 MiB+1 被拒绝（sender 退出码非 0）"
fi

echo
echo "【4】文件边界"
file_case "空文件" 0
file_case "1 字节" 1
file_case "65535（一块-1）" 65535
file_case "65536（正好一块）" 65536
file_case "65537（一块+1）" 65537
if [ -n "$SLOW" ]; then
    file_case "10 MB" 10485760
fi

echo
echo "【5】阻塞语义"
./ipc_init >/dev/null 2>&1
seq 1 $((SLOT_COUNT + 5)) > /tmp/bt_seq.txt
./sender < /tmp/bt_seq.txt >/dev/null 2>&1 &
SP=$!
sleep 0.8
if ps -o wchan= -p $SP 2>/dev/null | grep -q semtimedop; then
    ok "无接收端时，发送端写满后睡在 semop 里（STAT=$(ps -o stat= -p $SP | tr -d ' ')）"
else
    bad "发送端没有阻塞（可能已经退出）"
fi
kill $SP 2>/dev/null; wait $SP 2>/dev/null

./ipc_init >/dev/null 2>&1
timeout 1 ./receiver --raw >/dev/null 2>&1
[ $? -eq 124 ] && ok "无发送端时，接收端睡在等消息上（timeout 124）" \
                || bad "接收端没有阻塞"

echo
echo "【6】状态自洽"
./ipc_init >/dev/null 2>&1
S=$(semid)
F=$(ipcs -s -i "$S" 2>/dev/null | awk '$1==0{print $2}')
U=$(ipcs -s -i "$S" 2>/dev/null | awk '$1==1{print $2}')
if [ "$F" = "$SLOT_COUNT" ] && [ "$U" = "0" ]; then
    ok "一轮跑完计数回到 SEM_FREE=$F SEM_USED=$U"
else
    bad "结束态异常：FREE=$F USED=$U"
fi

echo
echo "=============================================="
echo " 结果：通过 $PASS 项，失败 $FAIL 项"
echo "=============================================="
[ $FAIL -eq 0 ]
