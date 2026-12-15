#include "lms.h"
#include "usb_network.h"

#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

enum {
    LMS_PORT = 9090,
    RETRY_MS = 1500,
    STATUS_INTERVAL_MS = 800,
    PLAYER_GRACE_MS = 3500,
    PLAYERS_INTERVAL_MS = 8000,
    SOCKET_TIMEOUT_MS = 1200,
    FILE_TIMEOUT_MS = 6500,
    MAX_PLAYERS = 8,
};

static const char *TAG = "lms";
static atomic_uint online_session;
static SemaphoreHandle_t status_lock;
static QueueHandle_t actions;
static lms_status_t current_status;
static struct {
    lms_file_result_t data;
    unsigned ticket;
} file_results[LMS_FILES_CLIENT_COUNT];

typedef enum { REQUEST_CONTROL, REQUEST_BROWSE, REQUEST_PLAY_FILE } request_kind_t;

typedef struct {
    char id[sizeof(current_status.player_id)];
    char name[sizeof(current_status.player)];
    bool connected;
} player_t;

typedef struct {
    request_kind_t kind;
    lms_action_t action;
    unsigned ticket;
    lms_files_client_t file_client;
    int32_t file_id;
    int start;
    lms_file_kind_t file_kind;
    unsigned session;
    char player_id[sizeof(current_status.player_id)];
    int64_t deadline;
} action_request_t;

bool lms_is_online(void)
{
    unsigned session = usb_network_session();
    return session && session == atomic_load(&online_session);
}

bool lms_read_status(lms_status_t *status)
{
    xSemaphoreTake(status_lock, portMAX_DELAY);
    *status = current_status;
    xSemaphoreGive(status_lock);
    unsigned session = usb_network_session();
    return session && status->session == session &&
           session == atomic_load(&online_session) && status->player_id[0];
}

bool lms_send_action(lms_action_t action)
{
    lms_status_t status;
    if (!lms_read_status(&status)) {
        return false;
    }
    if (status.refreshing && action != LMS_NEXT_PLAYER) return false;
    action_request_t request = {
        .action = action,
        .session = status.session,
        .deadline = esp_timer_get_time() + 1500000,
    };
    strcpy(request.player_id, status.player_id);
    return xQueueSend(actions, &request, 0) == pdTRUE;
}

static unsigned submit_file_request(action_request_t *request)
{
    static unsigned next_ticket[LMS_FILES_CLIENT_COUNT];
    unsigned *next = &next_ticket[request->file_client];
    request->ticket = ++(*next);
    if (!request->ticket) request->ticket = ++(*next);
    request->deadline = esp_timer_get_time() + FILE_TIMEOUT_MS * 1000LL;
    return xQueueSend(actions, request, 0) == pdTRUE ? request->ticket : 0;
}

unsigned lms_browse_folder(lms_files_client_t client, int32_t folder_id, int start)
{
    unsigned session = usb_network_session();
    if (!session || session != atomic_load(&online_session) || start < 0) return 0;
    action_request_t request = {
        .kind = REQUEST_BROWSE, .file_client = client, .session = session, .file_id = folder_id, .start = start,
    };
    return submit_file_request(&request);
}

unsigned lms_play_file(lms_files_client_t client, const lms_file_t *file)
{
    if (!file->id || (file->kind != LMS_FILE_TRACK && file->kind != LMS_FILE_PLAYLIST && file->kind != LMS_FILE_FOLDER)) return 0;
    lms_status_t status;
    if (!lms_read_status(&status) || status.refreshing) return 0;
    action_request_t request = {
        .kind = REQUEST_PLAY_FILE, .file_client = client, .session = status.session, .file_id = file->id, .file_kind = file->kind,
    };
    strcpy(request.player_id, status.player_id);
    return submit_file_request(&request);
}

bool lms_read_file_result(lms_files_client_t client, unsigned ticket, lms_file_result_t *result)
{
    xSemaphoreTake(status_lock, portMAX_DELAY);
    bool available = ticket && ticket == file_results[client].ticket;
    if (available) *result = file_results[client].data;
    xSemaphoreGive(status_lock);
    return available;
}

static void publish_file_result(const action_request_t *request, const lms_file_result_t *result)
{
    xSemaphoreTake(status_lock, portMAX_DELAY);
    file_results[request->file_client].data = *result;
    file_results[request->file_client].ticket = request->ticket;
    xSemaphoreGive(status_lock);
}

static void publish_status(const lms_status_t *status)
{
    xSemaphoreTake(status_lock, portMAX_DELAY);
    current_status = *status;
    xSemaphoreGive(status_lock);
}

static bool wait_socket(int fd, bool writable, int64_t deadline)
{
    int64_t remaining = deadline - esp_timer_get_time();
    if (remaining <= 0) {
        return false;
    }
    struct timeval timeout = {
        .tv_sec = remaining / 1000000,
        .tv_usec = remaining % 1000000,
    };
    fd_set ready;
    FD_ZERO(&ready);
    FD_SET(fd, &ready);
    return select(fd + 1, writable ? NULL : &ready, writable ? &ready : NULL, NULL, &timeout) == 1;
}

static int connect_to_peer(uint32_t address)
{
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        return -1;
    }
    const struct sockaddr_in peer = {
        .sin_family = AF_INET,
        .sin_port = htons(LMS_PORT),
        .sin_addr.s_addr = address,
    };
    if (fcntl(fd, F_SETFL, O_NONBLOCK) == 0) {
        if (connect(fd, (const struct sockaddr *)&peer, sizeof(peer)) == 0) {
            return fd;
        }
        if (errno == EINPROGRESS && wait_socket(fd, true, esp_timer_get_time() + SOCKET_TIMEOUT_MS * 1000)) {
            int error = 0;
            socklen_t length = sizeof(error);
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) == 0 && error == 0) {
                return fd;
            }
        }
    }
    close(fd);
    return -1;
}

static bool exchange_with_timeout(int fd, const char *query, char *line, size_t capacity, int timeout_ms)
{
    size_t length = strlen(query);
    int64_t deadline = esp_timer_get_time() + timeout_ms * 1000LL;
    size_t sent = 0;
    while (sent < length && wait_socket(fd, true, deadline)) {
        ssize_t size = send(fd, query + sent, length - sent, 0);
        if (size <= 0) {
            return false;
        }
        sent += size;
    }
    if (sent != length) {
        return false;
    }

    size_t used = 0;
    while (used + 1 < capacity && wait_socket(fd, false, deadline)) {
        ssize_t size = recv(fd, line + used, capacity - used - 1, 0);
        if (size <= 0) {
            return false;
        }
        char *end = memchr(line + used, '\n', size);
        used += size;
        if (end) {
            if (end > line && end[-1] == '\r') {
                --end;
            }
            *end = '\0';
            return true;
        }
    }
    return false;
}

static bool exchange(int fd, const char *query, char *line, size_t capacity)
{
    return exchange_with_timeout(fd, query, line, capacity, SOCKET_TIMEOUT_MS);
}

static bool check_version(int fd, char *reply, size_t capacity)
{
    return exchange(fd, "version ?\n", reply, capacity) && strncmp(reply, "version ", 8) == 0 &&
           reply[8] >= '0' && reply[8] <= '9';
}

static int hex_digit(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

static void decode_token(char *out, size_t capacity, const char *in)
{
    size_t used = 0;
    while (*in && used + 1 < capacity) {
        unsigned char ch = *in++;
        if (ch == '%' && in[0] && in[1]) {
            int first = hex_digit(in[0]);
            int second = hex_digit(in[1]);
            if (first >= 0 && second >= 0) {
                ch = first * 16 + second;
                in += 2;
            }
        }
        out[used++] = ch < 32 || ch == 127 ? ' ' : ch;
    }
    // Remove any incomplete UTF-8 character at the buffer boundary.
    if (*in && used && ((unsigned char)out[used - 1] & 0x80)) {
        size_t start = used - 1;
        while (start && ((unsigned char)out[start] & 0xc0) == 0x80) --start;
        unsigned char lead = out[start];
        size_t expected = lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : lead >= 0xc0 ? 2 : 1;
        if (used - start < expected) used = start;
    }
    out[used] = '\0';
}

// LMS can escape the separator along with the field name and value.
static char *split_field(char *token)
{
    for (char *separator = token; *separator; ++separator) {
        if (*separator == ':') {
            *separator = '\0';
            return separator + 1;
        }
        if (separator[0] == '%' && separator[1] == '3' &&
            (separator[2] == 'A' || separator[2] == 'a')) {
            *separator = '\0';
            return separator + 3;
        }
    }
    return NULL;
}

static bool file_number(const char *value, int32_t *out)
{
    char *end;
    long number = strtol(value, &end, 10);
    if (end == value || *end || number < INT32_MIN || number > INT32_MAX) return false;
    *out = (int32_t)number;
    return true;
}

static lms_file_kind_t file_kind(const char *value)
{
    if (!strcmp(value, "folder") || !strcmp(value, "dir")) return LMS_FILE_FOLDER;
    if (!strcmp(value, "track") || !strcmp(value, "audio")) return LMS_FILE_TRACK;
    if (!strcmp(value, "playlist")) return LMS_FILE_PLAYLIST;
    return LMS_FILE_UNKNOWN;
}

static void parse_directory(char *reply, lms_file_result_t *result)
{
    char *save = NULL;
    char *verb = strtok_r(reply, " ", &save);
    if (!verb || strcmp(verb, "musicfolder")) return;

    lms_file_t *entry = NULL;
    for (char *token = strtok_r(NULL, " ", &save); token; token = strtok_r(NULL, " ", &save)) {
        char *value = split_field(token);
        if (!value) continue;
        if (!strcmp(token, "count")) {
            int32_t total;
            if (file_number(value, &total) && total >= 0) {
                result->total = total;
                result->success = true;
            }
        } else if (!strcmp(token, "id")) {
            entry = NULL;
            if (result->count < LMS_FILES_PER_PAGE) {
                entry = &result->items[result->count++];
                file_number(value, &entry->id);
            }
        } else if (entry && !strcmp(token, "type")) {
            entry->kind = file_kind(value);
        } else if (entry && (!strcmp(token, "filename") || !strcmp(token, "title"))) {
            decode_token(entry->name, sizeof(entry->name), value);
        }
    }
}

static bool handle_file_request(int fd, const action_request_t *request, char *reply, size_t capacity)
{
    lms_file_result_t result = {0};
    char query[160];
    if (request->kind == REQUEST_BROWSE) {
        int used = snprintf(query, sizeof(query), "musicfolder %d %d", request->start, LMS_FILES_PER_PAGE);
        if (request->file_id) {
            used += snprintf(query + used, sizeof(query) - used, " folder_id:%" PRId32, request->file_id);
        }
        strcpy(query + used, "\n");
    } else {
        const char *field = request->file_kind == LMS_FILE_FOLDER ? "folder_id" :
                            request->file_kind == LMS_FILE_PLAYLIST ? "playlist_id" : "track_id";
        snprintf(query, sizeof(query), "%s playlistcontrol cmd:load %s:%" PRId32 "\n",
                 request->player_id, field, request->file_id);
    }

    bool connected = exchange_with_timeout(fd, query, reply, capacity, FILE_TIMEOUT_MS);
    if (connected && request->kind == REQUEST_BROWSE) {
        parse_directory(reply, &result);
        if (result.success) ESP_LOGI(TAG, "Music folder page at %d: %d of %d items", request->start, result.count, result.total);
    } else if (connected) {
        char *save = NULL;
        char *player = strtok_r(reply, " ", &save);
        char *verb = strtok_r(NULL, " ", &save);
        char player_id[sizeof(request->player_id)];
        if (player && verb && !strcmp(verb, "playlistcontrol")) {
            decode_token(player_id, sizeof(player_id), player);
            if (!strcmp(player_id, request->player_id)) {
                for (char *token = strtok_r(NULL, " ", &save); token; token = strtok_r(NULL, " ", &save)) {
                    char *value = split_field(token);
                    int32_t count;
                    if (value && !strcmp(token, "count") && file_number(value, &count) && count > 0) result.success = true;
                }
            }
        }
        if (result.success) ESP_LOGI(TAG, "Music file started");
    }
    publish_file_result(request, &result);
    return connected;
}

static bool valid_player_id(const char *id)
{
    if (!*id) return false;
    for (; *id; ++id) {
        if ((*id >= 'a' && *id <= 'z') || (*id >= 'A' && *id <= 'Z') ||
            (*id >= '0' && *id <= '9') || *id == ':' || *id == '.' || *id == '-' || *id == '_') {
            continue;
        }
        return false;
    }
    return true;
}

static int read_players(int fd, player_t *players, char *reply, size_t capacity)
{
    char query[32];
    snprintf(query, sizeof(query), "players 0 %d\n", MAX_PLAYERS);
    if (!exchange(fd, query, reply, capacity) || strncmp(reply, "players ", 8) != 0) {
        return -1;
    }
    int count = 0;
    player_t player = {0};
    char *save = NULL;
    for (char *token = strtok_r(reply, " ", &save); token; token = strtok_r(NULL, " ", &save)) {
        char *value = split_field(token);
        if (!value) continue;
        if (strcmp(token, "playerindex") == 0) {
            if (player.connected && valid_player_id(player.id) && count < MAX_PLAYERS) players[count++] = player;
            player = (player_t){0};
        } else if (strcmp(token, "playerid") == 0) {
            decode_token(player.id, sizeof(player.id), value);
        } else if (strcmp(token, "name") == 0) {
            decode_token(player.name, sizeof(player.name), value);
        } else if (strcmp(token, "connected") == 0) {
            player.connected = strcmp(value, "1") == 0;
        }
    }
    if (player.connected && valid_player_id(player.id) && count < MAX_PLAYERS) players[count++] = player;
    return count;
}

static int seconds(const char *field)
{
    double value = strtod(field, NULL);
    return value > 0 && value < 10000000 ? (int)value : 0;
}

static bool read_status(int fd, const player_t *player, lms_status_t *status, char *reply, size_t capacity)
{
    char query[112];
    snprintf(query, sizeof(query), "%s status - 1 tags:al\n", player->id);
    if (!exchange(fd, query, reply, capacity)) return false;

    char *save = NULL;
    char *token = strtok_r(reply, " ", &save);
    char response_id[sizeof(player->id)];
    if (!token) return false;
    decode_token(response_id, sizeof(response_id), token);
    token = strtok_r(NULL, " ", &save);
    if (strcmp(response_id, player->id) || !token || strcmp(token, "status")) return false;

    lms_status_t updated = {
        .session = status->session,
        .powered = true,
        .volume = -1,
        .player_count = status->player_count,
        .player_number = status->player_number,
    };
    strcpy(updated.player_id, player->id);
    strcpy(updated.player, player->name[0] ? player->name : player->id);
    bool connected = true;
    bool player_seen = false;
    char stream_title[sizeof(updated.title)] = {0};
    while ((token = strtok_r(NULL, " ", &save))) {
        char *value = split_field(token);
        if (!value) continue;
        char key[48];
        decode_token(key, sizeof(key), token);
        if (strcmp(key, "player_connected") == 0) {
            connected = strcmp(value, "1") == 0;
            player_seen = true;
        } else if (strcmp(key, "player_name") == 0) {
            decode_token(updated.player, sizeof(updated.player), value);
            player_seen = true;
        } else if (strcmp(key, "power") == 0) {
            updated.powered = strcmp(value, "0") != 0;
        } else if (strcmp(key, "mode") == 0) {
            updated.mode = strcmp(value, "play") == 0 ? LMS_PLAYING :
                           strcmp(value, "pause") == 0 ? LMS_PAUSED : LMS_STOPPED;
            player_seen = true;
        } else if (strcmp(key, "time") == 0) {
            updated.elapsed = seconds(value);
        } else if (strcmp(key, "duration") == 0) {
            updated.duration = seconds(value);
        } else if (strcmp(key, "mixer volume") == 0) {
            int volume = atoi(value);
            updated.muted = value[0] == '-';
            if (volume >= -100 && volume <= 100) updated.volume = abs(volume);
        } else if (strcmp(key, "digital_volume_control") == 0) {
            updated.volume_fixed = strcmp(value, "0") == 0;
        } else if (strcmp(key, "playlist repeat") == 0) {
            updated.repeat = atoi(value);
        } else if (strcmp(key, "playlist shuffle") == 0) {
            updated.shuffle = atoi(value);
        } else if (strcmp(key, "title") == 0) {
            decode_token(updated.title, sizeof(updated.title), value);
        } else if (strcmp(key, "artist") == 0) {
            decode_token(updated.artist, sizeof(updated.artist), value);
        } else if (strcmp(key, "album") == 0) {
            decode_token(updated.album, sizeof(updated.album), value);
        } else if (strcmp(key, "current_title") == 0) {
            decode_token(stream_title, sizeof(stream_title), value);
        }
    }
    if (stream_title[0]) strcpy(updated.title, stream_title);
    if (!connected || !player_seen) updated.player_id[0] = '\0';
    updated.sampled_at = esp_timer_get_time();
    *status = updated;
    return true;
}

static bool send_player_command(int fd, lms_action_t action, const lms_status_t *status, char *reply, size_t capacity)
{
    char command[32];
    switch (action) {
    case LMS_TOGGLE_PLAY: strcpy(command, "pause"); break;
    case LMS_PREVIOUS: strcpy(command, "playlist index -1"); break;
    case LMS_NEXT: strcpy(command, "playlist index +1"); break;
    case LMS_VOLUME_UP: strcpy(command, "mixer volume +5"); break;
    case LMS_VOLUME_DOWN: strcpy(command, "mixer volume -5"); break;
    case LMS_MUTE: strcpy(command, "mixer muting toggle"); break;
    case LMS_SHUFFLE: snprintf(command, sizeof(command), "playlist shuffle %d", (status->shuffle == 1 ? 2 : status->shuffle == 2 ? 0 : 1)); break;
    case LMS_REPEAT: snprintf(command, sizeof(command), "playlist repeat %d", (status->repeat == 1 ? 2 : status->repeat == 2 ? 0 : 1)); break;
    case LMS_POWER: strcpy(command, status->powered ? "power 0" : "power 1"); break;
    default: return true;
    }
    if (status->volume_fixed && (action == LMS_VOLUME_UP || action == LMS_VOLUME_DOWN || action == LMS_MUTE)) return true;
    char query[112];
    snprintf(query, sizeof(query), "%s %s\n", status->player_id, command);
    bool ok = exchange(fd, query, reply, capacity);
    if (ok) ESP_LOGI(TAG, "Player command: %s", command);
    return ok;
}

static void lms_task(void *arg)
{
    static player_t players[MAX_PLAYERS];
    static char reply[8192];
    lms_status_t status = {0};
    char selected_id[sizeof(status.player_id)] = {0};
    int fd = -1;
    unsigned last_session = 0;
    uint32_t last_peer = 0;
    int64_t next_status = 0;
    int64_t next_players = 0;
    int count = 0;
    int selected = -1;

    for (;;) {
        unsigned session = usb_network_session();
        uint32_t peer = usb_network_peer();
        if (session != last_session || peer != last_peer) {
            if (fd >= 0) {
                close(fd);
                fd = -1;
            }
            atomic_store(&online_session, 0);
            last_session = session;
            last_peer = peer;
            next_status = 0;
            next_players = 0;
            status = (lms_status_t){.session = session};
            publish_status(&status);
            count = 0;
        }

        bool ok = true;
        int64_t now = esp_timer_get_time();
        if (session && now >= next_status) {
            bool connecting = fd < 0;
            if (connecting) {
                fd = connect_to_peer(peer);
                ok = fd >= 0 && check_version(fd, reply, sizeof(reply));
                if (ok) {
                    atomic_store(&online_session, session);
                    ESP_LOGI(TAG, "LMS replied to version query");
                }
            }

            bool hold_player = status.player_id[0] && now - status.sampled_at < PLAYER_GRACE_MS * 1000LL;
            if (ok && now >= next_players) {
                count = read_players(fd, players, reply, sizeof(reply));
                ok = count >= 0;
                selected = -1;
                for (int i = 0; i < count; ++i) {
                    if (strcmp(players[i].id, selected_id) == 0) {
                        selected = i;
                        break;
                    }
                }
                if (selected < 0 && count > 0 && !hold_player) selected = 0;
                next_players = now + (selected >= 0 ? PLAYERS_INTERVAL_MS : RETRY_MS) * 1000LL;
            }
            lms_status_t updated = {.session = session};
            if (ok && selected >= 0 && selected < count) {
                strcpy(selected_id, players[selected].id);
                updated.player_count = count;
                updated.player_number = selected + 1;
                ok = read_status(fd, &players[selected], &updated, reply, sizeof(reply));
            }
            if (ok) {
                if (updated.player_id[0]) {
                    if (status.refreshing || strcmp(status.player_id, updated.player_id)) {
                        ESP_LOGI(TAG, "Playback status received for player %d/%d", updated.player_number, updated.player_count);
                    }
                    status = updated;
                } else {
                    if (status.player_id[0] && !status.refreshing) {
                        ESP_LOGI(TAG, "Selected player status unavailable; checking again");
                    }
                    if (hold_player) status.refreshing = true;
                    else status = updated;
                    int64_t retry_players_at = now + RETRY_MS * 1000LL;
                    if (next_players > retry_players_at) next_players = retry_players_at;
                }
                publish_status(&status);
            }
            next_status = esp_timer_get_time() + (count > 0 ? STATUS_INTERVAL_MS : RETRY_MS) * 1000LL;
        }

        action_request_t request;
        if (ok && xQueueReceive(actions, &request, pdMS_TO_TICKS(40)) == pdTRUE) {
            bool current = fd >= 0 && request.session == usb_network_session() &&
                           request.deadline >= esp_timer_get_time();
            bool player_matches = count > 0 && request.player_id[0] && !strcmp(request.player_id, status.player_id);
            if (request.kind != REQUEST_CONTROL) {
                if (current && (request.kind == REQUEST_BROWSE || (player_matches && !status.refreshing))) {
                    ok = handle_file_request(fd, &request, reply, sizeof(reply));
                    if (request.kind == REQUEST_PLAY_FILE) next_status = 0;
                } else {
                    const lms_file_result_t failed = {0};
                    publish_file_result(&request, &failed);
                }
            } else if (current && player_matches && request.action == LMS_NEXT_PLAYER) {
                selected = (selected + 1) % count;
                strcpy(selected_id, players[selected].id);
                status.player_id[0] = '\0';
                publish_status(&status);
                next_status = 0;
            } else if (current && player_matches && !status.refreshing) {
                ok = send_player_command(fd, request.action, &status, reply, sizeof(reply));
                next_status = 0;
            }
        }

        if (!ok) {
            if (fd >= 0) close(fd);
            fd = -1;
            if (atomic_exchange(&online_session, 0)) ESP_LOGI(TAG, "LMS stopped responding");
            next_status = esp_timer_get_time() + RETRY_MS * 1000LL;
            next_players = 0;
        }
    }
}

void lms_start(void)
{
    status_lock = xSemaphoreCreateMutex();
    actions = xQueueCreate(8, sizeof(action_request_t));
    ESP_ERROR_CHECK(status_lock && actions ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreate(lms_task, "lms", 6144, NULL, 4, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}
