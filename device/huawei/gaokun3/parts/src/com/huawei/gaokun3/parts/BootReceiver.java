/*
 * 开机广播接收器：应用初始设置迁移并启动后台监听服务（UsbPortNotifier、StylusNotifier、
 * BootEntryNotifier与KeyboardReplugWatcher）。
 *
 * 声明directBootAware并同时监听LOCKED_BOOT_COMPLETED与BOOT_COMPLETED：设锁屏密码时，
 * BOOT_COMPLETED在首次解锁后才发送；上述服务仅访问系统属性、通知与设备加密存储，可在解锁前启动。
 * 解锁后BOOT_COMPLETED再次调用startService仅触发onStartCommand（BootEntryNotifier另以开机令牌去重）。
 * 本应用以android.uid.system运行，后台startService不受限制（参见UsbPortNotifier）。
 */
package com.huawei.gaokun3.parts;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;

public class BootReceiver extends BroadcastReceiver {
    @Override
    public void onReceive(Context context, Intent intent) {
        String action = intent.getAction();
        if (!Intent.ACTION_LOCKED_BOOT_COMPLETED.equals(action)
                && !Intent.ACTION_BOOT_COMPLETED.equals(action)) {
            return;
        }
        RotationLockMigration.apply(context);
        LidBehaviorDefault.apply(context);
        context.startService(new Intent(context, UsbPortNotifier.class));
        context.startService(new Intent(context, StylusNotifier.class));
        context.startService(new Intent(context, BootEntryNotifier.class));
        context.startService(new Intent(context, KeyboardReplugWatcher.class));
    }
}
