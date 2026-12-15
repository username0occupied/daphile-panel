#include "panel_ble.h"

#include <stdatomic.h>
#include <stdint.h>
#include <string.h>

#include "audio_settings.h"
#include "lms.h"
#include "usb_network.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_hs.h"
#include "host/ble_sm.h"
#include "nimble/nimble_port.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

enum {
    CMD_STATUS = 1, CMD_PLAY, CMD_AUDIO_READ, CMD_AUDIO_STATE,
    CMD_CARD, CMD_OUTPUT, CMD_SAVE, CMD_TEXT,
    CMD_BROWSE, CMD_FILE_PLAY, CMD_FILE_RESULT, CMD_FILE_ITEM,
};
enum {
    REPLY_OK, REPLY_OFFLINE, REPLY_BUSY, REPLY_INVALID, REPLY_STALE,
};
enum { WINDOW_MS = 60000, MAX_COMMAND = 20 };
static const char *TAG = "panel_ble";
static const char name[] = "Daphile";
static const ble_uuid128_t service_uuid = BLE_UUID128_INIT(
    0x00,0x00,0x19,0x3a,0x78,0x76,0xb8,0x8c,0x84,0x49,0x93,0xc3,0x32,0x0e,0x97,0xa0);
static const ble_uuid128_t control_uuid = BLE_UUID128_INIT(
    0x01,0x00,0x19,0x3a,0x78,0x76,0xb8,0x8c,0x84,0x49,0x93,0xc3,0x32,0x0e,0x97,0xa0);
static atomic_int state;
static atomic_int passkey = -1;
static atomic_bool end_window;
static atomic_uint pairing_started_ms;
static TaskHandle_t manager;
static SemaphoreHandle_t host_exited;
static uint16_t control_handle;

// The host task alone serves GATT. Cache each reply until the next write so
// a phone reading in several ATT packets always gets the same snapshot.
static uint8_t reply[256];
static size_t reply_size;
static audio_catalog_t audio;
static unsigned audio_session;
static lms_status_t playback;
static unsigned files_ticket;
static unsigned files_session;
static bool files_playing;
static lms_file_result_t files_result;

void ble_store_config_init(void);

panel_ble_state_t panel_ble_state(void)
{
    return atomic_load(&state);
}

int panel_ble_passkey(void)
{
    return atomic_load(&passkey);
}

static void put(uint32_t n, unsigned bytes)
{
    for (unsigned i = 0; i < bytes; ++i) {
        reply[reply_size++] = n & 0xff;
        n >>= 8;
    }
}

static uint32_t read_le(const uint8_t *p, unsigned bytes)
{
    uint32_t n = 0;
    for (unsigned i = 0; i < bytes; ++i) n |= (uint32_t)p[i] << (8 * i);
    return n;
}

static void put_text(const char *text)
{
    size_t len = strlen(text);
    put(len, 1);
    memcpy(reply + reply_size, text, len);
    reply_size += len;
}

static void put_values(const audio_values_t *v)
{
    put(v->output, 2);
    put(v->volume, 1);
    put(v->level, 1);
    put(v->processing, 1);
    put(v->rate, 4);
    put(v->dsd, 1);
    put(v->hdcd, 1);
}

static void file_command(const uint8_t *p, unsigned len, unsigned session)
{
    if (!lms_is_online() || !session) {
        reply[0] = REPLY_OFFLINE;
        return;
    }
    switch (p[0]) {
    case CMD_BROWSE:
    case CMD_FILE_PLAY: {
        bool play = p[0] == CMD_FILE_PLAY;
        if (len != (play ? 6 : 9)) break;
        int32_t id = (int32_t)read_le(p + 1, 4);
        if (play && (!id || p[5] < LMS_FILE_FOLDER || p[5] > LMS_FILE_PLAYLIST)) break;
        int32_t start = play ? 0 : (int32_t)read_le(p + 5, 4);
        if (start < 0) break;
        lms_file_t file = {.id = id, .kind = play ? p[5] : LMS_FILE_UNKNOWN};
        unsigned ticket = play ? lms_play_file(LMS_FILES_PHONE, &file) :
                                 lms_browse_folder(LMS_FILES_PHONE, id, start);
        if (!ticket) {
            reply[0] = REPLY_BUSY;
        } else {
            files_ticket = ticket;
            files_session = session;
            files_playing = play;
            put(ticket, 4);
        }
        return;
    }
    case CMD_FILE_RESULT:
    case CMD_FILE_ITEM: {
        bool item = p[0] == CMD_FILE_ITEM;
        if (len != (item ? 6 : 5)) break;
        if (!files_ticket || files_session != session || read_le(p + 1, 4) != files_ticket) {
            reply[0] = REPLY_STALE;
            return;
        }
        bool ready = lms_read_file_result(LMS_FILES_PHONE, files_ticket, &files_result);
        if (!item) {
            put(!ready ? 0 : files_result.success ? 1 : 2, 1);
            if (ready && files_result.success && !files_playing) {
                unsigned kinds = 0;
                for (int i = 0; i < files_result.count; ++i) kinds |= 1u << files_result.items[i].kind;
                put(files_result.total, 4);
                put(files_result.count, 1);
                put(kinds, 1);
            }
            return;
        }
        if (!ready || !files_result.success || files_playing || p[5] >= files_result.count) break;
        const lms_file_t *file = &files_result.items[p[5]];
        put(file->id, 4);
        put(file->kind, 1);
        put_text(file->name);
        return;
    }
    }
    reply[0] = REPLY_INVALID;
}

static void dispatch(const uint8_t *p, unsigned len)
{
    unsigned session = usb_network_session();
    switch (p[0]) {
    case CMD_STATUS: {
        if (len != 1) break;
        bool ready = lms_read_status(&playback);
        put(lms_is_online(), 1);
        put(ready, 1);
        if (!ready) return;
        put(playback.mode, 1);
        put(playback.volume < 0 ? 255 : playback.volume, 1);
        put((playback.muted ? 1 : 0) | (playback.volume_fixed ? 2 : 0) |
            (playback.powered ? 4 : 0) | (playback.refreshing ? 8 : 0), 1);
        put(playback.shuffle, 1);
        put(playback.repeat, 1);
        put(playback.player_number, 1);
        put(playback.player_count, 1);
        int elapsed = playback.elapsed;
        if (playback.mode == LMS_PLAYING && playback.duration > 0) {
            elapsed += (esp_timer_get_time() - playback.sampled_at) / 1000000;
            if (elapsed > playback.duration) elapsed = playback.duration;
        }
        put(elapsed, 4);
        put(playback.duration, 4);
        put_text(playback.player);
        return;
    }
    case CMD_TEXT:
        if (len != 2 || p[1] > 2) break;
        put_text(p[1] == 0 ? playback.title : p[1] == 1 ? playback.artist : playback.album);
        return;
    case CMD_PLAY: {
        if (len != 2 || p[1] > LMS_NEXT_PLAYER) break;
        lms_status_t status;
        if (!lms_read_status(&status)) reply[0] = REPLY_OFFLINE;
        else if (status.volume_fixed && (p[1] == LMS_MUTE || p[1] == LMS_VOLUME_UP || p[1] == LMS_VOLUME_DOWN))
            reply[0] = REPLY_INVALID;
        else if (!lms_send_action(p[1])) reply[0] = REPLY_BUSY;
        return;
    }
    case CMD_AUDIO_READ:
        if (len != 1) break;
        audio_session = 0;
        if (!session) reply[0] = REPLY_OFFLINE;
        else if (!audio_settings_read()) reply[0] = REPLY_BUSY;
        else audio_session = session;
        return;
    case CMD_AUDIO_STATE:
        if (len != 1) break;
        if (!session) {
            reply[0] = REPLY_OFFLINE;
            return;
        }
        audio_settings_snapshot(&audio);
        put(audio.state, 1);
        put(audio_session == session ? audio.count : 0, 1);
        put(audio.revision, 4);
        put(audio.saved_card, 2);
        return;
    case CMD_CARD:
    case CMD_OUTPUT: {
        if (len != (p[0] == CMD_CARD ? 2 : 3)) break;
        if (!session || session != audio_session || audio.state != AUDIO_READY || p[1] >= audio.count) {
            reply[0] = REPLY_STALE;
            return;
        }
        const audio_card_t *card = &audio.cards[p[1]];
        if (p[0] == CMD_CARD) {
            put(card->number, 1);
            put(card->editable, 1);
            put(card->output_count, 1);
            put_values(&card->values);
            put_text(card->name);
            return;
        }
        if (p[2] >= card->output_count) break;
        const audio_output_t *output = &card->outputs[p[2]];
        put(output->number, 2);
        put(output->rate_count, 1);
        for (unsigned i = 0; i < output->rate_count; ++i) put(output->rates[i], 4);
        put_text(output->name);
        return;
    }
    case CMD_SAVE: {
        if (len != 17 || p[16] > 1) break;
        uint32_t revision = read_le(p + 2, 4);
        if (!session || audio_session != session ||
            audio.state != AUDIO_READY || audio.revision != revision || p[1] >= audio.count) {
            reply[0] = REPLY_STALE;
            return;
        }
        const audio_card_t *card = &audio.cards[p[1]];
        audio_values_t values = {
            .output = (int16_t)read_le(p + 6, 2), .volume = p[8], .level = p[9],
            .processing = p[10], .rate = read_le(p + 11, 4), .dsd = p[15], .hdcd = p[16],
        };
        if (!audio_settings_compatible(card, &values)) {
            reply[0] = REPLY_INVALID;
        } else if (!audio_settings_save_revision(card, &values, revision, session)) {
            reply[0] = REPLY_STALE;
        } else {
            audio.state = AUDIO_SAVING;
        }
        return;
    }
    case CMD_BROWSE:
    case CMD_FILE_PLAY:
    case CMD_FILE_RESULT:
    case CMD_FILE_ITEM:
        file_command(p, len, session);
        return;
    }
    reply[0] = REPLY_INVALID;
}

static int access_control(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (atomic_load(&state) != PANEL_BLE_CONNECTED || atomic_load(&end_window))
        return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        return os_mbuf_append(ctxt->om, reply, reply_size) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
    }
    uint8_t command[MAX_COMMAND];
    uint16_t len = OS_MBUF_PKTLEN(ctxt->om);
    if (!len || len > sizeof(command) || os_mbuf_copydata(ctxt->om, 0, len, command))
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    reply[0] = REPLY_OK;
    reply_size = 1;
    dispatch(command, len);
    return 0;
}

static const struct ble_gatt_chr_def characteristics[] = {{
    .uuid = &control_uuid.u, .access_cb = access_control, .val_handle = &control_handle,
    .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE |
             BLE_GATT_CHR_F_READ_AUTHEN | BLE_GATT_CHR_F_WRITE_AUTHEN,
}, {0}};
static const struct ble_gatt_svc_def services[] = {{
    .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &service_uuid.u, .characteristics = characteristics,
}, {0}};

static void close_window(void)
{
    atomic_store(&end_window, true);
    xTaskNotifyGive(manager);
}

static int gap_event(struct ble_gap_event *event, void *arg)
{
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status || atomic_load(&end_window)) {
            close_window();
            break;
        }
        atomic_store(&pairing_started_ms, (unsigned)(esp_timer_get_time() / 1000));
        atomic_store(&state, PANEL_BLE_PAIRING);
        int rc = ble_gap_security_initiate(event->connect.conn_handle);
        if (rc && rc != BLE_HS_EALREADY) {
            ESP_LOGW(TAG, "Could not start Bluetooth security: %d", rc);
            close_window();
        }
        break;
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
        // The phone may have forgotten an old bond. A fresh passkey is
        // still required before the phone can use GATT.
        struct ble_gap_conn_desc desc;
        if (!atomic_load(&end_window) &&
            !ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) &&
            !ble_store_util_delete_peer(&desc.peer_id_addr)) {
            ESP_LOGI(TAG, "Replacing a stale phone bond");
            return BLE_GAP_REPEAT_PAIRING_RETRY;
        }
        return BLE_GAP_REPEAT_PAIRING_IGNORE;
    }
    case BLE_GAP_EVENT_PASSKEY_ACTION: {
        if (event->passkey.params.action != BLE_SM_IOACT_DISP) {
            ESP_LOGW(TAG, "Unexpected pairing action: %d", event->passkey.params.action);
            close_window();
            break;
        }
        struct ble_sm_io io = {.action = BLE_SM_IOACT_DISP, .passkey = esp_random() % 1000000};
        atomic_store(&passkey, io.passkey);
        ESP_LOGI(TAG, "Pairing code displayed on panel");
        if (ble_sm_inject_io(event->passkey.conn_handle, &io)) close_window();
        break;
    }
    case BLE_GAP_EVENT_ENC_CHANGE: {
        struct ble_gap_conn_desc desc;
        atomic_store(&passkey, -1);
        if (event->enc_change.status || ble_gap_conn_find(event->enc_change.conn_handle, &desc) ||
            !desc.sec_state.encrypted || !desc.sec_state.authenticated) {
            ESP_LOGW(TAG, "Phone authentication failed: %d", event->enc_change.status);
            close_window();
        } else {
            atomic_store(&state, PANEL_BLE_CONNECTED);
            ESP_LOGI(TAG, "Phone authenticated");
        }
        break;
    }
    case BLE_GAP_EVENT_DISCONNECT:
        close_window();
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        close_window();
        break;
    }
    return 0;
}

static void on_sync(void)
{
    if (atomic_load(&end_window)) return;
    uint8_t addr;
    struct ble_hs_adv_fields fields = {
        .flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
        .name = (const uint8_t *)name, .name_len = sizeof(name) - 1, .name_is_complete = 1,
        .uuids128 = &service_uuid, .num_uuids128 = 1, .uuids128_is_complete = 1,
    };
    struct ble_gap_adv_params params = {
        .conn_mode = BLE_GAP_CONN_MODE_UND, .disc_mode = BLE_GAP_DISC_MODE_GEN,
    };
    int rc = ble_hs_id_infer_auto(0, &addr);
    if (!rc) rc = ble_gap_adv_set_fields(&fields);
    if (!rc) rc = ble_gap_adv_start(addr, NULL, WINDOW_MS, &params, gap_event, NULL);
    if (rc) {
        ESP_LOGW(TAG, "Advertising failed: %d", rc);
        close_window();
    } else {
        atomic_store(&state, PANEL_BLE_AVAILABLE);
        ESP_LOGI(TAG, "Advertising for 60 seconds");
    }
}

static void on_reset(int reason)
{
    ESP_LOGW(TAG, "Host reset: %d", reason);
    close_window();
}

static void host_task(void *arg)
{
    nimble_port_run();
    xSemaphoreGive(host_exited);
    vTaskDelete(NULL);
}

static void manage_ble(void *arg)
{
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (panel_ble_state() != PANEL_BLE_STARTING) continue;
        if (nimble_port_init() != ESP_OK) {
            atomic_store(&state, PANEL_BLE_ERROR);
            continue;
        }
        ble_hs_cfg.reset_cb = on_reset;
        ble_hs_cfg.sync_cb = on_sync;
        ble_hs_cfg.sm_io_cap = BLE_HS_IO_DISPLAY_ONLY;
        ble_hs_cfg.sm_sc = 1;
        ble_hs_cfg.sm_mitm = 1;
        ble_hs_cfg.sm_bonding = 1;
        ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
        ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
        ble_store_config_init();
        ble_svc_gap_init();
        ble_svc_gatt_init();
        int rc = ble_gatts_count_cfg(services);
        if (!rc) rc = ble_gatts_add_svcs(services);
        if (!rc) rc = ble_svc_gap_device_name_set(name);
        reply[0] = REPLY_INVALID;
        reply_size = 1;
        audio_session = 0;
        files_ticket = 0;
        if (rc || xTaskCreate(host_task, "ble_host", 6144, NULL, 5, NULL) != pdPASS) {
            nimble_port_deinit();
            atomic_store(&state, PANEL_BLE_ERROR);
            continue;
        }

        unsigned started_ms = (unsigned)(esp_timer_get_time() / 1000);
        while (!atomic_load(&end_window)) {
            panel_ble_state_t current = panel_ble_state();
            unsigned window_start = current == PANEL_BLE_PAIRING ? atomic_load(&pairing_started_ms) : started_ms;
            unsigned now = (unsigned)(esp_timer_get_time() / 1000);
            if (current != PANEL_BLE_CONNECTED && now - window_start >= WINDOW_MS) break;
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(250));
        }
        atomic_store(&end_window, true);
        atomic_store(&passkey, -1);
        // nimble_port_stop stops advertising and tears down active links.
        rc = nimble_port_stop();
        if (!rc) {
            xSemaphoreTake(host_exited, portMAX_DELAY);
            rc = nimble_port_deinit();
        }
        ESP_LOGI(TAG, "Bluetooth closed: %d", rc);
        atomic_store(&state, rc ? PANEL_BLE_ERROR : PANEL_BLE_OFF);
    }
}

void panel_ble_toggle(void)
{
    if (!manager) return;
    panel_ble_state_t current = panel_ble_state();
    if (current == PANEL_BLE_OFF || current == PANEL_BLE_ERROR) {
        atomic_store(&end_window, false);
        atomic_store(&state, PANEL_BLE_STARTING);
        xTaskNotifyGive(manager);
    } else {
        close_window();
    }
}

void panel_ble_start(void)
{
    host_exited = xSemaphoreCreateBinary();
    if (!host_exited || xTaskCreate(manage_ble, "ble_manage", 4096, NULL, 4, &manager) != pdPASS) {
        atomic_store(&state, PANEL_BLE_ERROR);
        return;
    }
    panel_ble_toggle();
}
