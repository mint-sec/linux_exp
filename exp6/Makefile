# ============================================================
# exp6/Makefile —— 实验六 TCP 多线程文件传输管理系统
#
#   make           编译服务端与协议测试程序
#   make test      跑协议单元测试
#   make sanitize  ASan + UBSan 重编译并跑协议测试
#   make clean     清理产物
# ============================================================

CC        := gcc
CPPFLAGS  := -Icommon -D_GNU_SOURCE
CFLAGS    := -std=c11 -Wall -Wextra -Werror -g -O0
LDLIBS    := -lpthread
SERVER_LDLIBS := -lpthread -lcrypto

COMMON_DEPS := common/protocol_defs.h common/common.h

TEST_BINS   := tests/proto_server_test tests/proto_client_test
ASAN_BINS   := tests/proto_server_test_asan tests/proto_client_test_asan
SERVER_BINS := server/exp6_server
CLIENT_BINS := client/exp6_client

CLIENT_SRC  := client/main.c client/client.c client/protocol.c client/transfer.c client/crypto.c
CLIENT_HDR  := client/client.h client/protocol.h client/transfer.h client/crypto.h

SERVER_SRC  := server/main.c server/server.c server/protocol.c server/logger.c \
               server/storage.c server/auth.c server/file_manager.c server/transfer.c
SERVER_HDR  := server/server.h server/protocol.h server/logger.h \
               server/storage.h server/auth.h server/file_manager.h server/transfer.h

all: $(SERVER_BINS) $(CLIENT_BINS) $(TEST_BINS)

$(SERVER_BINS): $(SERVER_SRC) $(SERVER_HDR) $(COMMON_DEPS)
	$(CC) $(CFLAGS) $(CPPFLAGS) -Iserver -o $@ $(SERVER_SRC) $(SERVER_LDLIBS)

$(CLIENT_BINS): $(CLIENT_SRC) $(CLIENT_HDR) $(COMMON_DEPS)
	$(CC) $(CFLAGS) $(CPPFLAGS) -Iclient -o $@ $(CLIENT_SRC) -lpthread -lcrypto

tests/proto_server_test: tests/test_protocol.c server/protocol.c server/protocol.h $(COMMON_DEPS)
	$(CC) $(CFLAGS) $(CPPFLAGS) -Iserver -o $@ tests/test_protocol.c server/protocol.c $(LDLIBS)

tests/proto_client_test: tests/test_protocol.c client/protocol.c client/protocol.h $(COMMON_DEPS)
	$(CC) $(CFLAGS) $(CPPFLAGS) -Iclient -o $@ tests/test_protocol.c client/protocol.c $(LDLIBS)

tests/proto_server_test_asan: tests/test_protocol.c server/protocol.c server/protocol.h $(COMMON_DEPS)
	$(CC) $(CFLAGS) -fsanitize=address,undefined $(CPPFLAGS) -Iserver -o $@ tests/test_protocol.c server/protocol.c $(LDLIBS)

tests/proto_client_test_asan: tests/test_protocol.c client/protocol.c client/protocol.h $(COMMON_DEPS)
	$(CC) $(CFLAGS) -fsanitize=address,undefined $(CPPFLAGS) -Iclient -o $@ tests/test_protocol.c client/protocol.c $(LDLIBS)

test: $(TEST_BINS)
	@echo "=============================================="
	@echo " 服务端实现: server/protocol.c"
	@echo "=============================================="
	@./tests/proto_server_test
	@echo
	@echo "=============================================="
	@echo " 客户端实现: client/protocol.c"
	@echo "=============================================="
	@./tests/proto_client_test

sanitize: $(ASAN_BINS)
	ASAN_OPTIONS=detect_leaks=1 ./tests/proto_server_test_asan
	ASAN_OPTIONS=detect_leaks=1 ./tests/proto_client_test_asan

test-all: $(SERVER_BINS) $(CLIENT_BINS)
	@./tests/proto_server_test > /dev/null && echo "协议测试(服务端实现) 通过"
	@./tests/proto_client_test > /dev/null && echo "协议测试(客户端实现) 通过"
	@python3 tests/run_acceptance.py

clean:
	rm -f $(SERVER_BINS) $(CLIENT_BINS) $(TEST_BINS) $(ASAN_BINS)

.PHONY: all test sanitize test-all clean
