# btkeysync 的主机构建与测试（macOS clang / Linux clang、gcc 都能跑）。
#
#   make test    ASan + UBSan 构建后跑 test/run.sh（要 python3；装了 hivex 会多做第三方对拍）
#   make clean

CC    ?= cc
B     := build
WARN  := -Wall -Wextra -Wshadow -Wstrict-prototypes -Wmissing-prototypes
SAN   := -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
SRC   := $(wildcard src/*.c)

.PHONY: test clean
$(B)/btkeysync: $(SRC) $(wildcard src/*.h)
	mkdir -p $(B)
	$(CC) -std=c11 -D_DEFAULT_SOURCE -O1 -g $(WARN) -Werror $(SAN) -o $@ $(SRC)

test: $(B)/btkeysync
	bash test/run.sh $(B)/btkeysync $(B)/t

clean:
	rm -rf $(B)
