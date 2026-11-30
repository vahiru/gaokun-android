/*
 * 磁吸键盘热插拔监听：确保键盘开关关闭时，拔插键盘盖后仍维持禁用状态。
 *
 * 关闭键盘时由etc/keyboard.rc执行/vendor/bin/gaokun3-keyboard.sh off，将华为磁吸键盘
 * （名称前缀“HID 12d1:10b8”，共6至7个input设备）的/sys/class/input/inputN/inhibited置为1。
 * 由于inhibited绑定于单个input设备实例，拔插后内核新建的设备默认未禁用，且持久属性
 * persist.sys.gaokun3.keyboard未变化，不会重新触发init。
 *
 * 本服务常驻（由BootReceiver以START_STICKY启动），通过InputManager.InputDeviceListener监听
 * 新设备加入；若开关处于关闭状态，则写入sys.gaokun3.keyboard.replug=<elapsedRealtime>
 * （保证属性值每次变化），触发etc/keyboard.rc再次执行gaokun3-keyboard.sh off：
 * - 经init中转：避免授予system_app直接写入/sys/class/input的权限（system_app可写system_prop）。
 * - 去抖（DEBOUNCE_MS）：单次插入会连续注册多个input设备，而gaokun3_kbd_off为oneshot服务，
 *   运行期间再次start会被忽略；延迟至最后一台设备加入后统一执行（代价是插回后约1.5秒内短暂可用）。
 */
package com.huawei.gaokun3.parts;

import android.app.Service;
import android.content.Intent;
import android.hardware.input.InputManager;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.SystemClock;
import android.os.SystemProperties;
import android.util.Log;
import android.view.InputDevice;

public class KeyboardReplugWatcher extends Service implements InputManager.InputDeviceListener {

    private static final String TAG = "Gaokun3KbdReplug";

    /** 与KeyboardProvider和KeyboardTileService共用的开关属性。 */
    private static final String PROP_SWITCH = "persist.sys.gaokun3.keyboard";
    /** etc/keyboard.rc监听的重新应用触发属性。 */
    private static final String PROP_REPLUG = "sys.gaokun3.keyboard.replug";

    /** 华为磁吸键盘盖（USB 12d1:10b8），其input设备名均以"HID 12d1:10b8"开头。 */
    private static final int VENDOR = 0x12d1;
    private static final int PRODUCT = 0x10b8;
    private static final String NAME_PREFIX = "HID 12d1:10b8";

    private static final long DEBOUNCE_MS = 1500;

    private final Handler mHandler = new Handler(Looper.getMainLooper());
    private InputManager mIm;

    private final Runnable mReapply = new Runnable() {
        @Override
        public void run() {
            // 延迟期间用户可能已重新打开开关，以触发时刻的状态为准。
            if (!isSwitchedOff()) {
                return;
            }
            Log.i(TAG, "键盘重新接上、开关是关着的 ⇒ 再关一次");
            SystemProperties.set(PROP_REPLUG, Long.toString(SystemClock.elapsedRealtime()));
        }
    };

    private static boolean isSwitchedOff() {
        // 与设置项判定一致：属性未设置视为开启，仅显式为"0"时视为关闭。
        return "0".equals(SystemProperties.get(PROP_SWITCH, "1"));
    }

    private static boolean isOurKeyboard(InputDevice d) {
        if (d == null) {
            return false;
        }
        if (d.getVendorId() == VENDOR && d.getProductId() == PRODUCT) {
            return true;
        }
        String name = d.getName();
        return name != null && name.startsWith(NAME_PREFIX);
    }

    @Override
    public void onCreate() {
        super.onCreate();
        mIm = getSystemService(InputManager.class);
        if (mIm == null) {
            Log.w(TAG, "拿不到 InputManager，不看键盘拔插");
            return;
        }
        mIm.registerInputDeviceListener(this, mHandler);
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        return START_STICKY;
    }

    @Override
    public void onDestroy() {
        mHandler.removeCallbacks(mReapply);
        if (mIm != null) {
            mIm.unregisterInputDeviceListener(this);
        }
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    @Override
    public void onInputDeviceAdded(int deviceId) {
        if (!isSwitchedOff()) {
            return;
        }
        InputDevice d = mIm.getInputDevice(deviceId);
        if (!isOurKeyboard(d)) {
            return;
        }
        Log.i(TAG, "新设备 " + deviceId + "（" + d.getName() + "），" + DEBOUNCE_MS + " ms 后再关一次");
        mHandler.removeCallbacks(mReapply);
        mHandler.postDelayed(mReapply, DEBOUNCE_MS);
    }

    @Override
    public void onInputDeviceRemoved(int deviceId) {
    }

    @Override
    public void onInputDeviceChanged(int deviceId) {
    }
}
