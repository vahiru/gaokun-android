/*
 * 使用错误色（红色）渲染的SettingsLib按钮，用于不可在本页撤销的操作（如手写笔设置页“断开连接”）。
 *
 * SettingsLib的ButtonPreference仅提供填充、色调与描边三种样式，因此沿用填充样式并在绑定后将
 * 背景色替换为colorError、文字与图标色替换为colorOnError（随系统动态取色与深浅色模式变化）。
 */
package com.huawei.gaokun3.parts;

import android.content.Context;
import android.content.res.ColorStateList;
import android.graphics.Color;
import android.util.AttributeSet;
import android.widget.Button;

import androidx.preference.PreferenceViewHolder;
import com.android.settingslib.widget.ButtonPreference;
import com.google.android.material.button.MaterialButton;
import com.google.android.material.color.MaterialColors;

public class DangerButtonPreference extends ButtonPreference {

    public DangerButtonPreference(Context context, AttributeSet attrs) {
        super(context, attrs);
    }

    @Override
    public void onBindViewHolder(PreferenceViewHolder holder) {
        super.onBindViewHolder(holder);
        Button button = getButton();
        if (button == null) {
            return;
        }
        // 使用本应用合并后的R：colorError由AppCompat声明，colorOnError由Material声明，单个库的R仅含其一。
        int error = MaterialColors.getColor(button, R.attr.colorError, Color.RED);
        int onError = MaterialColors.getColor(button, R.attr.colorOnError, Color.WHITE);
        button.setBackgroundTintList(ColorStateList.valueOf(error));
        button.setTextColor(onError);
        if (button instanceof MaterialButton) {
            ((MaterialButton) button).setIconTint(ColorStateList.valueOf(onError));
        }
    }
}
