# Known limitations and unsupported features

[**中文 → known-limitations.zh-CN.md**](known-limitations.zh-CN.md) · [FAQ](FAQ.md) · [Installing](INSTALL.md)

This system runs on a machine that has no vendor Android support at all. Below is what you should know before installing: some items are deliberate trade-offs, some are features not finished yet, and some are limits of the machine itself.

Each entry follows the same format: **Symptom** (what you will run into), **Cause**, and **What to do** (for now). Problems specific to one release are in that release's [release notes](relnotes/).

## 1. Security and privacy (please read this part first)

### The system is signed with AOSP's public test keys
* **Symptom**: nothing visible. The `release-keys` shown in the build information is only a label.
* **Cause**: the system, system apps and OTA packages are signed with the test keys published in the AOSP source, whose private keys anyone can download. So anyone can build an OTA package this machine will accept, or an app that runs with system privileges. The machine's security therefore depends on the download channel being trustworthy, and on you not installing "system components" from unknown sources.
* **What to do**:
  * Update only through System update in Settings, or from this project's GitHub release pages.
  * Do not install APKs or zip files that someone sends you as a "system patch" or "system component".
  * On a fresh install, the installer checks `install-artifacts.sha256` before writing to the disk; please do not skip this.

### User data is not encrypted
* **Symptom**: the screen lock only stops others from using the machine directly; it does not stop them from reading its data.
* **Cause**: the user data partition is an unencrypted ext4 file system. Secure Boot must be disabled, so plugging in any Linux USB drive (the Live installer included) reads the disk. Whoever has the machine can read photos, chat histories, browser logins, Wi-Fi passwords and everything else.
* **What to do**:
  * Treat this machine as one whose data anyone holding it can read, and do not keep sensitive material on it.
  * Before selling it, sending it for repair or lending it out, erase your data with "Reinstall Android" in the Live installer; see the [FAQ](FAQ.md#erasing-your-data).
  * If file-based encryption is added later, enabling it will require wiping data and reinstalling; it cannot arrive through a system update.

### Root is built into the kernel (KernelSU / BakaSU)
* **Symptom**: the kernel has KernelSU (the BakaSU fork, formerly ReSukiSU) built in. Some banking and payment apps and games with anti-cheat may detect it, warn that the device is at risk, or refuse to run.
* **Cause**: developing and troubleshooting need root, so release builds keep it. Which apps get root is decided by the BakaSU manager: only apps you have approved there get it; without the manager installed, no app can get it.
* **What to do**:
  * If you do not need root, do not grant it to any app in the manager.
  * Once you grant root to Shell in the manager, any computer you have authorized for USB or wireless debugging can obtain root via `adb shell su` (release builds do not support `adb root`). Do not grant root to Shell unless you need it, only authorize computers you trust, and disable USB and wireless debugging when not in use.
  * There is no build without root yet, and the kernel's root support cannot be disabled.
  * In smoke tests, *Delta Force* and *Strinova*, which use ACE anti-cheat, run normally, but playing games that use ACE or other anti-cheat frameworks still carries a risk of account bans; banking and payment apps have not been tested systematically yet, and feedback is welcome.

### SELinux is enforcing; hand-partitioned disks may need their EFI partition renamed
* **Symptom**: nothing visible on most machines. But if you partitioned the disk yourself and the EFI partition's GPT partition name is neither `esp` nor `EFI system partition`, system updates and slot switching fail.
* **Cause**: the system runs with SELinux in enforcing mode, which serves as the second layer of Android's app sandbox. The policy only lets the update and boot control components open the EFI partition by these two names: `esp` is the name the installer gives it when erasing the whole disk, and `EFI system partition` is the name Windows gives it, which is what dual boot uses.
* **What to do**:
  * If your EFI partition has a different name, rename it once from any Linux (for example the Live installer's terminal: press Ctrl+Alt+F2 and log in as root, no password needed): `sgdisk -c <N>:esp /dev/nvme0n1`, where N is the EFI partition's number. UEFI only looks at the partition type, so renaming has no side effects.
  * If something fails due to a permission denial, please report it, grant root to Shell in the BakaSU manager, and attach the output of `adb shell su -c dmesg | grep avc`.

### The boot chain is unlocked, and system partitions are not verified
* **Symptom**: nothing checks at boot whether the system has been modified, and Play Integrity cannot pass (see "Not Google-certified" below).
* **Cause**: this machine boots through UEFI and systemd-boot, Secure Boot must be disabled, the kernel is not signed, and dm-verity is not enabled. This open boot chain is exactly what makes it possible to install other systems on the machine.
* **What to do**: there is no way around it; it is the precondition for running Android on this machine.

### Apps are told a kernel version that is not the real one
* **Symptom**: by default, regular apps read a spoofed kernel version (`6.6.30-android15-8-g0a4d3c12b3`, formatted after Android 15's common kernel), while the system actually runs mainline Linux 7.4 with this project's patches. The kernel version shown in Settings and `uname -r` in `adb shell` both report the real version.
* **Cause**: some apps' environment checks only accept the version numbers of Android's common kernels. Only the version string read by non-system apps is changed; the kernel itself, its build-time version and module checks are untouched. This is a deliberate disguise, which is why it is listed here.
* **What to do**: you can disable or change it under Settings → System → Kernel version spoofing (or MateBook E Go settings); changes take effect after a restart. Please do not use "Install" or LKM patching in the BakaSU manager: BakaSU is already built into this kernel.

## 2. Unsupported or incomplete features

### "Erase all data" in Settings has not been tested
* **Symptom**: "Erase all data (factory reset)" in Settings is carried out by Android recovery after a restart, but this has not been tested on a real machine, so there is no guarantee that your data is fully erased.
* **Cause**: Android recovery previously could not start on this machine. It is now installed together with the boot image and started by the boot manager when needed; this combination has not been tested on a real machine yet.
* **What to do**: erase your data with "Reinstall Android" in the Live installer, which wipes user data by default; see the [FAQ](FAQ.md#erasing-your-data).

### File transfer over USB: no prompt, and USB 2.0 speed only
* **Symptom**: when connected to a computer, the tablet does not show the "USB usage" notification. To transfer files, choose "File transfer" or "PTP" in Settings → Connected devices → USB; a portable device called "MateBook E Go" then appears on the computer. The same page offers "USB tethering" and "MIDI". Transfers only reach USB 2.0 speed, about 30 MB/s.
* **Cause**: the keyboard cover's connector appears to the system as a permanently attached USB keyboard, and Android hides the USB connection notification when it sees such a device. The USB-C port next to the power button only runs at USB 2.0 speed when connected to a computer.
* **What to do**: choose "File transfer" in Settings as above. The tablet does not enter standby while connected to a computer, so transfers continue with the screen off; please unplug the cable when you are done.

### Fingerprint payment does not work in some apps
* **Symptom**: fingerprint enrolment, screen unlock, and in-app fingerprint verification (for example signing in or unlocking a password manager) work on both Goodix and FocalTech sensors, but fingerprint payment in WeChat Pay, Alipay and similar apps does not work, and some banking apps may still refuse fingerprint sign-in. On machines with a FocalTech sensor, pixel-pitch calibration has not been done yet, so enrolment may require more touches than usual.
* **Cause**: fingerprint matching runs in a normal system service rather than in the processor's secure environment (TEE), and the Android key store on this device is also implemented in software. Fingerprint payment in WeChat Pay, Alipay and similar apps relies on keys that the device manufacturer places in the TEE, and some banking apps do not accept a key store that is not backed by hardware. The pixel-pitch scale for FocalTech sensors has not been measured on real captures yet.
* **What to do**: use your password or PIN for payments in these apps. If recognition is poor on a FocalTech machine, unlock with a PIN or password for now and let us know in an issue.

### The stylus does not support the first-generation M-Pencil
* **Symptom**: the second- and third-generation M-Pencil support pressure, hover, tilt and double-tap on the side; the first-generation M-Pencil does not work.
* **Cause**: the stylus signal comes from the touchscreen's second controller chip, whose driver was reverse-engineered by a community contributor; the first-generation pen uses a different protocol that the driver does not support.
* **What to do**: if a second- or third-generation pen does not work properly, please open an issue and attach the output of `adb shell getevent -pl`.

### Location mostly does not work
* **Symptom**: maps, weather, delivery and ride-hailing apps cannot get a location, or stay on "locating".
* **Cause**: this machine has no GPS. Network location is provided by Google Play services and is unavailable in mainland China, where Google cannot be reached.
* **What to do**:
  * Choose your city manually in weather and similar apps.
  * Chinese apps with their own location services (for example map apps using Wi-Fi positioning) may work; this has not been tested yet.
  * Use a phone for navigation.

### DRM-protected video cannot be played
* **Symptom**: Netflix, Disney+, Prime Video and similar services cannot play their content and report a DRM error or that the device is not supported. Some members-only or licensed content in Chinese video apps may be affected too; this has not been tested yet.
* **Cause**: the system has no DRM module. Widevine is a closed-source Google component that requires licensing and certification, which this project cannot ship.
* **What to do**: please watch such content on another device.

### Headset microphones in calls are not yet fully tested
* **Symptom**: Bluetooth headset calls are supported (over the HFP software data path), but real calling apps such as WeChat voice calls or online meetings, CVSD-only narrowband headsets, and switching audio back to the tablet from the headset mid-call have not been tested yet; the microphone of a 3.5 mm wired headset has also not been tested yet.
* **Cause**: the tablet's sound card has no PCM/I2S link to the Bluetooth chip for hardware SCO offload, so Bluetooth calls use the software data path; more hardware testing is still needed across headset models and calling apps.
* **What to do**: if you run into silence, noise or routing issues during Bluetooth calls or wired headset recording, please open an issue with logs (see the [FAQ](FAQ.md#when-android-starts)); for urgent calls, switch back to the tablet's built-in speakers and microphones.

### Messages from some apps are delayed in standby
* **Symptom**: once the screen is off and the machine is in standby, apps that use Google's push service (FCM) can wake the system and deliver messages on time; new messages from apps that do not use FCM, such as WeChat and QQ, only arrive at the system's next scheduled wake-up or when you turn the screen on, usually one or two minutes late, occasionally around three. Wi-Fi stays connected during standby, so there is no need to reconnect after waking.
* **Cause**: Chinese apps have no vendor push channel on this system, so they can only fetch messages from their servers when the system is awake.
* **What to do**: when you need messages on time, keep the screen on, or receive them on a phone.

### Not Google-certified
* **Symptom**: the Play Store says "This device isn't Play Protect certified", and some apps cannot be installed. Apps that depend on Play Integrity (for example Google Wallet and some banking apps outside China) cannot be used.
* **Cause**: this system is not on Google's list of certified devices. Play Integrity also requires a locked boot chain and a system signed by Google, which this machine cannot provide.
* **What to do**: register the device once as described in the [install guide](INSTALL.md#this-device-isnt-play-protect-certified), and the Play Store works normally. There is no way around Play Integrity.

### Google apps are built in, and there is no Chinese app store
* **Symptom**: where Google cannot be reached, the Play Store and Google services do not work, and Google services keep trying to connect in the background; the power cost of this has not been measured. The system has no Chinese app store.
* **Cause**: this project only releases builds with Google apps.
* **What to do**: download APKs with a browser from the apps' official websites or the web versions of Chinese app stores.

### Showing app pages side by side is experimental
* **Symptom**: with Settings → Apps → Force activity embedding (experimental) (also accessible from MateBook E Go settings) enabled for an app:
  * WeChat opens chats from its Chats list on the left, inside its main screen; pages opened from elsewhere, such as Contacts, open on the right.
  * A video played full screen from the left-hand page, or in a full-screen mode that does not switch to landscape, stays within its side of the screen.
  * When an app requests a permission, the permission dialog may be partly covered by the right-hand page.
* **Cause**: the split layouts come with the apps, and WeChat opens chats on the right only on devices it recognizes. A side is expanded to the full screen only when the right-hand page switches to landscape.
* **What to do**: in apps whose divider can be dragged to the edge of the screen, drag it there to show one page in full screen. Otherwise disable the option for the app.

### Wi-Fi Direct limitations
* **Symptom**:
  * Wi-Fi Direct cannot be used while the hotspot is enabled, and turning on the hotspot ends an existing Wi-Fi Direct connection.
  * In some countries and regions, groups created by the tablet cannot use the 5 GHz band, which may lower the speed.
  * After the tablet restarts, other devices may not be able to reconnect using a group they saved earlier; this has not been tested yet.
* **Cause**: the system does not yet support the hotspot and Wi-Fi Direct at the same time. In some countries and regions, the Wi-Fi firmware does not allow the tablet to start its own network on 5 GHz channels. The tablet's Wi-Fi Direct device address changes at every startup.
* **What to do**: disable the hotspot before using Wi-Fi Direct. If another device cannot reconnect after the tablet restarts, delete the saved group on that device and connect again.

### Hardware this machine does not have
* **Mobile network and SIM card**: this machine has no modem.
* **Compass**: there is no magnetometer. Auto-rotation uses the accelerometer and gyroscope and is not affected.

## 3. Unresolved problems

The following are bugs, not trade-offs; they will be removed from this list once fixed.

### After a long uptime, sound and Bluetooth may stop working together
* **Symptom**: after the machine has been running for a long time, sound and Bluetooth stop working together, and only a restart brings them back. This was reported by users and has not been reproduced yet.
* **Cause**: not known yet. Audio and Bluetooth share a path to the DSP, and that path is suspected of getting stuck.
* **What to do**: a restart brings them back. A watchdog in the system saves records to `/data/vendor/gaokun3/hangdump-*` when it detects the hang, and they survive the restart. Please attach them when reporting (root is needed; see the [FAQ](FAQ.md#when-android-starts) for the commands); if the directory does not exist, please say so in the report too.

### Some Unreal Engine games only use OpenGL ES, or exit at startup
* **Symptom**: some games built with Unreal Engine only use OpenGL ES; games that ship only Vulkan shaders, such as *Infinity Nikki*, exit at startup with "Game files required to initialize the global shader and cooked content are most likely missing".
* **Cause**: these games use Vulkan only when they detect a Qualcomm GPU driver. OpenGL ES on this device is provided by ANGLE, whose version information contains no Qualcomm driver version.
* **What to do**: enable the option for the game in Settings → System → GPU driver compatibility (also accessible from MateBook E Go settings), then restart the game. Do not enable it for browsers, or some WebGL pages will not display correctly.

### The Chinese input method has to be turned on once
* **Symptom**: the default keyboard does not support Chinese.
* **Cause**: the Chinese input method fcitx5 (with Pinyin, Shuangpin and Wubi) is preinstalled, but it is not set as the default.
* **What to do**: enable Fcitx5 in Settings → System → Keyboard → On-screen keyboard, then switch to it. Update it later from fcitx5-android's GitHub release page; the F-Droid build has a different signature and cannot be installed over it. How to switch between Chinese and English on the physical keyboard has not been documented yet.
