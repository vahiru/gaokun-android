/*
 * 磁吸键盘开关，以开关条目的形式直接注入“设置→已连接的设备”，没有单独的页面。
 *
 * 注入方式同PerformanceModeProvider，受WRITE_SECURE_SETTINGS保护。
 * 写入persist.sys.gaokun3.keyboard（"1"或"0"），由etc/keyboard.rc触发
 * /vendor/bin/gaokun3-keyboard.sh修改内核/sys/class/input/inputN/inhibited。
 * 应用即使运行于system UID也不应直接持有/sys/class/input写权限，经init中转符合安全模型。
 * 属性未设置时按开启处理，与init一致，避免配置异常时禁用唯一输入设备。
 *
 * 控制中心磁贴（KeyboardTileService）与“MateBook E Go设置”页（DeviceSettingsActivity）共享此属性，
 * 修改后通知设置刷新。
 */
package com.huawei.gaokun3.parts;

import android.content.Context;
import android.os.SystemProperties;
import android.util.Log;

import com.android.settingslib.drawer.EntriesProvider;
import com.android.settingslib.drawer.EntryController;
import com.android.settingslib.drawer.ProviderSwitch;

import java.util.List;

public class KeyboardProvider extends EntriesProvider {

    private static final String TAG = "KeyboardProvider";

    static final String AUTHORITY = "com.huawei.gaokun3.parts.keyboard";
    static final String KEY = "gaokun3_keyboard";
    static final String PROP = "persist.sys.gaokun3.keyboard";

    /** 只有字面值"0"算关闭。 */
    static boolean isEnabled() {
        return !"0".equals(SystemProperties.get(PROP, "1"));
    }

    /** SystemProperties.set()失败时抛出RuntimeException，由调用方处理。 */
    static void setEnabled(boolean enabled) {
        SystemProperties.set(PROP, enabled ? "1" : "0");
    }

    static void notifySwitchChanged(Context context) {
        SettingsEntryUris.notifySwitchChanged(context, AUTHORITY, KEY);
    }

    @Override
    protected List<? extends EntryController> createEntryControllers() {
        return List.of(new KeyboardController(getContext()));
    }

    static class KeyboardController extends EntryController implements ProviderSwitch {

        private final Context mContext;

        KeyboardController(Context context) {
            mContext = context;
        }

        // 注入项的键会成为页面上的偏好键，加前缀以免与设置自身的键重名。
        @Override
        public String getKey() {
            return KEY;
        }

        @Override
        protected MetaData getMetaData() {
            return new MetaData("com.android.settings.category.ia.connect")
                    .setTitle(R.string.keyboard_title)
                    .setSummary(R.string.keyboard_summary)
                    .setIcon(R.drawable.ic_keyboard);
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
            return mContext.getString(R.string.keyboard_error);
        }
    }
}
