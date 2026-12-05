#!/usr/bin/env python3
"""按 regf 格式从零写一份注册表文件，给 btkeysync 的测试当输入。

故意不和 src/regf.c 共用任何代码：这里是写、那边是读，两边各自按格式文档实现，
再由 hivex（第三方实现）读一遍这里的产物作第三方见证（test/run.sh）。

用法：mkhive.py <输出文件> <场景>
"""
import struct
import sys

HBIN = 0x1000


class Hive:
    def __init__(self):
        self.buf = bytearray()

    def alloc(self, payload):
        size = (len(payload) + 4 + 7) & ~7
        # 单元不能跨 hbin；这里所有单元都远小于一个 hbin，放不下就从下一个 hbin 开头放。
        used = len(self.buf) % HBIN
        if used == 0 or used + size > HBIN:
            if used:
                self.buf += struct.pack('<i', HBIN - used) + bytes(HBIN - used - 4)
            start = len(self.buf)
            self.buf += b'hbin' + struct.pack('<II', start, HBIN) + bytes(20)
        off = len(self.buf)
        self.buf += struct.pack('<i', -size) + payload + bytes(size - 4 - len(payload))
        return off

    def patch(self, cell, at, fmt, *vals):
        struct.pack_into(fmt, self.buf, cell + 4 + at, *vals)

    def value(self, name, vtype, data, wide=False):
        if len(data) <= 4:
            size, ref = len(data) | 0x80000000, data.ljust(4, b'\0')
        else:
            size, ref = len(data), struct.pack('<I', self.alloc(data))
        raw = name.encode('utf-16le') if wide else name.encode('latin-1')
        return self.alloc(b'vk' + struct.pack('<HI4sIHH', len(raw), size, ref, vtype, 0 if wide else 1, 0) + raw)

    def key(self, name, node, parent, sk, root=False, list_kind='lh'):
        values, subkeys = node.get('values', []), node.get('keys', {})
        wide = node.get('wide', False)
        raw = name.encode('utf-16le') if wide else name.encode('latin-1')
        flags = (0 if wide else 0x20) | (0x0c if root else 0)
        off = self.alloc(b'nk' + struct.pack('<HQ15I2H', flags, 0, 0, parent, 0, 0, 0xffffffff, 0xffffffff,
                                             0, 0xffffffff, sk, 0xffffffff, 0, 0, 0, 0, 0, len(raw), 0) + raw)
        if values:
            offs = [self.value(*v) for v in values]
            self.patch(off, 36, '<II', len(offs), self.alloc(struct.pack('<%dI' % len(offs), *offs)))
        if subkeys:
            names = sorted(subkeys, key=str.upper)
            kids = [self.key(n, subkeys[n], off, sk, list_kind=subkeys[n].get('list', 'lh')) for n in names]
            self.patch(off, 20, '<I', len(kids))
            self.patch(off, 28, '<I', self.subkey_list(list_kind, names, kids))
        return off

    def subkey_list(self, kind, names, kids):
        if kind == 'lh':
            def h(n):
                x = 0
                for c in n.upper():
                    x = (x * 37 + ord(c)) & 0xffffffff
                return x
            body = b''.join(struct.pack('<II', k, h(n)) for n, k in zip(names, kids))
        elif kind == 'lf':
            body = b''.join(struct.pack('<I4s', k, n.encode('latin-1')[:4].ljust(4, b'\0')) for n, k in zip(names, kids))
        elif kind == 'li':
            body = struct.pack('<%dI' % len(kids), *kids)
        elif kind == 'ri':
            # 大键在真实文件里是 ri → 若干 lh；这里一分为二。
            mid = (len(kids) + 1) // 2
            parts = [self.subkey_list('lh', names[:mid], kids[:mid]), self.subkey_list('li', names[mid:], kids[mid:])]
            return self.alloc(b'ri' + struct.pack('<H2I', 2, *parts))
        return self.alloc(kind.encode() + struct.pack('<H', len(kids)) + body)

    def build(self, tree, dirty=False):
        # 一个被所有键共用的安全描述符：hivex 加键时要给它的引用计数加一。
        sd = struct.pack('<BBHIIII', 1, 0, 0x8000, 0, 0, 0, 0)
        sk = self.alloc(bytes(4 + 16) + sd)
        root = self.key('ROOT', tree, 0xffffffff, sk, root=True)
        self.patch(sk, 0, '<2sHIIII', b'sk', 0, sk, sk, 1, len(sd))
        used = len(self.buf) % HBIN
        if used:
            self.buf += struct.pack('<i', HBIN - used) + bytes(HBIN - used - 4)
        base = bytearray(HBIN)
        struct.pack_into('<4sIIQIIIIIII', base, 0, b'regf', 2 if dirty else 1, 1, 0, 1, 3, 0, 1, root, len(self.buf), 1)
        csum = 0
        for (w,) in struct.iter_unpack('<I', bytes(base[:508])):
            csum ^= w
        csum = {0xffffffff: 0xfffffffe, 0: 1}.get(csum, csum)
        struct.pack_into('<I', base, 508, csum)
        return bytes(base) + bytes(self.buf)


BIN, DWORD, QWORD = 3, 4, 11
h2b = bytes.fromhex


def dword(n):
    return struct.pack('<I', n)


def le_device(ltk, rand, ediv, addr_type=None, irk=None, wide=False):
    values = [('LTK', BIN, h2b(ltk)), ('KeyLength', DWORD, dword(16)), ('ERand', QWORD, h2b(rand)),
              ('EDIV', DWORD, dword(ediv))]
    if addr_type is not None:
        values.append(('AddressType', DWORD, dword(addr_type)))
    if irk:
        values.append(('IRK', BIN, h2b(irk)))
    return {'values': [v + (wide,) for v in values], 'wide': wide}


def system(adapters, devices, current=1, dirty_set=None):
    params = {'keys': {'Keys': {'keys': adapters, 'list': 'li'}, 'Devices': {'keys': devices}}}
    # 夹几个无关的服务，让 Services 的子键列表走 ri。
    services = {'BTHPORT': {'keys': {'Parameters': params}}, 'ACPI': {}, 'Tcpip': {}, 'bthusb': {}, 'zzz': {}}
    tree = {'keys': {
        'Select': {'values': [('Current', DWORD, dword(current)), ('Default', DWORD, dword(current))]},
        'ControlSet%03d' % current: {'keys': {'Services': {'keys': services, 'list': 'ri'}}, 'list': 'lf'},
    }}
    if dirty_set:
        tree['keys']['ControlSet002'] = dirty_set
    return tree


OURS, OTHER = '3cb233b359a7', '001a7dda7113'

SCENARIOS = {
    # 本机适配器下：耳机（经典）、鼠标（低功耗、随机地址、有 IRK）、键盘（经典 + 低功耗）、缺地址类型的笔；
    # 另一个适配器（USB 蓝牙棒）下还有一副耳机。
    'base': lambda: system({
        OURS: {
            'values': [('a0b1c2d3e4f5', BIN, h2b('000102030405060708090a0b0c0d0e0f')),
                       ('AABBCC001122', BIN, h2b('f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff')),
                       ('MasterIRK', BIN, bytes(16)), ('a0b1c2d3e4f6', BIN, b'short')],
            'keys': {
                'd1d2d3d4d5d6': le_device('101112131415161718191a1b1c1d1e1f', '8877665544332211', 0x1234, 1,
                                          '202122232425262728292a2b2c2d2e2f'),
                'aabbcc001122': le_device('303132333435363738393a3b3c3d3e3f', '0000000000000000', 0, 0, wide=True),
                '0c0d0e0f0a0b': le_device('404142434445464748494a4b4c4d4e4f', '0102030405060708', 7),
            }},
        OTHER: {'values': [('a0b1c2d3e4f5', BIN, h2b('ffffffffffffffffffffffffffffffff'))]},
    }, {
        'a0b1c2d3e4f5': {'values': [('Name', BIN, 'WH-1000XM4\0'.encode())]},
        'd1d2d3d4d5d6': {'values': [('Name', BIN, 'MX Anywhere 3\0'.encode())]},
        'aabbcc001122': {'values': [('Name', BIN, '键盘\0'.encode())]},
    }),
    # Select\Current 指向 2：ControlSet001 里那份必须被忽略。
    'set2': lambda: {'keys': {
        'Select': {'values': [('Current', DWORD, dword(2))]},
        'ControlSet001': {'keys': {'Services': {'keys': {'BTHPORT': {'keys': {'Parameters': {'keys': {'Keys': {'keys': {
            OURS: {'values': [('a0b1c2d3e4f5', BIN, bytes(16))]}}}}}}}}}}},
        'ControlSet002': {'keys': {'Services': {'keys': {'BTHPORT': {'keys': {'Parameters': {'keys': {'Keys': {'keys': {
            OURS: {'values': [('a0b1c2d3e4f5', BIN, h2b('000102030405060708090a0b0c0d0e0f'))]}}}}}}}}}}},
    }},
    # 耳机在 Windows 里重新配对过。
    'repaired': lambda: system({
        OURS: {'values': [('a0b1c2d3e4f5', BIN, h2b('99999999999999999999999999999999'))]},
    }, {}),
    'nobt': lambda: {'keys': {'Select': {'values': [('Current', DWORD, dword(1))]}, 'ControlSet001': {}}},
}

if __name__ == '__main__':
    out, name = sys.argv[1], sys.argv[2]
    with open(out, 'wb') as f:
        f.write(Hive().build(SCENARIOS[name](), dirty=name == 'set2'))
