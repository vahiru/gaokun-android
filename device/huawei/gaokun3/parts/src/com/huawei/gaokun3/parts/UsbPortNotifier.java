/*
 * USB-C口（port0，电源键侧）反向供电提示。
 *
 * 读取USB端口HAL（usb/Follow.h）设置的vendor.gaokun3.usbrole.reversed（vendor_gaokun3_prop，
 * sepolicy允许system_app读取）：为1表示平板正在向不支持PD的对端供电且约6秒无数据连接
 * （无PD协商时内核无法执行ucsi_pr_swap）；条件解除或拔线后归0，通知随之撤下。
 * 同组的vendor.gaokun3.usbrole.broken不再发通知（待机后port0失效已由linux-patches:patches/dts/0017
 * 保持vreg_l9d常开解决），仅由HAL用于避免host未就绪时误报反向供电。
 *
 * 轮询策略：SystemProperties.addChangeCallback仅响应reportSyspropChanged()，init与vendor进程的
 * setprop不会触发该回调。因此亮屏期间每3秒读取一次属性（进程内共享内存读，无binder/fork开销），
 * 息屏暂停轮询，亮屏广播到达时立即刷新；服务由BootReceiver以START_STICKY启动。
 * 本应用运行于android.uid.system：后台startService不受限制（ActivityManagerService.getAppStartModeLOSP），
 * 通知权限检查（checkComponentPermission）对system UID默认放行。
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
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.PowerManager;
import android.os.SystemProperties;
import android.util.Log;

public class UsbPortNotifier extends Service {

    private static final String TAG = "Gaokun3UsbPort";

    static final String PROP_REVERSED = "vendor.gaokun3.usbrole.reversed";

    private static final String CHANNEL = "usb_port";
    private static final int ID_REVERSED = 2;

    /** 亮屏轮询间隔：属性需约6秒才置位，3秒延迟可接受。 */
    private static final long POLL_MS = 3000;

    private final Handler mHandler = new Handler(Looper.getMainLooper());
    private NotificationManager mNm;
    private boolean mScreenOn;
    private boolean mShownReversed;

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
                mHandler.post(mPoll);   // 亮屏或解锁时立即读取一次，随后恢复定时轮询
            }
        }
    };

    @Override
    public void onCreate() {
        super.onCreate();
        mNm = getSystemService(NotificationManager.class);
        // 进程被回收经START_STICKY重建时mShownReversed为false；若属性已归0则旧通知无法自动取消，
        // 因此先清除残留通知，再由轮询按当前状态重建。
        mNm.cancel(ID_REVERSED);
        NotificationChannel ch = new NotificationChannel(CHANNEL,
                getString(R.string.usb_port_channel), NotificationManager.IMPORTANCE_DEFAULT);
        ch.setDescription(getString(R.string.usb_port_channel_desc));
        mNm.createNotificationChannel(ch);

        IntentFilter f = new IntentFilter();
        f.addAction(Intent.ACTION_SCREEN_ON);
        f.addAction(Intent.ACTION_SCREEN_OFF);
        f.addAction(Intent.ACTION_USER_PRESENT);
        // 以上均为系统受保护广播，RECEIVER_NOT_EXPORTED仍可正常接收。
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
        unregisterReceiver(mScreenReceiver);
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    private void refresh() {
        boolean reversed = "1".equals(SystemProperties.get(PROP_REVERSED, ""));

        if (reversed != mShownReversed) {
            if (reversed) {
                post(ID_REVERSED, R.string.usb_port_reversed_title, R.string.usb_port_reversed_text);
            } else {
                mNm.cancel(ID_REVERSED);   // 重插或拔线后HAL清0，随之取消通知
            }
            mShownReversed = reversed;
            Log.i(TAG, PROP_REVERSED + "=" + (reversed ? 1 : 0));
        }
    }

    private void post(int id, int title, int text) {
        Notification n = new Notification.Builder(this, CHANNEL)
                .setSmallIcon(R.drawable.ic_usb)
                .setContentTitle(getString(title))
                .setContentText(getString(text))
                .setStyle(new Notification.BigTextStyle().bigText(getString(text)))
                .setCategory(Notification.CATEGORY_STATUS)
                .setOnlyAlertOnce(true)
                .setShowWhen(true)
                .build();
        mNm.notify(id, n);
    }
}
