# gk3w：gaokun3 安装器的 Windows 后端（原型）。
#
#   make test        主机单测（clang + ASan/UBSan）：协议编码、空闲区、sparse 展开、分区方案、ESP 文本与空间检查
#   make win-x64     x86_64 版（PC 上对着 VHDX 测）
#   make win-arm64   ARM64 版（平板）
#   make linux       Linux 版 gk3l（LiveCD 的后端，主机架构、静态链接；编法只在 linux/build.sh 一处）
#   make mke2fs      Windows 版 mke2fs.exe（x64 与 ARM64，mke2fs/build.sh：Debian e2fsprogs 源码 + patches/e2fsprogs）
#   make mke2fs-align 本仓编的 mke2fs 与 Debian mkfs.ext4 对拍（要 docker）
#   make sdboot      Windows 安装器随程序分发的 systemd-bootaa64.efi（sdboot/fetch.sh：Debian 的包，按 sha256 钉死）
#   make host-tools  主机上的辅助工具（build/host/unsparse：用同一份 zstd + sparse 代码把 super.img.zst 展开成文件，
#                    与 simg2img 的结果对拍）
#
# Windows 版用 llvm-mingw 在 Linux 上交叉编译（github.com/mstorsjo/llvm-mingw），LLVM_MINGW 指向解包目录。
# libgk3core（third_party/gk3boot/core，gk3boot 仓库的 submodule）按源码编进来：GPT、CRC32、boot.img、misc 的
# 盘上格式只在那里有一份。克隆后先运行 git submodule update --init。
# zstd 只取解码部分（third_party/zstd，见 zstd_dec.c 文件头），第三方代码不加 -Werror。

LLVM_MINGW ?= $(HOME)/opt/llvm-mingw-20261104-ucrt-ubuntu-22.04-x86_64
HOSTCC     ?= clang
B          := build

CORE      := third_party/gk3boot/core
$(if $(wildcard $(CORE)/include/gk3core.h),,$(error 缺少 $(CORE)：先运行 git submodule update --init))
CORE_SRC  := $(wildcard $(CORE)/src/*.c)
PORTABLE  := $(wildcard src/*.c)
WIN_SRC   := $(wildcard src/win/*.c)
LINUX_SRC := $(wildcard src/linux/*.c)
HEADERS   := $(wildcard src/*.h src/win/*.h src/linux/*.h) $(CORE)/include/gk3core.h
ZSTD      := third_party/zstd/zstd_dec.c
ZSTD_INC  := -Ithird_party/zstd/lib

WARN      := -Wall -Wextra -Wshadow -Wstrict-prototypes -Wno-unused-parameter
SAN       := -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
# gk3w 的版本号（gk3w --version、PREFLIGHT 的 gk3w=）：CI 从 windows-installer-vX.Y.Z 标签传入
GK3W_VERSION ?= dev
WINFLAGS  := -std=gnu11 -O2 $(WARN) -Werror -municode -DUNICODE -D_UNICODE -I$(CORE)/include $(ZSTD_INC) -DGK3W_VERSION=\"$(GK3W_VERSION)\"
ZSTDFLAGS := -O2 -w
WINLIBS   := -static -lrpcrt4 -lbcrypt -lole32 -loleaut32 -lwbemuuid -lwevtapi

.PHONY: all test win-x64 win-arm64 linux host-tools mke2fs mke2fs-align sdboot clean
all: test win-x64 win-arm64 host-tools

test: $(B)/test_host $(B)/test_stage2
	$(B)/test_host
	$(B)/test_stage2

# 平台无关层引用了 libgk3core（boot.img、GPT）与 zstd：单测一并编进来
$(B)/test_host: test/test_main.c $(PORTABLE) $(HEADERS) $(B)/host/zstd.o
	@mkdir -p $(@D)
	$(HOSTCC) -std=c11 -O1 -g $(WARN) -Wmissing-prototypes -Werror $(SAN) -I$(CORE)/include $(ZSTD_INC) -o $@ test/test_main.c $(PORTABLE) $(CORE_SRC) $(B)/host/zstd.o

$(B)/test_stage2: test/test_stage2.c $(PORTABLE) $(HEADERS) $(B)/host/zstd.o
	@mkdir -p $(@D)
	$(HOSTCC) -std=c11 -O1 -g $(WARN) -Wmissing-prototypes -Werror $(SAN) -I$(CORE)/include $(ZSTD_INC) -o $@ test/test_stage2.c $(PORTABLE) $(CORE_SRC) $(B)/host/zstd.o

host-tools: $(B)/host/unsparse

$(B)/host/zstd.o: $(ZSTD)
	@mkdir -p $(@D)
	$(HOSTCC) $(ZSTDFLAGS) $(ZSTD_INC) -c -o $@ $<

$(B)/host/unsparse: test/unsparse_host.c src/sparse.c src/sparse.h $(B)/host/zstd.o
	$(HOSTCC) -std=c11 -O2 $(WARN) -Werror $(ZSTD_INC) -o $@ test/unsparse_host.c src/sparse.c $(B)/host/zstd.o

linux: $(B)/linux/gk3l

$(B)/linux/gk3l: $(PORTABLE) $(LINUX_SRC) $(CORE_SRC) $(HEADERS) $(ZSTD) linux/build.sh
	GK3W_VERSION=$(GK3W_VERSION) sh linux/build.sh $@ $(HOSTCC)

win-x64: $(B)/x64/gk3w.exe
win-arm64: $(B)/arm64/gk3w.exe

$(B)/x64/zstd.o: $(ZSTD)
	@mkdir -p $(@D)
	$(LLVM_MINGW)/bin/x86_64-w64-mingw32-clang $(ZSTDFLAGS) $(ZSTD_INC) -c -o $@ $<

$(B)/arm64/zstd.o: $(ZSTD)
	@mkdir -p $(@D)
	$(LLVM_MINGW)/bin/aarch64-w64-mingw32-clang $(ZSTDFLAGS) $(ZSTD_INC) -c -o $@ $<

$(B)/x64/gk3w.exe: $(PORTABLE) $(WIN_SRC) $(CORE_SRC) $(HEADERS) $(B)/x64/zstd.o
	$(LLVM_MINGW)/bin/x86_64-w64-mingw32-clang $(WINFLAGS) -o $@ $(PORTABLE) $(WIN_SRC) $(CORE_SRC) $(B)/x64/zstd.o $(WINLIBS)

$(B)/arm64/gk3w.exe: $(PORTABLE) $(WIN_SRC) $(CORE_SRC) $(HEADERS) $(B)/arm64/zstd.o
	$(LLVM_MINGW)/bin/aarch64-w64-mingw32-clang $(WINFLAGS) -o $@ $(PORTABLE) $(WIN_SRC) $(CORE_SRC) $(B)/arm64/zstd.o $(WINLIBS)

mke2fs:
	bash mke2fs/build.sh x64
	bash mke2fs/build.sh arm64

mke2fs-align:
	bash mke2fs/test-align.sh

clean:
	rm -rf $(B)

sdboot:
	bash sdboot/fetch.sh
