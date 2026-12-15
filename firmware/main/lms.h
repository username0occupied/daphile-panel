#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    LMS_STOPPED, LMS_PLAYING, LMS_PAUSED,
} lms_mode_t;

typedef struct {
    unsigned session;
    char player_id[64];
    char player[100];
    char title[240];
    char artist[160];
    char album[160];
    lms_mode_t mode;
    bool powered;
    bool muted;
    bool volume_fixed;
    bool refreshing;
    int volume;
    int shuffle;
    int repeat;
    int elapsed;
    int duration;
    int player_number;
    int player_count;
    int64_t sampled_at;
} lms_status_t;

typedef enum {
    LMS_TOGGLE_PLAY, LMS_PREVIOUS, LMS_NEXT, LMS_VOLUME_UP, LMS_VOLUME_DOWN,
    LMS_MUTE, LMS_SHUFFLE, LMS_REPEAT, LMS_POWER, LMS_NEXT_PLAYER,
} lms_action_t;

enum { LMS_FILES_PER_PAGE = 6 };

typedef enum {
    LMS_FILE_UNKNOWN, LMS_FILE_FOLDER, LMS_FILE_TRACK, LMS_FILE_PLAYLIST,
} lms_file_kind_t;

typedef struct {
    int32_t id;
    lms_file_kind_t kind;
    char name[144];
} lms_file_t;

typedef struct {
    bool success;
    int total;
    int count;
    lms_file_t items[LMS_FILES_PER_PAGE];
} lms_file_result_t;

void lms_start(void);
bool lms_is_online(void);
bool lms_read_status(lms_status_t *status);
bool lms_send_action(lms_action_t action);
typedef enum { LMS_FILES_PANEL, LMS_FILES_PHONE, LMS_FILES_CLIENT_COUNT } lms_files_client_t;

unsigned lms_browse_folder(lms_files_client_t client, int32_t folder_id, int start);
unsigned lms_play_file(lms_files_client_t client, const lms_file_t *file);
bool lms_read_file_result(lms_files_client_t client, unsigned ticket, lms_file_result_t *result);
