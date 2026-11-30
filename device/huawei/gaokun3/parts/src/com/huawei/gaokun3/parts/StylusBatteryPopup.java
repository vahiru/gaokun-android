/*
 * 手写笔吸附充电区或配对完成时，在屏幕顶部居中弹出的电量小窗（约3秒后自动隐藏），
 * 对应笔MCU吸附时上报的0x28事件。
 *
 * 不使用Toast（Toast.setView自Android 11起已弃用）：本应用以system UID运行，可创建
 * TYPE_SECURE_SYSTEM_OVERLAY窗口，使其在锁屏之上正常显示（TYPE_APPLICATION_OVERLAY会被锁屏遮挡）；
 * 窗口不可聚焦且不拦截触摸事件。
 * 电量取自触控笔输入设备关联的power_supply（m-pencil，由EventHub绑定）；电量未知时系统返回-1%，
 * 此时仅显示型号。配色随系统深浅色与动态取色自动更新。
 */
package com.huawei.gaokun3.parts;

import android.content.Context;
import android.graphics.Insets;
import android.graphics.PixelFormat;
import android.hardware.BatteryState;
import android.hardware.display.DisplayManager;
import android.hardware.input.InputManager;
import android.os.Handler;
import android.os.Looper;
import android.view.ContextThemeWrapper;
import android.view.Display;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.LayoutInflater;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowManager;
import android.widget.TextView;

import java.text.NumberFormat;

final class StylusBatteryPopup {

    private static final long SHOW_MS = 3000;

    private final Context mContext;
    private final Handler mHandler = new Handler(Looper.getMainLooper());
    private final Runnable mHide = this::hide;
    private View mView;

    StylusBatteryPopup(Context context) {
        Display display = context.getSystemService(DisplayManager.class)
                .getDisplay(Display.DEFAULT_DISPLAY);
        mContext = context.createDisplayContext(display)
                .createWindowContext(WindowManager.LayoutParams.TYPE_SECURE_SYSTEM_OVERLAY, null);
    }

    /** 弹出电量窗口（若已显示则先移除再重建）。model为“M-Pencil 2”等型号名称。 */
    void show(String model) {
        WindowManager wm = mContext.getSystemService(WindowManager.class);
        hide();
        // 每次重新加载布局，确保深浅色切换后应用最新主题。
        Context themed = new ContextThemeWrapper(mContext, R.style.Theme_Material3_DynamicColors_DayNight);
        View v = LayoutInflater.from(themed).inflate(R.layout.stylus_battery_popup, null);
        ((TextView) v.findViewById(R.id.stylus_popup_model)).setText(model);
        float level = stylusBattery();
        if (Float.isNaN(level)) {
            v.findViewById(R.id.stylus_popup_battery).setVisibility(View.GONE);
        } else {
            ((BatteryLevelView) v.findViewById(R.id.stylus_popup_icon)).setLevel(level);
            ((TextView) v.findViewById(R.id.stylus_popup_level))
                    .setText(NumberFormat.getPercentInstance().format(level));
        }

        WindowManager.LayoutParams lp = new WindowManager.LayoutParams(
                WindowManager.LayoutParams.WRAP_CONTENT, WindowManager.LayoutParams.WRAP_CONTENT,
                WindowManager.LayoutParams.TYPE_SECURE_SYSTEM_OVERLAY,
                WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
                        | WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE
                        | WindowManager.LayoutParams.FLAG_LAYOUT_IN_SCREEN,
                PixelFormat.TRANSLUCENT);
        lp.gravity = Gravity.TOP | Gravity.CENTER_HORIZONTAL;
        Insets bars = wm.getCurrentWindowMetrics().getWindowInsets()
                .getInsets(WindowInsets.Type.statusBars());
        lp.y = bars.top;
        lp.windowAnimations = android.R.style.Animation_Toast;
        lp.setTitle("StylusBatteryPopup");
        wm.addView(v, lp);
        mView = v;
        mHandler.postDelayed(mHide, SHOW_MS);
    }

    void hide() {
        mHandler.removeCallbacks(mHide);
        if (mView != null) {
            mContext.getSystemService(WindowManager.class).removeView(mView);
            mView = null;
        }
    }

    /** 返回触控笔电量（0到1），无法读取时返回NaN。 */
    private float stylusBattery() {
        InputManager im = mContext.getSystemService(InputManager.class);
        for (int id : im.getInputDeviceIds()) {
            InputDevice d = im.getInputDevice(id);
            if (d == null || !d.supportsSource(InputDevice.SOURCE_STYLUS)) {
                continue;
            }
            BatteryState b = d.getBatteryState();
            float c = b.getCapacity();
            if (b.isPresent() && c >= 0f && c <= 1f) {     // 未知时为-0.01（-1%）或NaN
                return c;
            }
        }
        return Float.NaN;
    }
}
