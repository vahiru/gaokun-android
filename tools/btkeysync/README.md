# btkeysync：把 Windows 里的蓝牙配对带进 Android

双系统的两边现在用同一个蓝牙地址（出厂地址，`gk3boot.efi` 从 DPP 分区读出来填进设备树，见 `docs/dev/android-bringup.md`）。
地址相同以后，外设分不出对面是哪个系统：只要两边手里的密钥一样，在 Windows 里配过对的键鼠、耳机到 Android 下可以直接连。
这个工具做的就是「让密钥一样」的那一步 —— 只读 Windows 的注册表文件，把里面的配对密钥并进 Android 的 `bt_config.conf`。**单向：Windows → Android，不写 Windows 分区。**

状态：**核心逻辑完成、有主机测试；还没有接进开机流程，也还没有用真实的 Windows 注册表和真实外设验证过。**

## 用法

```
btkeysync dump  <SYSTEM 注册表文件>
btkeysync merge [--le] <SYSTEM 注册表文件> <bt_config.conf> <状态文件>
```

注册表文件是 Windows 分区上的 `Windows\System32\config\SYSTEM`。`merge` 要在蓝牙协议栈没运行时做（协议栈启动时读一次配置，之后只拿内存里的那份整份写回，中途改文件会被覆盖）。

## 两边的格式

| | Windows（`ControlSetNNN\Services\BTHPORT\Parameters\Keys\<本机地址>`） | Android（`bt_config.conf` 的 `[设备地址]` 节） |
|---|---|---|
| 经典蓝牙 | 值 `<设备地址>` = 16 字节链路密钥，HCI 传输顺序 | `LinkKey` = **逆序**的十六进制；必须同时有 `LinkKeyType`，否则不算已配对（`btif_storage.cc` 的 `btif_in_fetch_bonded_device`） |
| 低功耗 | 子键 `<设备地址>`：`LTK`、`ERand`、`EDIV`、`KeyLength`、`IRK`、`AddressType` | `LE_KEY_PENC` = `tBTM_LE_PENC_KEYS`（ltk、rand、ediv、sec_level、key_size）；`LE_KEY_PID` = `tBTM_LE_PID_KEYS`（irk、地址类型、地址）；`AddrType` |

`NNN` 取 `Select\Current`。Android 一侧的字段名、结构体布局和字节顺序都是从 crDroid 13 的 `packages/modules/Bluetooth/system` 源码里读出来的；
经典蓝牙的逆序来自 `btsnd_hcic_link_key_req_reply` 用的 `ARRAY16_TO_STREAM`，低功耗的 `btsnd_hcic_ble_start_enc` 用的是不逆序的 `ARRAY_TO_STREAM`。

## 合并策略

外设对同一个主机地址只记最后一次配对的密钥，所以不能每次开机都拿 Windows 的去覆盖 —— 用户在 Android 里重新配对过的设备，过期的是 Windows 那份。

状态文件记下每台设备上次导入时 Windows 密钥的指纹：

* Windows 里的密钥是新的或变了（新配对、重新配对）⇒ 导入，覆盖 Android 这边同一台设备的密钥，其余属性（名字、服务列表）留着；
* 没变 ⇒ 不碰配置。于是 Android 里重新配对的结果不会被冲掉，Android 里「忘记」的设备也不会下次开机又回来；
* 配对记在另一个本机地址名下（比如 USB 蓝牙适配器）⇒ 跳过，那把密钥在本机地址上用不了。

反方向没有做：在 Android 里重新配对过的设备，回到 Windows 要在 Windows 里再配一次。

## 已知的没验证

* **Windows 的字段是照公开资料（bt-dualboot、bt-keys-sync）写的，没见过这台机器的真实注册表。** 特别是低功耗的 `AddressType`、`IRK` 的字节顺序。所以低功耗导入放在 `--le` 后面，默认不做。
* 低功耗设备如果按「可解析私有地址」认主机，还需要两边的本机 IRK 一致（`[Adapter]` 的 `LE_LOCAL_KEY_IRK`）；工具现在不动本机 IRK。
* `LinkKeyType` Windows 不保存，一律写 4（未认证的组合密钥）。要求 MITM 保护的服务会因此触发重新配对。
* 实机上只验证到「协议栈把导入的三台合成设备认成已配对、类型和名字都对」（2026-12-05，1.0.0 用户空间）；密钥对不对要真实外设才知道。
* 注册表文件带未落盘的事务日志（Windows 没正常关机、或开着快速启动休眠）时读到的可能是旧内容，工具只报警告。

## 测试

```
make test
```

`test/mkhive.py` 独立按格式写出注册表文件（不和 `src/regf.c` 共用代码），`test/run.sh` 里的期望值都是手写的字面量。
装了 hivex（`brew install hivex`）会多做两项第三方对拍：hivex 读得出我们生成的文件、我们读得出 hivex 写的单元。另有四百份随机损坏的文件在 ASan / UBSan 下跑一遍，解析器不许越界。
