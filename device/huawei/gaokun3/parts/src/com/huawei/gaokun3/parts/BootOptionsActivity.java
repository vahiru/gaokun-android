/*
 * 启动选项页（参见tools/gk3boot/README.md）。
 *
 * 各选项的显示条件由boot_control HAL（boot_control/Gk3Boot.cpp）开机后导出的属性决定：
 * - “重启到Windows”（vendor.gaokun3.bootentry.windows=1，ESP存在EFI/Microsoft/Boot/bootmgfw.efi）：
 *   请求next_windows写入misc的GK3记录，收到回执后普通重启；由下次启动的gk3boot写入
 *   LoaderEntryOneShot并复位（会出现两次开机画面），Android侧不直接访问efivarfs。
 * - “开机默认进入”（条件同上）：请求default_windows或default_android，下次启动时由gk3boot
 *   改写LoaderEntryDefault。当前值优先取待生效项（.default_pending），否则取缓存项（.default）。
 * - “重启到引导菜单”（vendor.gaokun3.bootentry.menu=1，经入口启动且分派与引导菜单可用）：
 *   调用标准reboot("bootloader")，由init写入bootonce-bootloader进入引导菜单。
 *
 * 跨分区通信：本应用属于system_app（coredomain），不能写vendor属性，因此写入system_prop的
 * sys.gaokun3.bootreq，经HAL的rc由vendor_init转发至vendor.gaokun3.bootentry.request并触发ring；
 * HAL通过vendor.gaokun3.bootentry.ack返回“<请求>:<ok|error:原因>:<序号>”。每次请求前先置为
 * none，确保连续发起相同请求时仍能触发init属性条件。
 * 页面本身在manifest中默认停用，由BootEntryNotifier根据上述属性动态启用或停用。
 */
package com.huawei.gaokun3.parts;

import android.app.AlertDialog;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.PowerManager;
import android.os.SystemClock;
import android.os.SystemProperties;
import android.text.TextUtils;
import android.util.Log;
import android.widget.Toast;

import androidx.preference.ListPreference;
import androidx.preference.Preference;

import com.android.settingslib.collapsingtoolbar.CollapsingToolbarBaseActivity;
import com.android.settingslib.widget.SettingsBasePreferenceFragment;

public class BootOptionsActivity extends CollapsingToolbarBaseActivity {

    static final String TAG = "Gaokun3BootOptions";

    static final String PROP_WINDOWS = "vendor.gaokun3.bootentry.windows";
    static final String PROP_MENU = "vendor.gaokun3.bootentry.menu";
    static final String PROP_DEFAULT = "vendor.gaokun3.bootentry.default";
    static final String PROP_DEFAULT_PENDING = "vendor.gaokun3.bootentry.default_pending";
    static final String PROP_ACK = "vendor.gaokun3.bootentry.ack";
    /** system_prop：HAL的rc仅识别next_windows、default_windows、default_android三个字面值。 */
    static final String PROP_REQUEST = "sys.gaokun3.bootreq";

    /** 是否存在任意可用项（供BootEntryNotifier决定是否启用本页）。 */
    static boolean anyAvailable() {
        return "1".equals(SystemProperties.get(PROP_WINDOWS, "")) || "1".equals(SystemProperties.get(PROP_MENU, ""));
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        if (savedInstanceState == null) {
            getSupportFragmentManager().beginTransaction()
                    .replace(com.android.settingslib.collapsingtoolbar.R.id.content_frame, new BootOptionsFragment())
                    .commit();
        }
    }

    public static class BootOptionsFragment extends SettingsBasePreferenceFragment {

        private static final long ACK_TIMEOUT_MS = 5000;
        private static final long ACK_POLL_MS = 100;

        private final Handler mHandler = new Handler(Looper.getMainLooper());
        private Preference mWindows;
        private ListPreference mDefault;
        private Preference mMenu;
        private boolean mBusy;

        @Override
        public void onCreatePreferences(Bundle savedInstanceState, String rootKey) {
            setPreferencesFromResource(R.xml.boot_options_prefs, rootKey);
            mWindows = findPreference("boot_to_windows");
            mDefault = findPreference("boot_default_os");
            mMenu = findPreference("boot_to_menu");

            mWindows.setOnPreferenceClickListener(p -> {
                confirm(R.string.boot_options_windows_confirm, () -> request("next_windows", true));
                return true;
            });
            mDefault.setOnPreferenceChangeListener((p, v) -> {
                String want = "windows".equals(v) ? "default_windows" : "default_android";
                request(want, false);
                return false;   // 待HAL回执成功后再通过refresh()更新显示
            });
            mMenu.setOnPreferenceClickListener(p -> {
                confirm(R.string.boot_options_menu_confirm, () -> reboot("bootloader"));
                return true;
            });
        }

        @Override
        public void onResume() {
            super.onResume();
            refresh();
        }

        @Override
        public void onDestroy() {
            mHandler.removeCallbacksAndMessages(null);
            super.onDestroy();
        }

        private void refresh() {
            boolean win = "1".equals(SystemProperties.get(PROP_WINDOWS, ""));
            boolean menu = "1".equals(SystemProperties.get(PROP_MENU, ""));
            mWindows.setVisible(win);
            mDefault.setVisible(win);
            mMenu.setVisible(menu);
            findPreference("boot_options_none").setVisible(!win && !menu);
            String pending = SystemProperties.get(PROP_DEFAULT_PENDING, "");
            String cur = !TextUtils.isEmpty(pending) ? pending : SystemProperties.get(PROP_DEFAULT, "");
            boolean known = "windows".equals(cur) || "android".equals(cur);
            if (known) {
                mDefault.setValue(cur);
            }
            String label = "windows".equals(cur) ? getString(R.string.boot_options_os_windows)
                    : "android".equals(cur) ? getString(R.string.boot_options_os_android)
                    : getString(R.string.boot_options_os_unknown);
            mDefault.setSummary(!TextUtils.isEmpty(pending)
                    ? getString(R.string.boot_options_default_pending, label) : label);
        }

        private void confirm(int message, Runnable yes) {
            new AlertDialog.Builder(requireContext())
                    .setMessage(message)
                    .setPositiveButton(android.R.string.ok, (d, w) -> yes.run())
                    .setNegativeButton(android.R.string.cancel, null)
                    .show();
        }

        /** 发送启动请求并轮询回执；thenReboot为true时在成功后执行普通重启。 */
        private void request(String req, boolean thenReboot) {
            if (mBusy) {
                return;
            }
            mBusy = true;
            final String before = SystemProperties.get(PROP_ACK, "");
            SystemProperties.set(PROP_REQUEST, "none");
            SystemProperties.set(PROP_REQUEST, req);
            final long t0 = SystemClock.elapsedRealtime();
            mHandler.post(new Runnable() {
                @Override
                public void run() {
                    String ack = SystemProperties.get(PROP_ACK, "");
                    if (!ack.equals(before) && ack.startsWith(req + ":")) {
                        mBusy = false;
                        String rest = ack.substring(req.length() + 1);
                        int last = rest.lastIndexOf(':');
                        String result = last > 0 ? rest.substring(0, last) : rest;
                        Log.i(TAG, "request " + req + " -> " + result);
                        if ("ok".equals(result)) {
                            if (thenReboot) {
                                reboot(null);
                            } else {
                                toast(getString(R.string.boot_options_default_saved));
                                refresh();
                            }
                        } else {
                            toast(getString(R.string.boot_options_failed, result));
                        }
                    } else if (SystemClock.elapsedRealtime() - t0 > ACK_TIMEOUT_MS) {
                        mBusy = false;
                        Log.w(TAG, "request " + req + ": no ack from the boot HAL within 5 s");
                        toast(getString(R.string.boot_options_failed, "timeout"));
                    } else {
                        mHandler.postDelayed(this, ACK_POLL_MS);
                    }
                }
            });
        }

        private void reboot(String reason) {
            // 本应用使用平台签名（Android.bp中certificate: "platform"），具备signature级的REBOOT权限。
            PowerManager pm = requireContext().getSystemService(PowerManager.class);
            Log.i(TAG, "reboot(" + reason + ")");
            pm.reboot(reason);
        }

        private void toast(String s) {
            Toast.makeText(requireContext(), s, Toast.LENGTH_LONG).show();
        }
    }
}
