#!/usr/bin/env bash
# btkeysync 的主机测试。期望值都是手写的字面量，不从被测程序的输出里取。
#   用法：test/run.sh <btkeysync 可执行文件> <临时目录>
# 装了 hivex（hivexsh）就多做一轮第三方对拍，没装跳过。
set -euo pipefail
BIN=$1 T=$2
HERE=$(cd "$(dirname "$0")" && pwd)
rm -rf "$T" && mkdir -p "$T"
fails=0

expect() { # <名字> <期望文件> <实际文件>
    if diff -u "$2" "$3" > "$T/diff.txt"; then echo "ok   $1"; else echo "FAIL $1"; cat "$T/diff.txt"; fails=$((fails + 1)); fi
}
hive() { python3 "$HERE/mkhive.py" "$T/$1.hive" "$1"; }

for s in base set2 repaired nobt; do hive $s; done

# —— 1. 提取 ——
cat > "$T/dump.want" <<'X'
adapter 00:1a:7d:da:71:13 device a0:b1:c2:d3:e4:f5 name "WH-1000XM4"
  link_key ffffffffffffffffffffffffffffffff
adapter 3c:b2:33:b3:59:a7 device a0:b1:c2:d3:e4:f5 name "WH-1000XM4"
  link_key 000102030405060708090a0b0c0d0e0f
adapter 3c:b2:33:b3:59:a7 device aa:bb:cc:00:11:22 name "键盘"
  link_key f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff
  ltk 303132333435363738393a3b3c3d3e3f
  rand 0000000000000000
  ediv 0 key_len 16 addr_type 0
adapter 3c:b2:33:b3:59:a7 device 0c:0d:0e:0f:0a:0b name ""
  ltk 404142434445464748494a4b4c4d4e4f
  rand 0102030405060708
  ediv 7 key_len 16 addr_type -1
adapter 3c:b2:33:b3:59:a7 device d1:d2:d3:d4:d5:d6 name "MX Anywhere 3"
  ltk 101112131415161718191a1b1c1d1e1f
  rand 8877665544332211
  ediv 4660 key_len 16 addr_type 1
  irk 202122232425262728292a2b2c2d2e2f
X
"$BIN" dump "$T/base.hive" > "$T/dump.got"
expect "dump: classic, LE, dual-mode, two adapters" "$T/dump.want" "$T/dump.got"

printf 'adapter 3c:b2:33:b3:59:a7 device a0:b1:c2:d3:e4:f5 name ""\n  link_key 000102030405060708090a0b0c0d0e0f\n' > "$T/set2.want"
"$BIN" dump "$T/set2.hive" > "$T/set2.got" 2> "$T/set2.err"
expect "dump: follows Select\\Current" "$T/set2.want" "$T/set2.got"
grep -q "transaction log" "$T/set2.err" && echo "ok   dump: warns about a dirty hive" || { echo "FAIL dirty warning"; fails=$((fails + 1)); }

: > "$T/empty"
"$BIN" dump "$T/nobt.hive" > "$T/nobt.got"
expect "dump: hive without Bluetooth keys" "$T/empty" "$T/nobt.got"

# —— 2. 合并 ——
# Android 这边原有：一台只在 Android 配过的设备；键盘有一份旧的低功耗配对（要被整套换掉，别的属性留着）。
cat > "$T/conf" <<'X'
[Info]
TimeCreated = 2026-12-05 00:06:01

[Adapter]
Address = 3c:b2:33:b3:59:a7
LE_LOCAL_KEY_IRK = 00112233445566778899aabbccddeeff

[11:22:33:44:55:66]
Name = Android only
DevType = 1
LinkKey = 5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a
LinkKeyType = 5

[aa:bb:cc:00:11:22]
Name = Old keyboard name
DevType = 2
AddrType = 1
LE_KEY_PENC = 00000000000000000000000000000000000000000000000000000110
LE_KEY_LENC = 0000000000000000000000000000000000000110
Service = 00001812-0000-1000-8000-00805f9b34fb

X
cat > "$T/conf.want" <<'X'
[Info]
TimeCreated = 2026-12-05 00:06:01

[Adapter]
Address = 3c:b2:33:b3:59:a7
LE_LOCAL_KEY_IRK = 00112233445566778899aabbccddeeff

[11:22:33:44:55:66]
Name = Android only
DevType = 1
LinkKey = 5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a5a
LinkKeyType = 5

[aa:bb:cc:00:11:22]
Name = Old keyboard name
DevType = 3
AddrType = 0
Service = 00001812-0000-1000-8000-00805f9b34fb
LinkKey = fffefdfcfbfaf9f8f7f6f5f4f3f2f1f0
LinkKeyType = 4
PinLength = 0
LE_KEY_PENC = 303132333435363738393a3b3c3d3e3f000000000000000000000110

[a0:b1:c2:d3:e4:f5]
LinkKey = 0f0e0d0c0b0a09080706050403020100
LinkKeyType = 4
PinLength = 0
DevType = 1
Name = WH-1000XM4

[d1:d2:d3:d4:d5:d6]
LE_KEY_PENC = 101112131415161718191a1b1c1d1e1f887766554433221134120110
LE_KEY_PID = 202122232425262728292a2b2c2d2e2f01d1d2d3d4d5d6
AddrType = 1
DevType = 2
Name = MX Anywhere 3

X
cp "$T/conf" "$T/conf.le"
"$BIN" merge --le "$T/base.hive" "$T/conf.le" "$T/state.le" > "$T/merge1.got"
echo "imported 3 unchanged 0 other_adapter 1 unsupported 1" > "$T/merge1.want"
expect "merge --le: summary" "$T/merge1.want" "$T/merge1.got"
expect "merge --le: config" "$T/conf.want" "$T/conf.le"

cp "$T/conf.le" "$T/conf.le.1"; cp "$T/state.le" "$T/state.le.1"
"$BIN" merge --le "$T/base.hive" "$T/conf.le" "$T/state.le" > "$T/merge2.got"
echo "imported 0 unchanged 3 other_adapter 1 unsupported 1" > "$T/merge2.want"
expect "merge again: nothing to do" "$T/merge2.want" "$T/merge2.got"
expect "merge again: config untouched" "$T/conf.le.1" "$T/conf.le"
expect "merge again: state untouched" "$T/state.le.1" "$T/state.le"

# 用户在 Android 里重新配对了耳机、忘记了鼠标：Windows 那边没变，两样都不许动。
python3 - "$T/conf.le" <<'X'
import re, sys
s = open(sys.argv[1]).read()
s = s.replace('LinkKey = 0f0e0d0c0b0a09080706050403020100', 'LinkKey = 77777777777777777777777777777777')
s = re.sub(r'\[d1:d2:d3:d4:d5:d6\]\n(.+\n)+\n', '', s)
open(sys.argv[1], 'w').write(s)
X
cp "$T/conf.le" "$T/conf.le.2"
"$BIN" merge --le "$T/base.hive" "$T/conf.le" "$T/state.le" > /dev/null
expect "Android-side re-pair and forget survive" "$T/conf.le.2" "$T/conf.le"

# 之后耳机又在 Windows 里重新配对：这回要导入。
"$BIN" merge --le "$T/repaired.hive" "$T/conf.le" "$T/state.le" > "$T/merge3.got"
echo "imported 1 unchanged 0 other_adapter 0 unsupported 0" > "$T/merge3.want"
expect "Windows-side re-pair: summary" "$T/merge3.want" "$T/merge3.got"
sed 's/LinkKey = 77777777777777777777777777777777/LinkKey = 99999999999999999999999999999999/' "$T/conf.le.2" > "$T/conf.le.3"
expect "Windows-side re-pair: key replaced" "$T/conf.le.3" "$T/conf.le"

# 不带 --le：只导经典蓝牙。
cp "$T/conf" "$T/conf.cl"
"$BIN" merge "$T/base.hive" "$T/conf.cl" "$T/state.cl" > "$T/merge4.got"
echo "imported 2 unchanged 0 other_adapter 1 unsupported 3" > "$T/merge4.want"
expect "merge without --le: summary" "$T/merge4.want" "$T/merge4.got"
if grep -q "LE_KEY_PID\|d1:d2:d3" "$T/conf.cl" || ! grep -q "LE_KEY_LENC" "$T/conf.cl"; then
    echo "FAIL merge without --le touched LE keys"; fails=$((fails + 1))
else
    echo "ok   merge without --le leaves LE keys alone"
fi

# 属主和权限照搬。
[ "$(stat -f %Lp "$T/conf.le" 2>/dev/null || stat -c %a "$T/conf.le")" = "$(stat -f %Lp "$T/conf" 2>/dev/null || stat -c %a "$T/conf")" ] \
    && echo "ok   mode preserved" || { echo "FAIL mode"; fails=$((fails + 1)); }

# 蓝牙没启动过（没有本机地址）：不写任何东西。
printf '[Info]\nTimeCreated = x\n\n' > "$T/conf.new"; cp "$T/conf.new" "$T/conf.new.0"
if "$BIN" merge "$T/base.hive" "$T/conf.new" "$T/state.new" 2> /dev/null; then echo "FAIL no adapter address"; fails=$((fails + 1)); fi
expect "no adapter address: config untouched" "$T/conf.new.0" "$T/conf.new"

# —— 3. 损坏的文件不许让解析器越界（ASan / UBSan 构建，崩溃的退出码不是 0 / 1）——
python3 - "$BIN" "$T" <<'X'
import random, subprocess, sys
exe, t = sys.argv[1:]
good = open(t + '/base.hive', 'rb').read()
random.seed(1)
cases = [good[:n] for n in (0, 4, 4095, 4096, 4128, 5000, 8191)]
for _ in range(400):
    b = bytearray(good)
    for _ in range(random.randint(1, 8)):
        b[random.randrange(4096, len(b))] = random.randrange(256)
    cases.append(bytes(b))
for i, c in enumerate(cases):
    open(t + '/fuzz.hive', 'wb').write(c)
    r = subprocess.run([exe, 'dump', t + '/fuzz.hive'], capture_output=True)
    if r.returncode not in (0, 1):
        open(t + '/crash.hive', 'wb').write(c)
        sys.exit('FAIL corrupted hive #%d crashed the parser:\n%s' % (i, r.stderr.decode()[-2000:]))
print('ok   %d corrupted hives handled' % len(cases))
X

# —— 4. 第三方对拍：hivex 读得出我们生成的文件；hivex 写出来的单元我们读得出 ——
if command -v hivexsh > /dev/null; then
    cp "$T/base.hive" "$T/hx.hive"
    printf '%s\n' 'cd ControlSet001\Services\BTHPORT\Parameters\Keys\3cb233b359a7' lsval | hivexsh "$T/hx.hive" > "$T/hx.got"
    grep -q '"a0b1c2d3e4f5"=hex(3):00,01,02,03,04,05,06,07,08,09,0a,0b,0c,0d,0e,0f' "$T/hx.got" \
        && echo "ok   hivex reads the generated hive" || { echo "FAIL hivex read"; fails=$((fails + 1)); }
    printf '%s\n' 'cd ControlSet001\Services\BTHPORT\Parameters\Keys\3cb233b359a7' \
        'add e0e1e2e3e4e5' 'cd e0e1e2e3e4e5' 'setval 3' \
        LTK 'hex:3:50,51,52,53,54,55,56,57,58,59,5a,5b,5c,5d,5e,5f' \
        EDIV 'dword:0x0000abcd' ERand 'hex:11:01,00,00,00,00,00,00,80' commit | hivexsh -w "$T/hx.hive"
    printf 'adapter 3c:b2:33:b3:59:a7 device e0:e1:e2:e3:e4:e5 name ""\n  ltk 505152535455565758595a5b5c5d5e5f\n  rand 0100000000000080\n  ediv 43981 key_len 0 addr_type -1\n' > "$T/hx.want"
    "$BIN" dump "$T/hx.hive" | grep -A3 "device e0:e1" > "$T/hx.dump" || true
    expect "reads cells written by hivex" "$T/hx.want" "$T/hx.dump"
else
    echo "skip hivex cross-check (hivexsh not installed)"
fi

[ $fails = 0 ] && echo "ALL PASS" || { echo "$fails FAILED"; exit 1; }
