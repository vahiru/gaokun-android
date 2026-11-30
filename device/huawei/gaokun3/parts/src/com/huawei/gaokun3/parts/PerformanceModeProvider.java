/*
 * 性能模式开关，以开关条目的形式直接注入“设置→电池”，没有单独的页面。
 *
 * 注入方式为SettingsLib的EntriesProvider：设置在电池页分类中查询此provider，按getMetaData()
 * 显示标题、说明和图标，开关状态与切换经isSwitchChecked()/onSwitchCheckedChanged()读写
 * （DashboardFragment将带开关的注入项渲染为SwitchPreferenceCompat）。provider受
 * WRITE_SECURE_SETTINGS保护，仅系统组件可调用。
 *
 * 写入persist.sys.gaokun3.perf_mode（"performance"或"balanced"），由
 * thermal/android.hardware.thermal-service.gaokun3.rc转发至vendor.gaokun3.perf_mode；
 * 温控HAL据此与电源状态调整板载热敏电阻温区的降频阈值（各档数值定义于thermal/Thermal.cpp）。
 * 未设置或无法识别的值按关闭显示，与HAL启动默认值一致；电池供电时亦允许开启。
 *
 * “MateBook E Go设置”页（DeviceSettingsActivity）复用同一属性，修改后通知设置刷新。
 *
 * 紧随其后的“为游戏自动开启性能模式”开关读写persist.sys.gaokun3.perf_mode_auto（"1"/"0"，
 * 默认"1"，见device.mk）：性能模式关闭时，游戏在前台期间由温控HAL的.rc临时将
 * vendor.gaokun3.perf_mode置为performance，退出游戏后恢复，不改动perf_mode本身。
 */
package com.huawei.gaokun3.parts;

import android.content.Context;
import android.os.SystemProperties;
import android.util.Log;

import com.android.settingslib.drawer.EntriesProvider;
import com.android.settingslib.drawer.EntryController;
import com.android.settingslib.drawer.ProviderSwitch;

import java.util.List;

public class PerformanceModeProvider extends EntriesProvider {

    private static final String TAG = "PerformanceModeProvider";

    static final String AUTHORITY = "com.huawei.gaokun3.parts.performancemode";
    static final String KEY = "gaokun3_performance_mode";
    static final String PROP = "persist.sys.gaokun3.perf_mode";

    /** 只有字面值"performance"算开启。 */
    static boolean isEnabled() {
        return "performance".equals(SystemProperties.get(PROP, ""));
    }

    /** SystemProperties.set()失败时抛出RuntimeException，由调用方处理。 */
    static void setEnabled(boolean enabled) {
        SystemProperties.set(PROP, enabled ? "performance" : "balanced");
    }

    static void notifySwitchChanged(Context context) {
        SettingsEntryUris.notifySwitchChanged(context, AUTHORITY, KEY);
    }

    static final String GAME_AUTO_KEY = "gaokun3_performance_mode_game_auto";
    static final String GAME_AUTO_PROP = "persist.sys.gaokun3.perf_mode_auto";

    static boolean isGameAutoEnabled() {
        return "1".equals(SystemProperties.get(GAME_AUTO_PROP, ""));
    }

    /** SystemProperties.set()失败时抛出RuntimeException，由调用方处理。 */
    static void setGameAutoEnabled(boolean enabled) {
        SystemProperties.set(GAME_AUTO_PROP, enabled ? "1" : "0");
    }

    static void notifyGameAutoSwitchChanged(Context context) {
        SettingsEntryUris.notifySwitchChanged(context, AUTHORITY, GAME_AUTO_KEY);
    }

    @Override
    protected List<? extends EntryController> createEntryControllers() {
        return List.of(new PerformanceModeController(getContext()),
                new GameAutoController(getContext()));
    }

    static class PerformanceModeController extends EntryController implements ProviderSwitch {

        private final Context mContext;

        PerformanceModeController(Context context) {
            mContext = context;
        }

        // 注入项的键会成为电池页上的偏好键，加前缀以免与设置自身的键重名。
        @Override
        public String getKey() {
            return KEY;
        }

        @Override
        protected MetaData getMetaData() {
            return new MetaData("com.android.settings.category.ia.battery")
                    .setTitle(R.string.perf_mode_title)
                    .setSummary(R.string.perf_mode_summary)
                    .setIcon(R.drawable.ic_performance_mode);
        }

        @Override
        public boolean isSwitchChecked() {
            return isEnabled();
        }

        // SystemProperties.set()失败时会抛出异常；在这里捕获并返回false，设置会提示错误并把开关
        // 复原，而不是让设置进程崩溃。
        @Override
        public boolean onSwitchCheckedChanged(boolean checked) {
            try {
                setEnabled(checked);
                return true;
            } catch (RuntimeException e) {
                Log.w(TAG, "cannot set " + PROP, e);
                return false;
            }
        }

        @Override
        public String getSwitchErrorMessage(boolean attemptedChecked) {
            return mContext.getString(R.string.perf_mode_error);
        }
    }

    /** “为游戏自动开启性能模式”开关，位于“设置→电池”性能模式开关之后。 */
    static class GameAutoController extends EntryController implements ProviderSwitch {

        private final Context mContext;

        GameAutoController(Context context) {
            mContext = context;
        }

        @Override
        public String getKey() {
            return GAME_AUTO_KEY;
        }

        @Override
        protected MetaData getMetaData() {
            return new MetaData("com.android.settings.category.ia.battery")
                    .setTitle(R.string.perf_mode_game_auto_title)
                    .setSummary(R.string.perf_mode_game_auto_summary);
        }

        @Override
        public boolean isSwitchChecked() {
            return isGameAutoEnabled();
        }

        @Override
        public boolean onSwitchCheckedChanged(boolean checked) {
            try {
                setGameAutoEnabled(checked);
                return true;
            } catch (RuntimeException e) {
                Log.w(TAG, "cannot set " + GAME_AUTO_PROP, e);
                return false;
            }
        }

        @Override
        public String getSwitchErrorMessage(boolean attemptedChecked) {
            return mContext.getString(R.string.perf_mode_error);
        }
    }
}
