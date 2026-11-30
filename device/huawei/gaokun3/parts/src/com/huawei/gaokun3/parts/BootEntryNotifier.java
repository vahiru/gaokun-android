/*
 * 统一启动入口（gk3boot.efi）状态通知（参见tools/gk3boot/README.md）。
 *
 * 读取boot_control HAL（boot_control/Gk3Boot.cpp）在开机完成后导出的vendor.gaokun3.bootentry.*
 * 属性（vendor_gaokun3_prop，sepolicy允许system_app读取）：
 * - .done：本次开机令牌，由HAL最后写入，非空表示其余属性均已就绪。
 * - .notify：逗号分隔的待通知事件（fallback/intent_dropped/default_reset/loader_replaced），
 *   HAL从事件环提取未通知项并随即标记已通知；未识别事件仅保留在logcat中，不发送通知。
 * - .bypassed：为1表示启动入口已部署，但本次开机未经过该入口。
 *
 * 轮询策略：HAL仅在sys.boot_completed=1后执行一次，且SystemProperties回调不响应vendor侧
 * setprop（见UsbPortNotifier），因此开机后每2秒轮询.done（最长10分钟），完成后即自行退出。
 * 去重存储：已处理令牌保存在设备加密存储（createDeviceProtectedStorageContext）中，以便在
 * 锁屏解锁前（LOCKED_BOOT_COMPLETED）即可读写，并防止服务重启或BOOT_COMPLETED再次触发时重复通知。
 * 此外，本服务根据vendor.gaokun3.bootentry.windows与.menu控制BootOptionsActivity的启用状态。
 */
package com.huawei.gaokun3.parts;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Service;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.SystemClock;
import android.os.SystemProperties;
import android.text.TextUtils;
import android.util.Log;

public class BootEntryNotifier extends Service {

    private static final String TAG = "Gaokun3BootEntry";

    static final String PROP_DONE = "vendor.gaokun3.bootentry.done";
    static final String PROP_NOTIFY = "vendor.gaokun3.bootentry.notify";
    static final String PROP_BYPASSED = "vendor.gaokun3.bootentry.bypassed";

    private static final String CHANNEL = "boot_entry";
    private static final int ID_FALLBACK = 11;
    private static final int ID_BYPASSED = 14;
    // 双系统相关事件
    private static final int ID_INTENT_DROPPED = 15;
    private static final int ID_DEFAULT_RESET = 16;
    private static final int ID_LOADER_REPLACED = 17;

    private static final String PREFS = "boot_entry";
    private static final String KEY_HANDLED = "handled_token";

    private static final long POLL_MS = 2000;
    /** HAL通常在开机完成后数秒内写入.done；超过10分钟仍为空则放弃本次轮询。 */
    private static final long GIVE_UP_MS = 10 * 60 * 1000;

    private final Handler mHandler = new Handler(Looper.getMainLooper());
    private boolean mPolling;
    private long mStartedAt;

    private final Runnable mPoll = new Runnable() {
        @Override
        public void run() {
            String token = SystemProperties.get(PROP_DONE, "");
            if (!TextUtils.isEmpty(token)) {
                handle(token);
                finish();
            } else if (SystemClock.elapsedRealtime() - mStartedAt > GIVE_UP_MS) {
                Log.w(TAG, PROP_DONE + " still empty after 10 min; giving up for this boot");
                finish();
            } else {
                mHandler.postDelayed(this, POLL_MS);
            }
        }
    };

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        if (!mPolling) {
            mPolling = true;
            mStartedAt = SystemClock.elapsedRealtime();
            mHandler.post(mPoll);
        }
        // 被回收后无需自动重启：解锁后的BOOT_COMPLETED会再次启动服务，令牌去重可避免重复通知。
        return START_NOT_STICKY;
    }

    @Override
    public void onDestroy() {
        mHandler.removeCallbacks(mPoll);
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    private void finish() {
        mPolling = false;
        stopSelf();
    }

    private SharedPreferences prefs() {
        // 使用设备加密存储，确保锁屏解锁前可正常读写。
        return createDeviceProtectedStorageContext().getSharedPreferences(PREFS, Context.MODE_PRIVATE);
    }

    private void handle(String token) {
        updateBootOptions();
        SharedPreferences p = prefs();
        if (token.equals(p.getString(KEY_HANDLED, ""))) {
            return;   // 本次开机已处理
        }
        String notify = SystemProperties.get(PROP_NOTIFY, "");
        boolean bypassed = "1".equals(SystemProperties.get(PROP_BYPASSED, ""));
        Log.i(TAG, "token=" + token + " notify=" + notify + " bypassed=" + bypassed);

        NotificationManager nm = getSystemService(NotificationManager.class);
        NotificationChannel ch = new NotificationChannel(CHANNEL,
                getString(R.string.boot_entry_channel), NotificationManager.IMPORTANCE_DEFAULT);
        ch.setDescription(getString(R.string.boot_entry_channel_desc));
        nm.createNotificationChannel(ch);

        for (String ev : notify.split(",")) {
            ev = ev.trim();
            if ("fallback".equals(ev)) {
                post(nm, ID_FALLBACK, getString(R.string.boot_entry_fallback_title),
                        getString(R.string.boot_entry_fallback_text));
            } else if ("intent_dropped".equals(ev)) {   // 启动入口作废了一次性跳转或默认系统变更意图
                post(nm, ID_INTENT_DROPPED, getString(R.string.boot_entry_intent_dropped_title),
                        getString(R.string.boot_entry_intent_dropped_text));
            } else if ("default_reset".equals(ev)) {    // 启动入口清除了非法的LoaderEntryDefault
                post(nm, ID_DEFAULT_RESET, getString(R.string.boot_entry_default_reset_title),
                        getString(R.string.boot_entry_default_reset_text));
            } else if ("loader_replaced".equals(ev)) {  // Windows覆盖了默认引导路径上的systemd-boot
                post(nm, ID_LOADER_REPLACED, getString(R.string.boot_entry_loader_replaced_title),
                        getString(R.string.boot_entry_loader_replaced_text));
            }
            // 未识别事件不发送通知，原始notify值已输出至logcat
        }
        if (bypassed) {
            post(nm, ID_BYPASSED, getString(R.string.boot_entry_bypassed_title),
                    getString(R.string.boot_entry_bypassed_text));
        }
        // 使用commit而非apply：随后立即调用stopSelf，避免异步写入未完成即被回收。
        p.edit().putString(KEY_HANDLED, token).commit();
    }

    /**
     * 仅当HAL报告存在可用项时启用“启动选项”页（BootOptionsActivity在manifest中默认停用）。
     * 每次开机均同步一次状态，不受令牌去重影响。
     */
    private void updateBootOptions() {
        boolean want = BootOptionsActivity.anyAvailable();
        int state = want ? PackageManager.COMPONENT_ENABLED_STATE_ENABLED
                : PackageManager.COMPONENT_ENABLED_STATE_DEFAULT;   // 恢复manifest中的enabled="false"
        ComponentName cn = new ComponentName(this, BootOptionsActivity.class);
        PackageManager pm = getPackageManager();
        if (pm.getComponentEnabledSetting(cn) != state) {
            pm.setComponentEnabledSetting(cn, state, PackageManager.DONT_KILL_APP);
            Log.i(TAG, "BootOptionsActivity " + (want ? "enabled" : "disabled"));
        }
    }

    private void post(NotificationManager nm, int id, String title, String text) {
        Notification n = new Notification.Builder(this, CHANNEL)
                .setSmallIcon(android.R.drawable.stat_sys_warning)
                .setContentTitle(title)
                .setContentText(text)
                .setStyle(new Notification.BigTextStyle().bigText(text))
                .setCategory(Notification.CATEGORY_SYSTEM)
                .setShowWhen(true)
                .build();
        nm.notify(id, n);
    }
}
