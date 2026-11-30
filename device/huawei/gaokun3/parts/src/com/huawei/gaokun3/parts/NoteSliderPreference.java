/*
 * SettingsLib滑块封装，滑条下方仅显示单段说明文字（用于手写笔设置页“笔迹平滑”）。
 *
 * SliderPreference底部的textStart与textEnd标签各占半行；即使右侧无文本仍会占位，导致左侧说明
 * 仅在半行内换行。绑定后隐藏右侧标签（android.R.id.text2），使说明文字占满整行。
 */
package com.huawei.gaokun3.parts;

import android.content.Context;
import android.util.AttributeSet;
import android.view.View;

import androidx.preference.PreferenceViewHolder;
import com.android.settingslib.widget.SliderPreference;

public class NoteSliderPreference extends SliderPreference {

    public NoteSliderPreference(Context context, AttributeSet attrs) {
        super(context, attrs);
    }

    @Override
    public void onBindViewHolder(PreferenceViewHolder holder) {
        super.onBindViewHolder(holder);
        View end = holder.findViewById(android.R.id.text2);
        if (end != null) {
            end.setVisibility(View.GONE);
        }
    }
}
