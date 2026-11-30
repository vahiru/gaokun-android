/*
 * 控制中心（快捷设置）磁吸键盘开关。
 *
 * 与“设置→已连接的设备”中的开关条目（KeyboardProvider）读写同一属性persist.sys.gaokun3.keyboard，
 * 实际硬件控制由init触发器与/vendor/bin/gaokun3-keyboard.sh完成。切换后通知设置刷新开关状态，
 * 使设置页打开期间下拉控制中心切换时同步更新。
 *
 * 类名不可变更：已添加至控制中心的磁贴按组件名记录，改名会导致磁贴消失。
 * rro/Gaokun3SystemUIQsOverlay配置SystemUI在完成开机向导后将磁贴自动追加至控制中心末尾
 * （每用户仅一次，移除后不恢复），其“包名/.类名”标识需与此处保持一致。
 */
package com.huawei.gaokun3.parts;

import android.graphics.drawable.Icon;
import android.service.quicksettings.Tile;
import android.service.quicksettings.TileService;
import android.util.Log;

public class KeyboardTileService extends TileService {

    private static final String TAG = "KeyboardTileService";

    private void refresh() {
        Tile tile = getQsTile();
        if (tile == null) {
            return;
        }
        boolean on = KeyboardProvider.isEnabled();
        tile.setState(on ? Tile.STATE_ACTIVE : Tile.STATE_INACTIVE);
        tile.setLabel(getString(R.string.keyboard_title));
        tile.setSubtitle(getString(on ? R.string.tile_on : R.string.tile_off));
        tile.setIcon(Icon.createWithResource(this, R.drawable.ic_keyboard));
        tile.updateTile();
    }

    @Override
    public void onStartListening() {
        super.onStartListening();
        refresh();
    }

    @Override
    public void onClick() {
        super.onClick();
        try {
            KeyboardProvider.setEnabled(!KeyboardProvider.isEnabled());
        } catch (RuntimeException e) {
            Log.w(TAG, "cannot set " + KeyboardProvider.PROP, e);
        }
        KeyboardProvider.notifySwitchChanged(this);
        refresh();
    }
}
