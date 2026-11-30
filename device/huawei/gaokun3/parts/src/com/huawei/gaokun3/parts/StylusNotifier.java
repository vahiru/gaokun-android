/*
 * M-Pencil手写笔状态通知与吸附电量弹窗，数据源为gk3pend（stylus/gk3pend.c）写入的
 * vendor.gaokun3.pen_*属性（vendor_gaokun3_prop，sepolicy允许system_app读取）：
 * - vendor.gaokun3.pen_unpaired：为1表示屏幕有笔书写但无压感（未配对笔，或已配对笔静置约20秒
 *   停发压感后改用未配对笔），提示吸附配对；归0时撤下。
 * - vendor.gaokun3.pen_paired：“<毫秒>,<代数>”，每次配对完成更新，撤下未配对提示并弹出电量窗口。
 * - vendor.gaokun3.pen_docked：“<毫秒>”，已连接笔吸附充电区时更新，按vendor.gaokun3.pen_conn的
 *   代数弹出电量窗口（新笔吸附直接走配对流程，不发此事件）。两者时间戳均为CLOCK_BOOTTIME（含休眠），
 *   与SystemClock.elapsedRealtime()同源，仅对最近FRESH_MS内的事件弹窗，避免休眠亮屏或服务重启时
 *   补弹旧事件（单调时钟在休眠期停走，无法区分）。
 * - vendor.gaokun3.pen_nib_loose：“<毫秒>”，笔尖信号弱于笔身信号时提示拧紧笔尖，归0时撤下；
 *   已提示值记录在设备加密存储中，防止服务或框架重启后重复提示，直到恢复正常或gk3pend重启归0后
 *   再次触发（再书写8笔以新时间戳上报）。
 *
 * 采用轮询而非属性回调（原因见UsbPortNotifier）：亮屏期间每0.5秒读取一次以满足弹窗即时性，
 * 息屏暂停轮询，亮屏立即刷新；开机由BootReceiver启动。
 */
package com.huawei.gaokun3.parts;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Service;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.PowerManager;
import android.os.SystemClock;
import android.os.SystemProperties;
import android.util.Log;

public class StylusNotifier extends Service {

    private static final String TAG = "Gaokun3Stylus";

    static final String PROP_UNPAIRED = "vendor.gaokun3.pen_unpaired";
    static final String PROP_PAIRED = "vendor.gaokun3.pen_paired";
    static final String PROP_DOCKED = "vendor.gaokun3.pen_docked";
    static final String PROP_CONN = "vendor.gaokun3.pen_conn";
    static final String PROP_NIB = "vendor.gaokun3.pen_nib_loose";

    private static final String CHANNEL = "stylus";
    private static final int ID_UNPAIRED = 21;
    private static final int ID_NIB = 23;

    private static final String PREFS = "stylus_notifier";
    private static final String KEY_NIB_SEEN = "nib_seen";

    private static final long POLL_MS = 500;
    private static final long FRESH_MS = 3000;

    private final Handler mHandler = new Handler(Looper.getMainLooper());
    private NotificationManager mNm;
    private SharedPreferences mPrefs;
    private boolean mScreenOn;
    private boolean mShownUnpaired;
    private String mNib;    // 上次读到的pen_nib_loose，null表示尚未读取
    private String mPaired = "";    // 上次读到的pen_paired
    private String mDocked = "";    // 上次读到的pen_docked
    private StylusBatteryPopup mPopup;

    private final Runnable mPoll = new Runnable() {
        @Override
        public void run() {
            refresh();
            mHandler.removeCallbacks(this);
            if (mScreenOn) {
                mHandler.postDelayed(this, POLL_MS);
            }
        }
    };

    private final BroadcastReceiver mScreenReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            mScreenOn = !Intent.ACTION_SCREEN_OFF.equals(intent.getAction());
            mHandler.removeCallbacks(mPoll);
            if (mScreenOn) {
                mHandler.post(mPoll);
            }
        }
    };

    @Override
    public void onCreate() {
        super.onCreate();
        mNm = getSystemService(NotificationManager.class);
        mPrefs = createDeviceProtectedStorageContext().getSharedPreferences(PREFS, MODE_PRIVATE);
        mPopup = new StylusBatteryPopup(this);
        // 服务被回收重启时mShownUnpaired为false，先清除残留通知，随后轮询再按属性状态重发。
        mNm.cancel(ID_UNPAIRED);
        mNm.createNotificationChannel(new NotificationChannel(CHANNEL,
                getString(R.string.stylus_channel), NotificationManager.IMPORTANCE_DEFAULT));

        IntentFilter f = new IntentFilter();
        f.addAction(Intent.ACTION_SCREEN_ON);
        f.addAction(Intent.ACTION_SCREEN_OFF);
        f.addAction(Intent.ACTION_USER_PRESENT);
        registerReceiver(mScreenReceiver, f, Context.RECEIVER_NOT_EXPORTED);

        mScreenOn = getSystemService(PowerManager.class).isInteractive();
        mHandler.post(mPoll);
        Log.i(TAG, "started, screenOn=" + mScreenOn);
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        return START_STICKY;
    }

    @Override
    public void onDestroy() {
        mHandler.removeCallbacks(mPoll);
        mPopup.hide();
        unregisterReceiver(mScreenReceiver);
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    private void refresh() {
        String paired = SystemProperties.get(PROP_PAIRED, "");
        if (!paired.equals(mPaired)) {
            mPaired = paired;
            int comma = paired.indexOf(',');
            if (comma > 0) {
                mNm.cancel(ID_UNPAIRED);    // 配对完成，清除未配对提示
                mShownUnpaired = false;
                if (recent(paired.substring(0, comma))) {
                    mPopup.show(model(paired.substring(comma + 1).trim()));
                }
            }
            Log.i(TAG, PROP_PAIRED + "=" + paired);
        }

        String docked = SystemProperties.get(PROP_DOCKED, "");
        if (!docked.equals(mDocked)) {
            mDocked = docked;
            if (recent(docked)) {
                mPopup.show(model(SystemProperties.get(PROP_CONN, "")));
            }
            Log.i(TAG, PROP_DOCKED + "=" + docked);
        }

        boolean unpaired = "1".equals(SystemProperties.get(PROP_UNPAIRED, ""));
        if (unpaired != mShownUnpaired) {
            if (unpaired) {
                postUnpaired();
            } else {
                mNm.cancel(ID_UNPAIRED);
            }
            mShownUnpaired = unpaired;
            Log.i(TAG, PROP_UNPAIRED + "=" + (unpaired ? 1 : 0));
        }

        String nib = SystemProperties.get(PROP_NIB, "");
        if (!nib.equals(mNib)) {
            mNib = nib;
            if (nib.isEmpty() || "0".equals(nib)) {
                mNm.cancel(ID_NIB);
            } else if (!nib.equals(mPrefs.getString(KEY_NIB_SEEN, ""))) {
                mPrefs.edit().putString(KEY_NIB_SEEN, nib).commit();   // 先持久化再发通知，防止进程被回收后重复提示
                postNib();
            }
            Log.i(TAG, PROP_NIB + "=" + nib);
        }
    }

    /** 格式化手写笔型号：代数为2或3时附带代数，未知（0、1或空）时仅返回"M-Pencil"。 */
    private static String model(String gen) {
        return "2".equals(gen) || "3".equals(gen) ? "M-Pencil " + gen : "M-Pencil";
    }

    /** 判断gk3pend记录的CLOCK_BOOTTIME毫秒时间戳是否位于最近FRESH_MS内。 */
    private static boolean recent(String ms) {
        try {
            long age = SystemClock.elapsedRealtime() - Long.parseLong(ms.trim());
            return age >= 0 && age <= FRESH_MS;
        } catch (NumberFormatException e) {
            return false;
        }
    }

    private void postUnpaired() {
        String text = getString(R.string.stylus_unpaired_text);
        mNm.notify(ID_UNPAIRED, new Notification.Builder(this, CHANNEL)
                .setSmallIcon(R.drawable.ic_stylus)
                .setContentTitle(getString(R.string.stylus_unpaired_title))
                .setContentText(text)
                .setStyle(new Notification.BigTextStyle().bigText(text))
                .setCategory(Notification.CATEGORY_STATUS)
                .setOnlyAlertOnce(true)
                .setShowWhen(true)
                .build());
    }

    private void postNib() {
        String text = getString(R.string.stylus_nib_text);
        mNm.notify(ID_NIB, new Notification.Builder(this, CHANNEL)
                .setSmallIcon(R.drawable.ic_stylus)
                .setContentTitle(getString(R.string.stylus_nib_title))
                .setContentText(text)
                .setStyle(new Notification.BigTextStyle().bigText(text))
                .setCategory(Notification.CATEGORY_STATUS)
                .setShowWhen(true)
                .build());
    }
}
