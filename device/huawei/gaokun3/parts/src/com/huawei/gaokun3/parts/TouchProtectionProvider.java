/*
 * 防误触模式开关，以开关条目的形式直接注入“设置→显示”，没有单独的页面。注入方式同
 * PerformanceModeProvider，受WRITE_SECURE_SETTINGS保护。
 *
 * 写入persist.sys.gaokun3.touch_mode（"daily"表示开启手掌识别，"game"表示关闭），由
 * etc/touchmode.rc触发/vendor/bin/gaokun3-touch-mode.sh写入触控驱动参数，立即生效并跨重启保留。
 * persist.sys.*为system_prop，system_app可直接写入。镜像默认值为game（device.mk），仅字面值
 * "daily"视为开启，与touchmode.rc一致。
 *
 * 控制中心磁贴（TouchModeTileService）与“MateBook E Go设置”页（DeviceSettingsActivity）共享此属性，
 * 修改后通知设置刷新。
 *
 * 紧随其后的“为游戏自动关闭防误触”开关读写persist.sys.gaokun3.touch_mode_auto（"1"/"0"，
 * 默认"1"，见device.mk）：防误触开启时，游戏在前台期间由touchmode.rc临时切换为game预设，
 * 退出游戏后恢复，不改动touch_mode本身。
 */
package com.huawei.gaokun3.parts;

import android.content.Context;
import android.os.SystemProperties;
import android.util.Log;

import com.android.settingslib.drawer.EntriesProvider;
import com.android.settingslib.drawer.EntryController;
import com.android.settingslib.drawer.ProviderSwitch;

import java.util.List;

public class TouchProtectionProvider extends EntriesProvider {

    private static final String TAG = "TouchProtectionProvider";

    static final String AUTHORITY = "com.huawei.gaokun3.parts.touchprotection";
    static final String KEY = "gaokun3_touch_protection";
    static final String PROP = "persist.sys.gaokun3.touch_mode";

    static boolean isEnabled() {
        return "daily".equals(SystemProperties.get(PROP, "game"));
    }

    /** SystemProperties.set()失败时抛出RuntimeException，由调用方处理。 */
    static void setEnabled(boolean enabled) {
        SystemProperties.set(PROP, enabled ? "daily" : "game");
    }

    static void notifySwitchChanged(Context context) {
        SettingsEntryUris.notifySwitchChanged(context, AUTHORITY, KEY);
    }

    static final String GAME_AUTO_KEY = "gaokun3_touch_protection_game_auto";
    static final String GAME_AUTO_PROP = "persist.sys.gaokun3.touch_mode_auto";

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
        return List.of(new TouchProtectionController(getContext()),
                new GameAutoController(getContext()));
    }

    static class TouchProtectionController extends EntryController implements ProviderSwitch {

        private final Context mContext;

        TouchProtectionController(Context context) {
            mContext = context;
        }

        // 注入项的键会成为页面上的偏好键，加前缀以免与设置自身的键重名。
        @Override
        public String getKey() {
            return KEY;
        }

        @Override
        protected MetaData getMetaData() {
            return new MetaData("com.android.settings.category.ia.display")
                    .setTitle(R.string.touch_mode_title)
                    .setSummary(R.string.touch_mode_summary)
                    .setIcon(R.drawable.ic_touch_protection);
        }

        @Override
        public boolean isSwitchChecked() {
            return isEnabled();
        }

        // 返回false时设置会提示getSwitchErrorMessage()并把开关复原，而不是让设置进程崩溃。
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
            return mContext.getString(R.string.touch_mode_error);
        }
    }

    /** “为游戏自动关闭防误触”开关，位于“设置→显示”防误触模式开关之后。 */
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
            return new MetaData("com.android.settings.category.ia.display")
                    .setTitle(R.string.touch_mode_game_auto_title)
                    .setSummary(R.string.touch_mode_game_auto_summary);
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
            return mContext.getString(R.string.touch_mode_error);
        }
    }
}
