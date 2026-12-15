#include "panel_ui.h"
#include "panel_ble.h"
#include "audio_panel.h"
#include "audio_settings.h"
#include "input.h"
#include "lcd.h"
#include "lms.h"
#include "usb_network.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_http_client.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/ip4_addr.h"
#include "nvs.h"
#include "nvs_flash.h"

enum menu_item {
    ITEM_FILES, ITEM_PLAYER, ITEM_MUTE, ITEM_SHUFFLE, ITEM_REPEAT, ITEM_POWER, ITEM_BRIGHTNESS, ITEM_AUDIO, ITEM_BLUETOOTH, ITEM_SHUTDOWN, ITEM_RETURN, ITEM_COUNT,
};

enum panel_page { PAGE_PLAYBACK, PAGE_MENU, PAGE_FILES, PAGE_AUDIO, PAGE_SHUTDOWN };
enum { FOLDER_DEPTH = 16 };

typedef struct {
    int32_t id;
    int start;
    int cursor;
    char name[144];
} folder_view_t;

static const char *TAG = "panel";
static enum panel_page page;
static int selected;
static uint8_t brightness = 60;
static bool brightness_changed;
static nvs_handle_t preferences;
static const char *notice;
static int64_t notice_until;
static void show_notice(const char *text);
static volatile int shutdown_state;
static unsigned shutdown_session;
static uint32_t shutdown_peer;

static void shutdown_task(void *arg)
{
    const ip4_addr_t peer = {.addr = shutdown_peer};
    char host[16], url[80];
    ip4addr_ntoa_r(&peer, host, sizeof(host));
    snprintf(url, sizeof(url), "http://%s/cgi-bin/Info?ACTION=shutdown", host);
    const esp_http_client_config_t config = {
        .url = url, .timeout_ms = 5000, .disable_auto_redirect = true,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    bool ok = false;
    if (client && shutdown_session == usb_network_session() && shutdown_peer == usb_network_peer()) {
        esp_err_t result = esp_http_client_perform(client);
        int status = esp_http_client_get_status_code(client);
        ok = result == ESP_OK && status >= 200 && status < 300;
    }
    if (client) esp_http_client_cleanup(client);
    shutdown_state = ok ? 2 : 3;
    vTaskDelete(NULL);
}

static void request_shutdown(void)
{
    shutdown_session = usb_network_session();
    shutdown_peer = usb_network_peer();
    if (!shutdown_session || !shutdown_peer) {
        show_notice("等待 Daphile 连接");
        return;
    }
    shutdown_state = 1;
    if (xTaskCreate(shutdown_task, "shutdown", 4096, NULL, 4, NULL) != pdPASS) shutdown_state = 3;
}
static struct {
    folder_view_t folders[FOLDER_DEPTH];
    lms_file_result_t list;
    int depth;
    unsigned ticket;
    bool playing;
    bool loaded;
    bool failed;
    bool inspect;
    bool has_folder;
    bool has_track;
    int inspect_start;
} browser;

static void save_brightness(void)
{
    if (!brightness_changed || !preferences) return;
    esp_err_t error = nvs_set_u8(preferences, "brightness", brightness);
    if (error == ESP_OK) error = nvs_commit(preferences);
    if (error == ESP_OK) brightness_changed = false;
    else ESP_LOGW(TAG, "Brightness save failed: %s", esp_err_to_name(error));
}

void panel_start(void)
{
    esp_err_t error = nvs_flash_init();
    if (error == ESP_OK) error = nvs_open("daphile_ui", NVS_READWRITE, &preferences);
    if (error == ESP_OK) {
        uint8_t saved;
        if (nvs_get_u8(preferences, "brightness", &saved) == ESP_OK && saved >= 10 && saved <= 100) {
            brightness = saved;
        }
    } else {
        ESP_LOGW(TAG, "Preferences unavailable: %s", esp_err_to_name(error));
    }
    audio_settings_start();
    panel_ble_start();
    input_start();
    lcd_start();
    panel_update();
    lcd_brightness(brightness);
}

static void show_notice(const char *text)
{
    notice = text;
    notice_until = esp_timer_get_time() + 1500000;
}

static void control(lms_action_t action, const lms_status_t *status, bool player_ready)
{
    if (!player_ready) {
        show_notice("等待播放器连接");
        return;
    }
    if (status->refreshing && action != LMS_NEXT_PLAYER) {
        show_notice("正在刷新播放器状态");
        return;
    }
    if (status->volume_fixed && (action == LMS_VOLUME_UP || action == LMS_VOLUME_DOWN || action == LMS_MUTE)) {
        show_notice("播放器使用固定音量");
        return;
    }
    if (!lms_send_action(action)) show_notice("命令未发送，请重试");
}

static void change_brightness(int delta)
{
    int level = brightness + delta;
    if (level > 100) level = 10;
    if (level < 10) level = 100;
    brightness = level;
    brightness_changed = true;
    lcd_brightness(brightness);
}

static void open_browser(void)
{
    save_brightness();
    memset(&browser, 0, sizeof(browser));
    strcpy(browser.folders[0].name, "音乐目录");
    page = PAGE_FILES;
}

static void reload_browser(void)
{
    browser.ticket = 0;
    browser.playing = false;
    browser.loaded = false;
    browser.failed = false;
    browser.inspect = false;
}

static void update_browser(bool online)
{
    if (!online) {
        reload_browser();
        return;
    }
    folder_view_t *folder = &browser.folders[browser.depth];
    if (browser.ticket) {
        static lms_file_result_t result;
        if (!lms_read_file_result(LMS_FILES_PANEL, browser.ticket, &result)) return;
        browser.ticket = 0;
        if (browser.playing) {
            browser.playing = false;
            if (result.success) page = PAGE_PLAYBACK;
            else show_notice("无法播放所选文件");
        } else if (!result.success) {
            browser.failed = true;
        } else if (browser.inspect) {
            for (int i = 0; i < result.count; ++i) {
                browser.has_folder |= result.items[i].kind == LMS_FILE_FOLDER;
                browser.has_track |= result.items[i].kind == LMS_FILE_TRACK;
            }
            browser.inspect_start += result.count;
            if (browser.has_folder || browser.inspect_start >= result.total) {
                browser.inspect = false;
                if (!browser.has_folder && browser.has_track) {
                    lms_file_t target = {.id = folder->id, .kind = LMS_FILE_FOLDER};
                    browser.ticket = lms_play_file(LMS_FILES_PANEL, &target);
                    browser.playing = browser.ticket != 0;
                    if (!browser.playing) show_notice("等待播放器连接");
                }
            } else if (!result.count) {
                browser.inspect = false;
                browser.failed = true;
            }
        } else if (folder->start > 0 && folder->start >= result.total) {
            folder->start = 0;
            folder->cursor = 0;
        } else {
            browser.list = result;
            browser.loaded = true;
            if (folder->cursor >= result.count) folder->cursor = result.count > 0 ? result.count - 1 : 0;
        }
    }
    if (!browser.ticket && !browser.loaded && !browser.failed) {
        browser.ticket = lms_browse_folder(LMS_FILES_PANEL, folder->id, browser.inspect ? browser.inspect_start : folder->start);
    }
}

static void browse_key(panel_key_t key, bool ready, bool status_refreshing)
{
    folder_view_t *folder = &browser.folders[browser.depth];
    if (key == KEY_LEFT || key == KEY_BACK) {
        if (browser.depth > 0) {
            --browser.depth;
            reload_browser();
        } else {
            page = PAGE_MENU;
        }
        return;
    }
    if (browser.failed && key == KEY_OK) {
        reload_browser();
        return;
    }
    if (!browser.loaded || browser.playing || browser.list.count == 0) return;

    switch (key) {
    case KEY_UP:
        if (folder->cursor > 0) {
            --folder->cursor;
        } else if (folder->start > 0) {
            folder->start -= LMS_FILES_PER_PAGE;
            folder->cursor = LMS_FILES_PER_PAGE - 1;
            reload_browser();
        }
        break;
    case KEY_DOWN:
        if (folder->cursor + 1 < browser.list.count) {
            ++folder->cursor;
        } else if (browser.list.total - folder->start > LMS_FILES_PER_PAGE) {
            folder->start += LMS_FILES_PER_PAGE;
            folder->cursor = 0;
            reload_browser();
        }
        break;
    case KEY_RIGHT:
    case KEY_OK: {
        const lms_file_t *entry = &browser.list.items[folder->cursor];
        if (entry->kind == LMS_FILE_FOLDER && entry->id) {
            if (browser.depth + 1 >= FOLDER_DEPTH) {
                show_notice("目录太深");
                break;
            }
            folder_view_t *child = &browser.folders[++browser.depth];
            *child = (folder_view_t){.id = entry->id};
            strcpy(child->name, entry->name);
            reload_browser();
            browser.inspect = true;
            browser.inspect_start = 0;
            browser.has_folder = false;
            browser.has_track = false;
        } else {
            if (!entry->id || (entry->kind != LMS_FILE_TRACK && entry->kind != LMS_FILE_PLAYLIST)) {
                show_notice("此文件无法播放");
            } else if (!ready) {
                show_notice("等待播放器连接");
            } else if (status_refreshing) {
                show_notice("正在刷新播放器状态");
            } else {
                browser.ticket = lms_play_file(LMS_FILES_PANEL, entry);
                browser.playing = browser.ticket != 0;
                if (!browser.playing) show_notice("命令未发送，请重试");
            }
        }
        break;
    }
    default: break;
    }
}

static void activate_menu(panel_key_t key, const lms_status_t *status, bool ready)
{
    switch (selected) {
    case ITEM_FILES: open_browser(); break;
    case ITEM_PLAYER:
        if (ready && status->player_count == 1) show_notice("当前只有一个在线播放器");
        else control(LMS_NEXT_PLAYER, status, ready);
        break;
    case ITEM_MUTE: control(LMS_MUTE, status, ready); break;
    case ITEM_SHUFFLE: control(LMS_SHUFFLE, status, ready); break;
    case ITEM_REPEAT: control(LMS_REPEAT, status, ready); break;
    case ITEM_POWER: control(LMS_POWER, status, ready); break;
    case ITEM_BRIGHTNESS: change_brightness(key == KEY_LEFT ? -10 : 10); break;
    case ITEM_AUDIO: audio_panel_open(); page = PAGE_AUDIO; break;
    case ITEM_BLUETOOTH: panel_ble_toggle(); break;
    case ITEM_SHUTDOWN: shutdown_state = 0; page = PAGE_SHUTDOWN; break;
    case ITEM_RETURN:
        page = PAGE_PLAYBACK;
        save_brightness();
        break;
    }
}

static void handle_key(panel_key_t key, const lms_status_t *status, bool ready)
{
    if (key == KEY_NONE) return;
    if (page == PAGE_SHUTDOWN) {
        if ((key == KEY_BACK || key == KEY_LEFT || key == KEY_MENU) && shutdown_state != 1) page = PAGE_MENU;
        else if (key == KEY_OK && shutdown_state == 0) request_shutdown();
        return;
    }
    if (page == PAGE_AUDIO) {
        if (!audio_panel_key(key)) page = PAGE_MENU;
        return;
    }
    switch (key) {
    case KEY_MENU:
        page = page == PAGE_PLAYBACK ? PAGE_MENU : PAGE_PLAYBACK;
        if (page == PAGE_PLAYBACK) save_brightness();
        return;
    case KEY_BACK:
        if (page == PAGE_FILES) browse_key(key, ready, status->refreshing);
        else if (page == PAGE_MENU) {
            page = PAGE_PLAYBACK;
            save_brightness();
        }
        return;
    case KEY_PLAY: control(LMS_TOGGLE_PLAY, status, ready); return;
    case KEY_MUTE: control(LMS_MUTE, status, ready); return;
    case KEY_SHUFFLE: control(LMS_SHUFFLE, status, ready); return;
    case KEY_REPEAT: control(LMS_REPEAT, status, ready); return;
    case KEY_PLAYER: control(LMS_NEXT_PLAYER, status, ready); return;
    default: break;
    }

    if (page == PAGE_FILES) {
        browse_key(key, ready, status->refreshing);
        return;
    }

    if (page == PAGE_MENU) {
        switch (key) {
        case KEY_UP: selected = (selected + ITEM_COUNT - 1) % ITEM_COUNT; break;
        case KEY_DOWN: selected = (selected + 1) % ITEM_COUNT; break;
        case KEY_LEFT:
            if (selected != ITEM_BRIGHTNESS) {
                page = PAGE_PLAYBACK;
                save_brightness();
                break;
            }
            /* fall through */
        case KEY_RIGHT:
        case KEY_OK:
            activate_menu(key, status, ready);
            break;
        default: break;
        }
        return;
    }

    switch (key) {
    case KEY_UP: control(LMS_VOLUME_UP, status, ready); break;
    case KEY_DOWN: control(LMS_VOLUME_DOWN, status, ready); break;
    case KEY_LEFT: control(LMS_PREVIOUS, status, ready); break;
    case KEY_RIGHT: control(LMS_NEXT, status, ready); break;
    case KEY_OK: control(LMS_TOGGLE_PLAY, status, ready); break;
    default: break;
    }
}

static void header(const char *title, bool online, bool cable)
{
    lcd_fill(0, 0, LCD_WIDTH, LCD_HEIGHT, C_BG);
    lcd_text(15, 9, 148, title, C_TEXT, 1);
    lcd_fill(188, 17, 5, 5, online ? C_ACCENT : C_WARN);
    lcd_text(199, 9, 66, online ? "已连接" : cable ? "等待服务" : "未接 USB", online ? C_ACCENT : C_DIM, 1);
    lcd_fill(14, 35, 252, 1, C_RULE);
}

static void footer(const char *hint)
{
    lcd_fill(14, 211, 252, 1, C_RULE);
    bool active_notice = esp_timer_get_time() < notice_until;
    lcd_text(15, 216, 252, active_notice ? notice : hint, active_notice ? C_WARN : C_DIM, 1);
}

static void display_time(char *out, size_t cap, int elapsed)
{
    if (elapsed >= 3600) snprintf(out, cap, "%d:%02d:%02d", elapsed / 3600, elapsed / 60 % 60, elapsed % 60);
    else snprintf(out, cap, "%02d:%02d", elapsed / 60, elapsed % 60);
}

static void draw_playback(const lms_status_t *status, bool ready, bool online, bool cable)
{
    if (!ready) {
        lcd_fill(14, 58, 252, 127, C_CARD);
        lcd_text(27, 83, 222, online ? "等待播放器" : cable ? "正在连接" : "未连接", C_TEXT, 2);
        lcd_text(27, 140, 222, online ? "请启动 Daphile 播放器" : cable ? "等待 Daphile 的 LMS" : "用 USBC1 接 Daphile", C_DIM, 1);
        footer("长按中键打开菜单");
        return;
    }

    lcd_text(15, 41, 250, status->player, C_ACCENT, 1);
    lcd_title(15, 58, 250, status->title[0] ? status->title : "暂无曲目", C_TEXT);
    lcd_text(15, 137, 250, status->artist[0] ? status->artist : "—", C_DIM, 1);
    lcd_text(15, 155, 250, status->album, C_SUB, 1);

    char left[20];
    char right[20];
    char volume[38];
    int elapsed = status->elapsed;
    if (status->mode == LMS_PLAYING && status->duration > 0) {
        elapsed += (esp_timer_get_time() - status->sampled_at) / 1000000;
        if (elapsed > status->duration) elapsed = status->duration;
    }
    display_time(left, sizeof(left), elapsed);
    if (status->duration > 0) display_time(right, sizeof(right), status->duration);
    else snprintf(right, sizeof(right), "--:--");
    if (status->volume_fixed) snprintf(volume, sizeof(volume), "固定音量");
    else if (status->muted) snprintf(volume, sizeof(volume), "静音");
    else if (status->volume >= 0) snprintf(volume, sizeof(volume), "音量 %d%%", status->volume);
    else snprintf(volume, sizeof(volume), "音量 —");

    lcd_fill(15, 180, 250, 3, C_RULE);
    if (status->duration > 0) lcd_fill(15, 180, 250LL * elapsed / status->duration, 3, C_ACCENT);
    char time_range[43];
    snprintf(time_range, sizeof(time_range), "%s / %s", left, right);
    lcd_text(15, 186, 146, time_range, C_DIM, 1);
    lcd_text(174, 186, 91, volume, C_TEXT, 1);
    const char *mode = status->refreshing ? "正在刷新状态" : !status->powered ? "待机" : status->mode == LMS_PLAYING ? "播放中" :
                       status->mode == LMS_PAUSED ? "已暂停" : "已停止";
    char hint[56];
    snprintf(hint, sizeof(hint), "%s   长按中键打开菜单", mode);
    footer(hint);
}

static void draw_menu(const lms_status_t *status, bool ready)
{
    static const char *const labels[] = {"文件浏览", "播放器", "静音", "随机", "循环", "播放器电源", "背光", "音频设备", "蓝牙", "关闭主机", "返回播放"};
    static const char *const shuffle[] = {"关闭", "歌曲", "专辑"};
    static const char *const repeat[] = {"关闭", "单曲", "列表"};
    char player[108];
    char level[8];
    snprintf(player, sizeof(player), "%d/%d %s", status->player_number, status->player_count, status->player);
    snprintf(level, sizeof(level), "%u%%", brightness);
    static const char *const bluetooth[] = {"关闭", "启动中", "等待手机", "配对中", "已连接", "启动失败"};
    const char *values[] = {
        ">", player, status->volume_fixed ? "固定" : status->muted ? "开启" : "关闭",
        shuffle[status->shuffle < 0 || status->shuffle > 2 ? 0 : status->shuffle],
        repeat[status->repeat < 0 || status->repeat > 2 ? 0 : status->repeat],
        status->powered ? "开启" : "待机", level, ">", bluetooth[panel_ble_state()], ">", "",
    };
    int first = selected >= 8 ? selected - 7 : 0;
    for (int i = first; i < ITEM_COUNT && i - first < 8; ++i) {
        int y = 39 + 21 * (i - first);
        if (i == selected) {
            lcd_fill(14, y, 252, 21, C_SELECTED);
            lcd_fill(14, y + 3, 2, 15, C_ACCENT);
        }
        lcd_text(23, y, 115, labels[i], i == ITEM_FILES || i == ITEM_AUDIO ? C_ACCENT : C_TEXT, 1);
        lcd_text(144, y, 113, !ready && i > ITEM_FILES && i < ITEM_BRIGHTNESS ? "—" : values[i], C_DIM, 1);
    }
    footer(selected == ITEM_BRIGHTNESS ? "左右调节   长按中键返回" : "上下选择   中键切换");
}

static void draw_shutdown(void)
{
    const char *message = shutdown_state == 0 ? "确定关闭 Daphile 主机？" :
                          shutdown_state == 1 ? "正在发送关机请求…" :
                          shutdown_state == 2 ? "关机请求已发送" : "未能确认关机，请检查主机";
    lcd_text(20, 82, 240, message, C_TEXT, 1);
    if (shutdown_state == 2) lcd_text(20, 112, 240, "请等待主机关闭", C_DIM, 1);
    footer(shutdown_state == 0 ? "中键确认   左键取消" : shutdown_state == 1 ? "请稍候" : "左键返回");
}

static void draw_folder_icon(int x, int y, lcd_color_t color)
{
    lcd_fill(x, y, 6, 2, color);
    lcd_fill(x, y + 2, 13, 2, color);
    lcd_fill(x, y + 4, 2, 7, color);
    lcd_fill(x + 11, y + 4, 2, 7, color);
    lcd_fill(x, y + 10, 13, 2, color);
}

static void draw_browser(bool online)
{
    const folder_view_t *folder = &browser.folders[browser.depth];
    lcd_text(15, 42, 174, folder->name[0] ? folder->name : "目录", C_ACCENT, 1);
    if (!browser.loaded || !browser.list.count) {
        const char *message = !online ? "等待 Daphile 连接" : browser.failed ? "读取失败，请按中键重试" :
                              browser.loaded ? "没有可浏览的文件" : "正在读取目录…";
        lcd_text(22, 98, 236, message, C_DIM, 1);
        footer("左键返回");
        return;
    }

    char position[28];
    snprintf(position, sizeof(position), "%d/%d", folder->start + folder->cursor + 1, browser.list.total);
    lcd_text(200, 42, 66, position, C_DIM, 1);
    for (int i = 0; i < browser.list.count; ++i) {
        const lms_file_t *entry = &browser.list.items[i];
        int y = 66 + i * 23;
        if (i == folder->cursor) {
            lcd_fill(14, y, 252, 22, C_SELECTED);
            lcd_fill(14, y + 3, 2, 16, C_ACCENT);
        }
        if (entry->kind == LMS_FILE_FOLDER) draw_folder_icon(23, y + 5, C_ACCENT);
        else lcd_text(23, y + 1, 16, entry->kind == LMS_FILE_PLAYLIST ? "=" : "-", C_DIM, 1);
        lcd_text(44, y + 1, 210, entry->name[0] ? entry->name : "未命名", C_TEXT, 1);
    }
    footer(browser.playing ? "正在开始播放…" : "上下选择   中键打开   左键返回");
}

void panel_update(void)
{
    static int64_t next_draw;
    panel_key_t key = input_read();
    int64_t now = esp_timer_get_time();
    if (key == KEY_NONE && now < next_draw) return;
    next_draw = now + 125000;
    lms_status_t status;
    bool ready = lms_read_status(&status);
    bool online = lms_is_online();
    bool cable = gpio_get_level(USB_VBUS_GPIO);
    handle_key(key, &status, ready);
    if (page == PAGE_FILES) update_browser(online);
    int passkey = panel_ble_passkey();
    if (passkey >= 0) {
        char code[12];
        snprintf(code, sizeof(code), "%06u", (unsigned)passkey);
        header("蓝牙配对", online, cable);
        lcd_text(20, 71, 240, "请在手机上输入配对码", C_TEXT, 1);
        lcd_text(20, 115, 240, code, C_ACCENT, 2);
        footer("完成后自动返回");
    } else if (page == PAGE_FILES) {
        header("文件浏览", online, cable);
        draw_browser(online);
    } else if (page == PAGE_AUDIO) {
        header("音频设备", online, cable);
        audio_panel_draw(usb_network_session() != 0);
    } else if (page == PAGE_SHUTDOWN) {
        header("关闭主机", online, cable);
        draw_shutdown();
    } else if (page == PAGE_MENU) {
        header("菜单", online, cable);
        draw_menu(&status, ready);
    } else {
        header("Daphile", online, cable);
        draw_playback(&status, ready, online, cable);
    }
    lcd_present();
}
