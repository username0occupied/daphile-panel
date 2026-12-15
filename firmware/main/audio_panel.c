#include "audio_panel.h"
#include "audio_settings.h"
#include "lcd.h"

#include <stdio.h>
#include <string.h>

enum { ROWS = 7 };
enum { ROW_OUTPUT, ROW_VOLUME, ROW_LEVEL, ROW_PROCESSING, ROW_RATE, ROW_DSD, ROW_HDCD, ROW_SAVE, ROW_COUNT };

static audio_catalog_t catalog;
static int card_index;
static int cursor;
static bool editing;
static bool confirming;
static bool refresh_pending;
static bool choosing_value;
static bool connected_to_usb;
static audio_values_t draft;
static audio_values_t before_choice;

static const char *message;

void audio_panel_open(void)
{
    memset(&catalog, 0, sizeof(catalog));
    card_index = 0;
    cursor = 0;
    editing = false;
    confirming = false;
    choosing_value = false;
    connected_to_usb = false;
    message = NULL;
    refresh_pending = true;
}

static void change_rate(const audio_output_t *output, int direction)
{
    if (!output || output->rate_count < 2) return;
    int count = output->rate_count;
    int current = 0;
    for (int i = 1; i < count; ++i) {
        if (output->rates[i] == draft.rate) current = i;
    }
    int chosen = (current + count + direction) % count;
    draft.rate = chosen ? output->rates[chosen] : 0;
}

static void change_output(const audio_card_t *card, int direction)
{
    int count = card->output_count + 1;
    int current = 0;
    for (int i = 0; i < (int)card->output_count; ++i) {
        if (card->outputs[i].number == draft.output) current = i + 1;
    }
    int chosen = (current + count + direction) % count;
    draft.output = chosen ? card->outputs[chosen - 1].number : AUDIO_DISABLED;
}

static void adjust(const audio_card_t *card, int direction)
{
    if (cursor != ROW_OUTPUT && draft.output == AUDIO_DISABLED) return;
    switch (cursor) {
    case ROW_OUTPUT: change_output(card, direction); break;
    case ROW_VOLUME: draft.volume = (draft.volume + 3 + direction) % 3; break;
    case ROW_LEVEL:
        if (draft.volume == AUDIO_FIXED_START) {
            int level = (int)draft.level + 5 * direction;
            draft.level = level < 0 ? 0 : level > 100 ? 100 : level;
        }
        break;
    case ROW_PROCESSING: draft.processing = (draft.processing + 5 + direction) % 5; break;
    case ROW_RATE: change_rate(audio_find_output(card, draft.output), direction); break;
    case ROW_DSD: draft.dsd = (draft.dsd + 3 + direction) % 3; break;
    case ROW_HDCD: draft.hdcd = !draft.hdcd; break;
    default: break;
    }
}

static void offer_save(const audio_card_t *card)
{
    if (audio_values_equal(&draft, &card->values)) {
        message = "没有改动";
    } else if (!audio_settings_compatible(card, &draft)) {
        message = "所选参数组合不兼容";
    } else {
        confirming = true;
    }
}

bool audio_panel_key(panel_key_t key)
{
    if (key == KEY_NONE || catalog.state == AUDIO_SAVING) return true;
    message = NULL;
    if (confirming) {
        if (key == KEY_OK) {
            if (audio_settings_save(&catalog.cards[card_index], &draft)) {
                catalog.state = AUDIO_SAVING;
                editing = false;
            } else {
                message = "暂时无法保存";
            }
            confirming = false;
        } else if (key == KEY_LEFT || key == KEY_BACK || key == KEY_MENU) {
            confirming = false;
        }
        return true;
    }
    if (key == KEY_LEFT || key == KEY_BACK || key == KEY_MENU) {
        if (choosing_value && key != KEY_LEFT) {
            choosing_value = false;
            draft = before_choice;
        } else if (choosing_value) {
            adjust(&catalog.cards[card_index], -1);
        } else if (editing) {
            editing = false;
        } else {
            return false;
        }
        return true;
    }
    if (catalog.state != AUDIO_READY || !connected_to_usb) {
        if (key == KEY_OK && catalog.state != AUDIO_READING) refresh_pending = true;
        return true;
    }
    if (!catalog.count) return true;
    if (!editing) {
        if (key == KEY_UP) card_index = (card_index + catalog.count - 1) % catalog.count;
        if (key == KEY_DOWN) card_index = (card_index + 1) % catalog.count;
        if (key == KEY_OK || key == KEY_RIGHT) {
            const audio_card_t *card = &catalog.cards[card_index];
            if (card->editable) {
                draft = card->values;
                cursor = 0;
                editing = true;
            } else {
                message = "此设备的设置格式暂不支持";
            }
        }
        return true;
    }

    if (choosing_value) {
        if (key == KEY_UP || key == KEY_RIGHT) adjust(&catalog.cards[card_index], 1);
        if (key == KEY_DOWN) adjust(&catalog.cards[card_index], -1);
        if (key == KEY_OK) choosing_value = false;
    } else if (key == KEY_UP) {
        cursor = (cursor + ROW_COUNT - 1) % ROW_COUNT;
    } else if (key == KEY_DOWN) {
        cursor = (cursor + 1) % ROW_COUNT;
    } else if (key == KEY_OK || key == KEY_RIGHT) {
        if (cursor == ROW_SAVE) {
            offer_save(&catalog.cards[card_index]);
        } else {
            before_choice = draft;
            choosing_value = true;
        }
    }
    return true;
}

static void draw_row(int line, const char *label, const char *value, bool selected)
{
    int y = 61 + line * 21;
    if (selected) {
        lcd_fill(14, y, 252, 20, C_SELECTED);
        lcd_fill(14, y + 3, 2, 14, C_ACCENT);
    }
    if (value) {
        lcd_text(23, y, 98, label, C_TEXT, 1);
        lcd_text(123, y, 133, value, selected ? C_ACCENT : C_DIM, 1);
    } else {
        lcd_text(23, y, 233, label, C_TEXT, 1);
    }
}

static void draw_cards(void)
{
    lcd_text(15, 40, 248, "选择要配置的设备", C_ACCENT, 1);
    unsigned first = card_index >= ROWS ? card_index - ROWS + 1 : 0;
    for (unsigned i = first; i < catalog.count && i - first < ROWS; ++i) {
        draw_row(i - first, catalog.cards[i].name, NULL, i == (unsigned)card_index);
    }
}

static void draw_editor(void)
{
    static const char *const labels[] = {"输出接口", "音量模式", "初始音量", "PCM 处理", "采样率上限", "DSD 输出", "HDCD 解码", "保存设置"};
    static const char *const volumes[] = {"直通", "恢复上次", "固定起始值"};
    static const char *const processing[] = {"按需转换", "最高采样率", "最高同步率", "BruteFIR", "转 DSD"};
    static const char *const dsd[] = {"转 PCM", "DoP", "原生 DSD"};
    char level[14], rate[18];
    const audio_card_t *card = &catalog.cards[card_index];
    const audio_output_t *output = audio_find_output(card, draft.output);
    snprintf(level, sizeof(level), "%u%%", draft.level);
    snprintf(rate, sizeof(rate), "%u Hz", draft.rate);
    const char *values[] = {
        output ? output->name : "停用", volumes[draft.volume],
        draft.volume == AUDIO_FIXED_START ? level : "—", processing[draft.processing],
        draft.rate ? rate : "硬件上限", dsd[draft.dsd], draft.hdcd ? "开启" : "关闭", "",
    };
    lcd_text(15, 40, 248, card->name, C_ACCENT, 1);
    int first = cursor >= ROWS ? cursor - ROWS + 1 : 0;
    for (int i = first; i < ROW_COUNT && i - first < ROWS; ++i) {
        const char *value = draft.output == AUDIO_DISABLED && i > ROW_OUTPUT && i < ROW_SAVE ? "—" : values[i];
        draw_row(i - first, labels[i], value, i == cursor);
    }
}

void audio_panel_draw(bool connected)
{
    if (!connected && connected_to_usb && catalog.state != AUDIO_SAVING) {
        refresh_pending = true;
        editing = false;
        choosing_value = false;
        confirming = false;
    }
    connected_to_usb = connected;
    if (refresh_pending && connected && audio_settings_read()) refresh_pending = false;
    audio_state_t previous = catalog.state;
    audio_settings_snapshot(&catalog);
    if (catalog.count && card_index >= (int)catalog.count) card_index = 0;
    if (previous == AUDIO_SAVING && catalog.state == AUDIO_READY && catalog.saved_card >= 0) message = "已保存";
    const char *hint = "中键打开   左键返回";
    const char *status = NULL;

    if (catalog.state == AUDIO_SAVING) status = "正在保存并核对设置…";
    else if (!connected) status = "等待 USB 网卡连接";
    else if (catalog.state == AUDIO_READING || refresh_pending) status = "正在读取音频设备…";
    else if (catalog.state == AUDIO_UNAVAILABLE) status = "无法读取设备，按中键重试";
    else if (catalog.state == AUDIO_CHANGED_REMOTELY) status = "设备设置已变化，按中键刷新";
    else if (catalog.state == AUDIO_SAVE_UNCONFIRMED) status = "保存未能确认，按中键刷新";
    else if (!catalog.count) status = "没有可用的音频设备";

    if (status) {
        lcd_text(15, 95, 250, status, C_DIM, 1);
        hint = "左键返回";
    } else if (confirming) {
        lcd_text(15, 77, 247, "保存此设备的设置？", C_TEXT, 1);
        lcd_text(15, 107, 247, draft.output == AUDIO_DISABLED ? "此音频输出将停用" : "播放器会短暂重启", C_WARN, 1);
        if (draft.volume == AUDIO_BITPERFECT) lcd_text(15, 133, 247, "直通模式由外部设备控制音量", C_DIM, 1);
        hint = "中键保存   左键取消";
    } else if (editing) {
        draw_editor();
        hint = choosing_value ? "方向键调整   中键确定" : "上下选择   中键编辑";
    } else {
        draw_cards();
    }
    lcd_fill(14, 211, 252, 1, C_RULE);
    lcd_text(15, 216, 252, message ? message : hint, message ? C_WARN : C_DIM, 1);
}
