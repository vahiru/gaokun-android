/*
 * 扬声器音效选择对话框：关闭、低音增强或华为Histen。
 *
 * “设置→提示音和振动”中仅有一个条目，点击后显示此对话框。设置注入条目只能启动Activity，
 * 因此采用透明窗口宿主（Theme.Gaokun3Parts.DialogHost）仅展示对话框，选中选项、返回或点击外部
 * 即结束Activity。与系统设置单选对话框一致，无确认按钮，选中立即生效并关闭。
 * 条目摘要由SoundEntriesProvider通过currentLabel()动态提供，切换后通知设置刷新。
 *
 * 写入persist.sys.gaokun3.histen（"1"/"0"）与persist.sys.gaokun3.speakerfx.engine（"bass"/"histen"），
 * 由etc/histen.rc镜像为vendor.gaokun3.histen.on与vendor.gaokun3.speakerfx.engine。
 * bass由音频HAL中的speakerfx（speakerfx/）处理，histen由会话音效（effects/）处理，均仅作用于
 * 内置扬声器。选择引擎时先写引擎再开启总开关，避免短暂错配；关闭时保留原引擎值。
 *
 * 经init中转原因：system_app（coredomain）不可写vendor属性（sepolicy/vendor_gaokun3_props.te），
 * 而vendor HAL不可读system_prop（sepolicy/hal_audio_default.te），需由init桥接。
 *
 * 说明文字位于标题与选项之间：AlertDialog的message与内置列表互斥，因此通过setView()传入ListView，
 * 列表项采用对话框主题的singleChoiceItemLayout以与系统设置保持一致。
 */
package com.huawei.gaokun3.parts;

import android.app.Activity;
import android.content.Context;
import android.content.res.TypedArray;
import android.os.Bundle;
import android.os.SystemProperties;
import android.util.Log;
import android.widget.ArrayAdapter;
import android.widget.ListView;

import androidx.appcompat.app.AlertDialog;

import com.android.settingslib.widget.SettingsThemeHelper;

public class SpeakerFxDialogActivity extends Activity {

    private static final String TAG = "SpeakerFxDialog";

    /** effect与speakerfx共用的总开关；仅"1"视为开启，未设置视为关闭。 */
    private static final String PROP = "persist.sys.gaokun3.histen";
    /** 音效引擎；仅"histen"视为Histen，其余均视为低音增强。 */
    private static final String ENGINE_PROP = "persist.sys.gaokun3.speakerfx.engine";

    // 与R.array.speaker_fx_engine_values一致
    private static final String VALUE_OFF = "off";
    private static final String VALUE_HISTEN = "histen";
    private static final String VALUE_BASS = "bass";

    private AlertDialog mDialog;

    /** 当前选项，与effect/speakerfx判据一致。 */
    static String currentValue() {
        if (!"1".equals(SystemProperties.get(PROP, "0"))) {
            return VALUE_OFF;
        }
        return VALUE_HISTEN.equals(SystemProperties.get(ENGINE_PROP, "")) ? VALUE_HISTEN : VALUE_BASS;
    }

    /** 当前选项的显示文字，用作设置里条目的说明。 */
    static String currentLabel(Context context) {
        String[] labels = context.getResources().getStringArray(R.array.speaker_fx_engine_entries);
        String[] values = context.getResources().getStringArray(R.array.speaker_fx_engine_values);
        return labels[indexOf(values, currentValue())];
    }

    private static int indexOf(String[] values, String value) {
        for (int i = 0; i < values.length; i++) {
            if (values[i].equals(value)) {
                return i;
            }
        }
        return 0;
    }

    private static void apply(String value) {
        if (VALUE_OFF.equals(value)) {
            SystemProperties.set(PROP, "0");
        } else {
            SystemProperties.set(ENGINE_PROP, value);
            SystemProperties.set(PROP, "1");
        }
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        // 与设置自己的对话框同一主题：Expressive时用SettingsLib的Expressive对话框主题，
        // 否则（传0）按本activity主题的alertDialogTheme取Theme.AlertDialog.SettingsLib。
        AlertDialog.Builder builder = new AlertDialog.Builder(this,
                SettingsThemeHelper.isExpressiveTheme(this)
                        ? com.android.settingslib.widget.theme.R.style
                                .Theme_AlertDialog_SettingsLib_Expressive
                        : 0);
        Context dialogContext = builder.getContext();

        String[] labels = getResources().getStringArray(R.array.speaker_fx_engine_entries);
        String[] values = getResources().getStringArray(R.array.speaker_fx_engine_values);
        ListView list = new ListView(dialogContext);
        list.setAdapter(new ArrayAdapter<>(dialogContext, singleChoiceItemLayout(dialogContext),
                android.R.id.text1, labels));
        list.setChoiceMode(ListView.CHOICE_MODE_SINGLE);
        list.setDivider(null);
        // 对话框没有按钮，内置列表此时自带的下边距（abc_select_dialog_material）不会作用于setView()里的
        // 列表，这里补上同一个尺寸，与设置自己的单选对话框底部留白一致。
        list.setPadding(0, 0, 0, dialogContext.getResources().getDimensionPixelSize(
                androidx.appcompat.R.dimen.abc_dialog_list_padding_bottom_no_buttons));
        list.setClipToPadding(false);
        list.setItemChecked(indexOf(values, currentValue()), true);
        list.setOnItemClickListener((parent, view, position, id) -> {
            try {
                apply(values[position]);
            } catch (RuntimeException e) {
                Log.w(TAG, "cannot set " + PROP + " / " + ENGINE_PROP, e);
            }
            SettingsEntryUris.notifySummaryChanged(this, SoundEntriesProvider.AUTHORITY,
                    SoundEntriesProvider.SPEAKER_FX_KEY);
            mDialog.dismiss();
        });

        mDialog = builder.setTitle(R.string.speaker_fx_engine_title)
                .setMessage(R.string.speaker_fx_note)
                .setView(list)
                .create();
        // 旋转屏幕时activity重建、对话框重新显示，那一次关闭不结束activity。
        mDialog.setOnDismissListener(dialog -> {
            if (!isChangingConfigurations()) {
                finish();
            }
        });
        mDialog.show();
    }

    @Override
    protected void onDestroy() {
        if (mDialog != null) {
            mDialog.dismiss();
        }
        super.onDestroy();
    }

    /** 对话框主题的单选表项布局（AppCompat AlertController为单选列表用的同一个）。 */
    private static int singleChoiceItemLayout(Context dialogContext) {
        TypedArray a = dialogContext.obtainStyledAttributes(null,
                androidx.appcompat.R.styleable.AlertDialog,
                androidx.appcompat.R.attr.alertDialogStyle, 0);
        int layout = a.getResourceId(androidx.appcompat.R.styleable.AlertDialog_singleChoiceItemLayout,
                android.R.layout.simple_list_item_single_choice);
        a.recycle();
        return layout;
    }
}
