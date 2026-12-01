#!/usr/bin/env python3
"""生成test_ramdisk.c用的lz4 legacy向量（test/vectors/ramdisk-rab.cpio.lz4）。

先按mkbootfs的写法拼一份recovery-as-boot结构的newc cpio（first_stage_ramdisk/与system/bin/recovery都在），
再用真正的lz4按构建系统的参数压缩（build/make/core/Makefile：lz4 -l -12 --favor-decSpeed）：
    python3 test/gen_ramdisk_vectors.py > /tmp/rab.cpio
    lz4 -l -12 --favor-decSpeed -f /tmp/rab.cpio test/vectors/ramdisk-rab.cpio.lz4
内容是确定的（固定种子），测试里按同样的规则再拼一遍，与解出来的逐字节比较。
system/bin/big里一段34000字节的随机数据重复两次，让匹配距离超过32 KiB（deflate的上限，lz4到65535）。"""
import sys


def rand_bytes(n, seed):
    # 与test_ramdisk.c的xs32相同的xorshift32，取每步的低8位
    x = seed
    out = bytearray()
    for _ in range(n):
        x ^= (x << 13) & 0xFFFFFFFF
        x ^= x >> 17
        x ^= (x << 5) & 0xFFFFFFFF
        out.append(x & 0xFF)
    return bytes(out)


def entries():
    big = rand_bytes(34000, 0x2545F491)
    text = b"".join(b"service gk3test%u /system/bin/true\n    oneshot\n" % i for i in range(300))
    return [
        ("first_stage_ramdisk", 0o40755, b""),
        ("first_stage_ramdisk/fstab.gaokun3", 0o100644, b"/dev/block/by-name/super /system ext4 ro wait,logical\n"),
        ("init", 0o100755, text),
        ("system", 0o40755, b""),
        ("system/bin", 0o40755, b""),
        ("system/bin/big", 0o100644, big + b"\x00" * 300 + big),
        ("system/bin/recovery", 0o100755, b"\x7fELF" + bytes(range(256)) * 4),
    ]


def newc(name, mode, data, ino):
    n = name.encode() + b"\x00"
    hdr = b"070701" + b"".join(b"%08x" % v for v in (ino, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(n), 0))
    out = hdr + n
    out += b"\x00" * (-len(out) % 4)
    out += data
    out += b"\x00" * (-len(out) % 4)
    return out


def main():
    out = b""
    ino = 300000
    for name, mode, data in entries():
        out += newc(name, mode, data, ino)
        ino += 1
    out += newc("TRAILER!!!", 0o755, b"", ino)
    out += b"\x00" * (-len(out) % 256)
    sys.stdout.buffer.write(out)


main()
