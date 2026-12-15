#pragma once

#include <stdbool.h>
#include <stdint.h>

enum {
    AUDIO_MAX_CARDS = 8, AUDIO_MAX_OUTPUTS = 8, AUDIO_MAX_RATES = 20,
    AUDIO_DISABLED = -1,
};

typedef enum { AUDIO_BITPERFECT, AUDIO_RESTORE_VOLUME, AUDIO_FIXED_START } audio_volume_t;
typedef enum { AUDIO_PCM_AUTO, AUDIO_PCM_MAX, AUDIO_PCM_SYNC, AUDIO_BRUTEFIR, AUDIO_PCM_TO_DSD } audio_processing_t;
typedef enum { AUDIO_DSD_PCM, AUDIO_DSD_DOP, AUDIO_DSD_NATIVE } audio_dsd_t;

typedef struct {
    int output;
    audio_volume_t volume;
    unsigned level;
    audio_processing_t processing;
    unsigned rate;
    audio_dsd_t dsd;
    bool hdcd;
} audio_values_t;

typedef struct {
    char name[64];
    int number;
    unsigned native_dsd_threshold;
    unsigned rate_count;
    unsigned rates[AUDIO_MAX_RATES];
} audio_output_t;

typedef struct {
    char name[80];
    char checksum[33];
    unsigned number;
    unsigned output_count;
    bool editable;
    bool hardware_volume;
    audio_output_t outputs[AUDIO_MAX_OUTPUTS];
    audio_values_t values;
} audio_card_t;

typedef enum {
    AUDIO_IDLE, AUDIO_READING, AUDIO_READY, AUDIO_SAVING,
    AUDIO_UNAVAILABLE, AUDIO_CHANGED_REMOTELY, AUDIO_SAVE_UNCONFIRMED,
} audio_state_t;

typedef struct {
    audio_state_t state;
    unsigned count;
    int saved_card;
    uint32_t revision;
    audio_card_t cards[AUDIO_MAX_CARDS];
} audio_catalog_t;

void audio_settings_start(void);
bool audio_settings_read(void);
bool audio_settings_save(const audio_card_t *card, const audio_values_t *values);
void audio_settings_snapshot(audio_catalog_t *catalog);
const audio_output_t *audio_find_output(const audio_card_t *card, int number);
bool audio_values_equal(const audio_values_t *a, const audio_values_t *b);
bool audio_settings_compatible(const audio_card_t *card, const audio_values_t *values);

// Save only against the catalog version and USB peer seen by the editor.
bool audio_settings_save_revision(const audio_card_t *card, const audio_values_t *values,
                                  uint32_t revision, unsigned session);
