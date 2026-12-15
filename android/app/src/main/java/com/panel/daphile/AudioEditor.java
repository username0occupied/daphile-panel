package com.panel.daphile;

import android.app.AlertDialog;
import android.content.Context;
import android.view.View;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.Spinner;
import android.widget.Switch;
import android.widget.TextView;
import java.util.List;
import java.util.function.Consumer;

final class AudioEditor {
    private final Context context;
    private final MainActivity.AudioCard original;
    private final List<MainActivity.Output> outputs;
    private final Consumer<MainActivity.AudioCard> onSave;
    private final LinearLayout form;
    private final LinearLayout enabledSettings;
    private final Spinner output, volume, level, processing, rate, dsd;
    private final Switch hdcd;
    private int lastOutput;
    private int[] rates = {0};

    AudioEditor(Context context, MainActivity.AudioCard original, List<MainActivity.Output> outputs,
                Consumer<MainActivity.AudioCard> onSave) {
        this.context = context;
        this.original = original;
        this.outputs = outputs;
        this.onSave = onSave;
        form = new LinearLayout(context);
        form.setOrientation(LinearLayout.VERTICAL);
        int pad = Math.round(22 * context.getResources().getDisplayMetrics().density);
        form.setPadding(pad, pad / 2, pad, pad / 2);
        enabledSettings = new LinearLayout(context);
        enabledSettings.setOrientation(LinearLayout.VERTICAL);
        String[] names = new String[outputs.size()];
        for (int i = 0; i < outputs.size(); i++) {
            names[i] = outputs.get(i).name();
            if (outputs.get(i).number() == original.output) lastOutput = i;
        }
        output = field(form, "输出接口", names, lastOutput);
        form.addView(enabledSettings);
        volume = field(enabledSettings, "音量模式", new String[] {"位完美直通", "记忆音量", "固定初始音量"}, original.volume);
        String[] levels = new String[101];
        for (int i = 0; i < levels.length; i++) levels[i] = i + "%";
        level = field(enabledSettings, "初始音量", levels, original.level);
        processing = field(enabledSettings, "PCM 处理", new String[] {"自动", "最高采样率", "同步升频", "BruteFIR", "PCM 转 DSD"}, original.processing);
        rate = field(enabledSettings, "采样率上限", new String[] {"硬件上限"}, 0);
        dsd = field(enabledSettings, "DSD 输出", new String[] {"转 PCM", "DoP", "Native DSD"}, original.dsd);
        hdcd = new Switch(context);
        hdcd.setText("HDCD 解码");
        hdcd.setChecked(original.hdcd);
        enabledSettings.addView(hdcd);
        updateRates(lastOutput, original.rate);

        output.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> parent, View view, int position, long id) {
                if (position == lastOutput) return;
                int priorRate = rates[Math.max(0, rate.getSelectedItemPosition())];
                lastOutput = position;
                updateRates(position, priorRate);
            }

            @Override public void onNothingSelected(AdapterView<?> parent) {}
        });
        volume.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> parent, View view, int position, long id) {
                level.setEnabled(position == 2);
            }

            @Override public void onNothingSelected(AdapterView<?> parent) {}
        });
        level.setEnabled(original.volume == 2);
    }

    private Spinner field(LinearLayout parent, String label, String[] entries, int current) {
        TextView heading = new TextView(context);
        heading.setText(label);
        heading.setLabelFor(View.generateViewId());
        Spinner field = new Spinner(context);
        field.setId(heading.getLabelFor());
        int pad = Math.round(8 * context.getResources().getDisplayMetrics().density);
        heading.setPadding(0, pad, 0, 0);
        field.setMinimumHeight(pad * 6);
        setOptions(field, entries, current);
        parent.addView(heading);
        parent.addView(field, new LinearLayout.LayoutParams(-1, -2));
        return field;
    }

    private void setOptions(Spinner field, String[] entries, int selected) {
        ArrayAdapter<String> adapter = new ArrayAdapter<>(context, android.R.layout.simple_spinner_item, entries);
        adapter.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item);
        field.setAdapter(adapter);
        field.setSelection(Math.max(0, Math.min(selected, entries.length - 1)));
    }

    private void updateRates(int outputIndex, int selectedRate) {
        MainActivity.Output selected = outputs.get(outputIndex);
        enabledSettings.setVisibility(selected.number() < 0 ? View.GONE : View.VISIBLE);
        rates = new int[selected.rates().length + 1];
        String[] labels = new String[rates.length];
        labels[0] = "硬件上限";
        int current = 0;
        for (int i = 1; i < rates.length; i++) {
            rates[i] = selected.rates()[i - 1];
            labels[i] = rates[i] + " Hz";
            if (rates[i] == selectedRate) current = i;
        }
        setOptions(rate, labels, current);
    }

    void show() {
        ScrollView scroll = new ScrollView(context);
        scroll.addView(form);
        AlertDialog editor = new AlertDialog.Builder(context)
            .setTitle(original.label())
            .setView(scroll)
            .setNegativeButton("取消", null)
            .setPositiveButton("保存设置", null)
            .create();
        editor.setOnShowListener(dialog -> editor.getButton(AlertDialog.BUTTON_POSITIVE)
            .setOnClickListener(view -> confirm(editor)));
        editor.show();
    }

    private void confirm(AlertDialog editor) {
        MainActivity.AudioCard result = new MainActivity.AudioCard();
        result.index = original.index;
        result.revision = original.revision;
        result.output = outputs.get(output.getSelectedItemPosition()).number();
        result.volume = result.output < 0 ? original.volume : volume.getSelectedItemPosition();
        result.level = result.output < 0 ? original.level : level.getSelectedItemPosition();
        result.processing = result.output < 0 ? original.processing : processing.getSelectedItemPosition();
        result.rate = result.output < 0 ? original.rate : rates[rate.getSelectedItemPosition()];
        result.dsd = result.output < 0 ? original.dsd : dsd.getSelectedItemPosition();
        result.hdcd = result.output < 0 ? original.hdcd : hdcd.isChecked();
        new AlertDialog.Builder(context)
            .setTitle("保存到 Daphile？")
            .setMessage(result.output < 0 ? "此音频输出将停用。" : "应用设置时，此播放器会短暂重启。")
            .setNegativeButton("继续编辑", null)
            .setPositiveButton("确认保存", (dialog, which) -> {
                editor.dismiss();
                onSave.accept(result);
            })
            .show();
    }
}
