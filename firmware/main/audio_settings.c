#include "audio_settings.h"
#include "usb_network.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_http_client.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/ip4_addr.h"

enum { CARD_HTML_CAP = 32768, FORM_CAP = 8192, FIELD_COUNT = 100 };
static const char *TAG = "audio_settings";
static const char card_marker[] = "<fieldset id='audiodev-";
static const char *const volume_values[] = {"bitperfect", "keep", "reset"};
static const char *const processing_values[] = {"exception", "async", "sync", "drceq", "pcm2dsd"};
static const char *const dsd_values[] = {"off", "on", "native"};

typedef struct {
    char name[26];
    char value[80];
} form_field_t;

typedef struct {
    form_field_t fields[FIELD_COUNT];
    unsigned count;
    bool overflow;
} audio_form_t;

typedef struct {
    unsigned session;
    uint32_t peer;
    uint32_t signature;
    bool save;
    unsigned card;
    char checksum[33];
    audio_values_t original;
    audio_values_t values;
} audio_request_t;

static SemaphoreHandle_t state_lock;
static QueueHandle_t requests;
static audio_catalog_t published;
static audio_catalog_t catalog;
static audio_form_t form;
static audio_form_t save_form;
static unsigned target_card;
static uint32_t form_signatures[AUDIO_MAX_CARDS];
static uint32_t catalog_revision;
static unsigned published_session;
static uint32_t published_signatures[AUDIO_MAX_CARDS];
static char *html;
static char *request_url;

static const char *form_get(const audio_form_t *data, const char *name)
{
    for (unsigned i = 0; i < data->count; ++i) {
        if (!strcmp(data->fields[i].name, name)) return data->fields[i].value;
    }
    return "";
}

static void form_set(audio_form_t *data, const char *name, const char *value)
{
    if (strlen(name) >= sizeof(data->fields[0].name) || strlen(value) >= sizeof(data->fields[0].value)) {
        data->overflow = true;
        return;
    }
    unsigned i = 0;
    while (i < data->count && strcmp(data->fields[i].name, name)) ++i;
    if (i == FIELD_COUNT) {
        data->overflow = true;
        return;
    }
    if (i == data->count) ++data->count;
    strcpy(data->fields[i].name, name);
    strcpy(data->fields[i].value, value);
}

static bool unsigned_value(const char *text, unsigned max, unsigned *result)
{
    if (!isdigit((unsigned char)*text)) return false;
    char *end;
    unsigned long value = strtoul(text, &end, 10);
    if (*end || value > max) return false;
    *result = value;
    return true;
}

static void copy_html_text(char *dest, size_t cap, const char *start, const char *end)
{
    static const struct { const char *entity; char value; } entities[] = {
        {"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&#39;", '\''}, {"&apos;", '\''},
    };
    size_t used = 0;
    while (start < end && used + 1 < cap) {
        if (*start == '&') {
            bool replaced = false;
            for (unsigned i = 0; i < sizeof(entities) / sizeof(entities[0]); ++i) {
                size_t len = strlen(entities[i].entity);
                if ((size_t)(end - start) >= len && !memcmp(start, entities[i].entity, len)) {
                    dest[used++] = entities[i].value;
                    start += len;
                    replaced = true;
                    break;
                }
            }
            if (replaced) continue;
        }
        dest[used++] = *start++;
    }
    if (start < end && ((unsigned char)*start & 0xc0) == 0x80) {
        while (used && (dest[--used] & 0xc0) == 0x80) {}
    }
    dest[used] = '\0';
}

static const char *tag_end(const char *tag)
{
    char quote = 0;
    for (const char *p = tag; *p; ++p) {
        if (quote && *p == quote) quote = 0;
        else if (!quote && (*p == '\'' || *p == '"')) quote = *p;
        else if (!quote && *p == '>') return p;
    }
    return NULL;
}

static bool attribute(const char *tag, const char *end, const char *name, char *out, size_t cap)
{
    const char *p = tag;
    while (p < end && !isspace((unsigned char)*p)) ++p;
    while (p < end) {
        while (p < end && isspace((unsigned char)*p)) ++p;
        const char *key = p;
        while (p < end && *p != '=' && !isspace((unsigned char)*p)) ++p;
        size_t key_len = p - key;
        while (p < end && isspace((unsigned char)*p)) ++p;
        const char *value = p;
        const char *stop = p;
        if (p < end && *p == '=') {
            do { ++p; } while (p < end && isspace((unsigned char)*p));
            if (p < end && (*p == '\'' || *p == '"')) {
                char quote = *p++;
                value = p;
                while (p < end && *p != quote) ++p;
                stop = p;
                if (p < end) ++p;
            } else {
                value = p;
                while (p < end && !isspace((unsigned char)*p)) ++p;
                stop = p;
            }
        }
        if (key_len == strlen(name) && !memcmp(key, name, key_len)) {
            if (out) copy_html_text(out, cap, value, stop);
            return true;
        }
    }
    return false;
}

static void read_rates(audio_output_t *output, const char *rates)
{
    while (*rates && output->rate_count < AUDIO_MAX_RATES) {
        char *end;
        unsigned long rate = strtoul(rates, &end, 10);
        if (end == rates || rate < 8000 || rate > 3072000) break;
        unsigned at = output->rate_count++;
        while (at > 0 && output->rates[at - 1] < rate) {
            output->rates[at] = output->rates[at - 1];
            --at;
        }
        output->rates[at] = rate;
        rates = end;
    }
}

static void read_options(const char *start, const char *end, const char *field,
                         audio_card_t *card, audio_form_t *data)
{
    bool found = false;
    for (const char *option = start; (option = strstr(option, "<option")) && option < end; ) {
        const char *stop = tag_end(option);
        if (!stop || stop >= end) break;
        char value[80];
        if (attribute(option, stop, "value", value, sizeof(value)) &&
            !attribute(option, stop, "disabled", NULL, 0)) {
            if (!found || attribute(option, stop, "selected", NULL, 0)) form_set(data, field, value);
            found = true;
            unsigned number;
            if (!strcmp(field, "dev") && unsigned_value(value, 255, &number)) {
                if (card->output_count == AUDIO_MAX_OUTPUTS) {
                    data->overflow = true;
                    return;
                }
                audio_output_t *output = &card->outputs[card->output_count++];
                output->number = number;
                const char *label_end = strchr(stop + 1, '<');
                if (label_end && label_end < end) copy_html_text(output->name, sizeof(output->name), stop + 1, label_end);
                char rates[192], native[16];
                if (attribute(option, stop, "data-rates", rates, sizeof(rates))) read_rates(output, rates);
                if (attribute(option, stop, "data-dsdnative", native, sizeof(native))) {
                    unsigned_value(native, 3072000, &output->native_dsd_threshold);
                }
            }
        }
        option = stop + 1;
    }
    char initial[80];
    if (attribute(start, tag_end(start), "data-init", initial, sizeof(initial)) && initial[0]) {
        form_set(data, field, initial);
    }
}

static void parse_controls(char *body, audio_card_t *card, audio_form_t *data)
{
    char prefix[16];
    snprintf(prefix, sizeof(prefix), "snd_c%u_", card->number);
    size_t prefix_len = strlen(prefix);
    for (const char *tag = body; (tag = strchr(tag, '<')); ) {
        bool select = !strncmp(tag, "<select ", 8);
        if (!select && strncmp(tag, "<input ", 7)) {
            ++tag;
            continue;
        }
        const char *end = tag_end(tag);
        if (!end) break;
        char name[48], type[16], value[80];
        if (attribute(tag, end, "name", name, sizeof(name)) && !strncmp(name, prefix, prefix_len)) {
            const char *field = name + prefix_len;
            if (select) {
                const char *close = strstr(end, "</select>");
                if (close) read_options(tag, close, field, card, data);
            } else {
                bool choice = attribute(tag, end, "type", type, sizeof(type)) &&
                              (!strcmp(type, "checkbox") || !strcmp(type, "radio"));
                if ((!choice || attribute(tag, end, "checked", NULL, 0)) &&
                    strcmp(field, "bfid") && strcmp(field, "filter1") && strcmp(field, "filter2") &&
                    attribute(tag, end, "value", value, sizeof(value))) form_set(data, field, value);
            }
        }
        tag = end + 1;
    }
}

static bool parse_initial_values(char *body, unsigned card, audio_form_t *data)
{
    char needle[100], value[80];
    const char *const script_fields[] = {"softvol_opt", "volctrl", "usedop", "rsqual", "rspr", "lmsds"};
    for (unsigned i = 0; i < sizeof(script_fields) / sizeof(script_fields[0]); ++i) {
        const char *field = script_fields[i];
        char quote = '"';
        if (!strcmp(field, "usedop")) snprintf(needle, sizeof(needle), "#c%u_usedop option[value=\"", card);
        else if (!strcmp(field, "lmsds")) {
            snprintf(needle, sizeof(needle), "input:radio[name=snd_c%u_lmsds]').filter('[value=", card);
            quote = ']';
        } else snprintf(needle, sizeof(needle), "#snd_c%u_%s option[value=\"", card, field);
        const char *text = strstr(body, needle);
        if (!text && !strcmp(field, "volctrl") && !strcmp(form_get(data, field), "SW")) continue;
        if (!text) return false;
        text += strlen(needle);
        const char *end = strchr(text, quote);
        if (!end || (size_t)(end - text) >= sizeof(value)) return false;
        copy_html_text(value, sizeof(value), text, end);
        form_set(data, field, value);
    }
    snprintf(needle, sizeof(needle), "AudioDevSel(%u,", card);
    const char *init = NULL;
    // The first occurrence of AudioDevSel is the device selector's onchange; use the final initialization.
    const char *next = body;
    while ((next = strstr(next, needle))) {
        init = next;
        next += strlen(needle);
    }
    unsigned rate;
    char resample[32];
    if (!init || strncmp(init, needle, strlen(needle)) ||
        sscanf(init + strlen(needle), "%u,'%31[^']'", &rate, resample) != 2) return false;
    snprintf(value, sizeof(value), "%u", rate);
    form_set(data, "rate_limit", value);
    form_set(data, "resample", resample);

    const char *const buffers[] = {"stream", "output"};
    for (unsigned i = 0; i < sizeof(buffers) / sizeof(buffers[0]); ++i) {
        snprintf(needle, sizeof(needle), "<script>SlBuffer(%u,'%s',", card, buffers[i]);
        const char *text = strstr(body, needle);
        unsigned size;
        if (!text || sscanf(text + strlen(needle), "%u", &size) != 1) return false;
        char field[24];
        snprintf(field, sizeof(field), "%s_buffer", buffers[i]);
        snprintf(value, sizeof(value), "%u", size);
        form_set(data, field, value);
    }
    return true;
}

static int lookup(const char *value, const char *const *values, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        if (!strcmp(value, values[i])) return (int)i;
    }
    return -1;
}

static bool read_card_values(audio_card_t *card, const audio_form_t *data)
{
    const char *checksum = form_get(data, "checksum");
    if (strlen(checksum) != 32 || strspn(checksum, "0123456789abcdefABCDEF") != 32) return false;
    strcpy(card->checksum, checksum);
    const char *dev = form_get(data, "dev");
    unsigned number = 0;
    if (strcmp(dev, "disable") && !unsigned_value(dev, 255, &number)) return false;
    int volume = lookup(form_get(data, "softvol_opt"), volume_values, 3);
    int processing = lookup(form_get(data, "resample"), processing_values, 5);
    int dsd = lookup(form_get(data, "usedop"), dsd_values, 3);
    unsigned level;
    unsigned rate;
    if (volume < 0 || processing < 0 || dsd < 0 ||
        !unsigned_value(form_get(data, "softvol_val"), 100, &level) ||
        !unsigned_value(form_get(data, "rate_limit"), 3072000, &rate)) return false;
    card->hardware_volume = strcmp(form_get(data, "volctrl"), "SW") != 0;
    card->values = (audio_values_t){
        .output = !strcmp(dev, "disable") ? AUDIO_DISABLED : (int)number, .volume = volume,
        .level = level, .processing = processing, .rate = rate, .dsd = dsd,
        .hdcd = !strcmp(form_get(data, "hdcd"), "on"),
    };
    return !strcmp(form_get(data, "save"), "true") && !strcmp(form_get(data, "player"), "Squeezelite");
}

static bool parse_card(char *body, audio_card_t *card, audio_form_t *data)
{
    memset(card, 0, sizeof(*card));
    memset(data, 0, sizeof(*data));
    unsigned number;
    if (sscanf(body + strlen(card_marker), "%u'", &number) != 1 || number > 255) return false;
    card->number = number;
    const char *title = strstr(body, "<legend");
    const char *start = title ? tag_end(title) : NULL;
    const char *end = start ? strstr(start, "</legend>") : NULL;
    if (!end) return false;
    copy_html_text(card->name, sizeof(card->name), start + 1, end);
    parse_controls(body, card, data);
    bool initialized = parse_initial_values(body, number, data);
    bool values_ok = read_card_values(card, data);
    card->editable = !data->overflow && initialized && values_ok;
    return true;
}

const audio_output_t *audio_find_output(const audio_card_t *card, int number)
{
    for (unsigned i = 0; i < card->output_count; ++i) {
        if (card->outputs[i].number == number) return &card->outputs[i];
    }
    return NULL;
}

bool audio_values_equal(const audio_values_t *a, const audio_values_t *b)
{
    return a->output == b->output && a->volume == b->volume && a->level == b->level &&
           a->processing == b->processing && a->rate == b->rate && a->dsd == b->dsd && a->hdcd == b->hdcd;
}

bool audio_settings_compatible(const audio_card_t *card, const audio_values_t *values)
{
    if (!card->editable || (unsigned)values->volume > AUDIO_FIXED_START || values->level > 100 ||
        (unsigned)values->processing > AUDIO_PCM_TO_DSD || (unsigned)values->dsd > AUDIO_DSD_NATIVE) return false;

    // Disabled cards keep the other stored values; only the endpoint changes.
    if (values->output == AUDIO_DISABLED) return true;
    const audio_output_t *output = audio_find_output(card, values->output);
    if (!output || !output->rate_count) return false;
    unsigned ceiling = values->rate ? values->rate : output->rates[0];
    bool rate_supported = !values->rate;
    bool family44 = false;
    bool family48 = false;
    for (unsigned i = 0; i < output->rate_count; ++i) {
        unsigned rate = output->rates[i];
        if (rate == values->rate) rate_supported = true;
        if (rate <= ceiling) {
            family44 |= rate % 44100 == 0;
            family48 |= rate % 48000 == 0;
        }
    }
    if (!rate_supported || (values->processing == AUDIO_PCM_SYNC && (!family44 || !family48))) return false;
    if (values->processing == AUDIO_PCM_TO_DSD && values->dsd == AUDIO_DSD_PCM) return false;
    if (values->dsd == AUDIO_DSD_PCM) return true;
    if (values->processing == AUDIO_BRUTEFIR || (values->volume != AUDIO_BITPERFECT && !card->hardware_volume)) return false;
    if (values->dsd == AUDIO_DSD_DOP) return ceiling >= 176400;
    return output->native_dsd_threshold && ceiling >= output->native_dsd_threshold;
}

static uint32_t form_signature(const audio_form_t *data)
{
    uint32_t hash = 2166136261u;
    for (unsigned i = 0; i < data->count; ++i) {
        for (const char *p = data->fields[i].name; *p; ++p) hash = (hash ^ (uint8_t)*p) * 16777619u;
        hash = (hash ^ '=') * 16777619u;
        for (const char *p = data->fields[i].value; *p; ++p) hash = (hash ^ (uint8_t)*p) * 16777619u;
        hash = (hash ^ '&') * 16777619u;
    }
    return hash;
}

static bool encode_query(char **position, const char *limit, const char *value)
{
    static const char hex[] = "0123456789ABCDEF";
    while (*value) {
        unsigned char c = *value++;
        bool plain = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                     (c >= 'a' && c <= 'z') || strchr("-_.~", c);
        if (limit - *position < (plain ? 1 : 3)) return false;
        if (plain) {
            *(*position)++ = c;
        } else {
            *(*position)++ = '%';
            *(*position)++ = hex[c >> 4];
            *(*position)++ = hex[c & 15];
        }
    }
    return true;
}

static bool build_save_url(char *url, size_t capacity, const char *host,
                           const audio_card_t *card, const audio_values_t *values, audio_form_t *data)
{
    char number[16];
    snprintf(number, sizeof(number), "%d", values->output);
    form_set(data, "dev", values->output == AUDIO_DISABLED ? "disable" : number);
    if (values->output != AUDIO_DISABLED) {
        form_set(data, "softvol_opt", volume_values[values->volume]);
        snprintf(number, sizeof(number), "%u", values->level);
        form_set(data, "softvol_val", number);
        form_set(data, "resample", processing_values[values->processing]);
        snprintf(number, sizeof(number), "%u", values->rate);
        form_set(data, "rate_limit", number);
        form_set(data, "usedop", dsd_values[values->dsd]);
        form_set(data, "hdcd", values->hdcd ? "on" : "off");
    }
    int length = snprintf(url, capacity, "http://%s/cgi-bin/cardconf.cgi?cardnum=%u", host, card->number);
    if (data->overflow || length < 0 || (size_t)length >= capacity) return false;
    char *position = url + length;
    const char *limit = url + capacity - 1;
    for (unsigned i = 0; i < data->count; ++i) {
        const form_field_t *field = &data->fields[i];
        if (strspn(field->name, "abcdefghijklmnopqrstuvwxyz0123456789_") != strlen(field->name) ||
            strspn(field->value, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_ -.,:+/()") != strlen(field->value)) {
            return false;
        }
        size_t remaining = limit - position;
        length = snprintf(position, remaining + 1, "&snd_c%u_%s=", card->number, field->name);
        if (length < 0 || (size_t)length > remaining) return false;
        position += length;
        if (!encode_query(&position, limit, field->value)) return false;
    }
    *position = '\0';
    return true;
}

typedef struct {
    size_t used;
    size_t marker_match;
    bool collecting;
    bool overflow;
    bool saw_ready;
} audio_html_stream_t;

static void finish_card(audio_html_stream_t *stream)
{
    if (!stream->collecting || stream->overflow || catalog.count == AUDIO_MAX_CARDS) return;
    html[stream->used] = '\0';
    audio_card_t *card = &catalog.cards[catalog.count];
    if (parse_card(html, card, &form)) {
        form_signatures[catalog.count++] = form_signature(&form);
        if (card->number == target_card) save_form = form;
    }
}

static void accept_html(audio_html_stream_t *stream, const char *bytes, int length)
{
    // Bound storage to one card while allowing large multi-card responses.
    const size_t marker_len = sizeof(card_marker) - 1;
    for (int i = 0; i < length; ++i) {
        char c = bytes[i];
        if (stream->collecting && !stream->overflow) {
            if (stream->used == CARD_HTML_CAP - 1) stream->overflow = true;
            else html[stream->used++] = c;
        }
        if (c == card_marker[stream->marker_match]) {
            if (++stream->marker_match == marker_len) {
                if (stream->collecting && !stream->overflow) stream->used -= marker_len;
                finish_card(stream);
                memcpy(html, card_marker, marker_len);
                stream->used = marker_len;
                stream->collecting = true;
                stream->overflow = false;
                stream->marker_match = 0;
                stream->saw_ready = true;
            }
        } else {
            stream->marker_match = c == card_marker[0] ? 1 : 0;
        }
    }
}

static esp_err_t read_audio_http(esp_http_client_event_t *event)
{
    if (event->event_id == HTTP_EVENT_ON_DATA && event->data_len > 0) {
        accept_html(event->user_data, event->data, event->data_len);
    }
    return ESP_OK;
}

static bool read_audio_url(const char *url, int timeout)
{
    memset(&catalog, 0, sizeof(catalog));
    catalog.saved_card = -1;
    audio_html_stream_t stream = {0};
    const esp_http_client_config_t config = {
        .url = url, .timeout_ms = timeout, .event_handler = read_audio_http, .user_data = &stream,
        .disable_auto_redirect = true, .buffer_size = 1024, .buffer_size_tx = strlen(url) + 512,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return false;
    esp_http_client_set_header(client, "Accept", "text/html");
    esp_err_t result = esp_http_client_perform(client);
    int http_status = esp_http_client_get_status_code(client);
    bool complete = esp_http_client_is_complete_data_received(client);
    bool ok = result == ESP_OK && http_status == 200 && complete;
    if (ok) finish_card(&stream);
    esp_http_client_cleanup(client);
    if (!ok || !catalog.count) {
        ESP_LOGW(TAG, "Audio response: %s, HTTP %d, complete=%d, cards=%u",
                 esp_err_to_name(result), http_status, complete, catalog.count);
    }
    return ok && stream.saw_ready && catalog.count > 0;
}

static bool still_connected(const audio_request_t *request)
{
    return request->session == usb_network_session() && request->peer == usb_network_peer();
}

static int matching_card(const audio_request_t *request)
{
    for (unsigned i = 0; i < catalog.count; ++i) {
        const audio_card_t *card = &catalog.cards[i];
        if (card->number == request->card && !strcmp(card->checksum, request->checksum)) return i;
    }
    return -1;
}

static void publish(audio_state_t state, unsigned session)
{
    xSemaphoreTake(state_lock, portMAX_DELAY);
    published = catalog;
    published.state = state;
    published.revision = ++catalog_revision;
    published_session = session;
    memcpy(published_signatures, form_signatures, sizeof(form_signatures));
    xSemaphoreGive(state_lock);
}

static void audio_settings_task(void *arg)
{
    audio_request_t request;
    for (;;) {
        xQueueReceive(requests, &request, portMAX_DELAY);
        if (!html) html = heap_caps_malloc(CARD_HTML_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!request_url) request_url = heap_caps_malloc(FORM_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!html || !request_url) ESP_LOGW(TAG, "Could not allocate audio response buffers");
        if (!html || !request_url || !still_connected(&request)) {
            catalog.count = 0;
            publish(AUDIO_UNAVAILABLE, request.session);
            continue;
        }

        const ip4_addr_t peer = {.addr = request.peer};
        char host[16], url[80];
        ip4addr_ntoa_r(&peer, host, sizeof(host));
        snprintf(url, sizeof(url), "http://%s/cgi-bin/audio.cgi", host);
        target_card = request.save ? request.card : 256;
        bool ok = read_audio_url(url, 5000);
        if (!ok || !still_connected(&request)) {
            catalog.count = 0;
            publish(AUDIO_UNAVAILABLE, request.session);
            continue;
        }
        ESP_LOGI(TAG, "Read Daphile audio cards: %u", catalog.count);
        if (!request.save) {
            publish(AUDIO_READY, request.session);
            continue;
        }

        int index = matching_card(&request);
        const audio_card_t *card = index >= 0 ? &catalog.cards[index] : NULL;
        if (!card || form_signatures[index] != request.signature || !audio_values_equal(&card->values, &request.original)) {
            publish(AUDIO_CHANGED_REMOTELY, request.session);
            continue;
        }
        if (!audio_settings_compatible(card, &request.values) ||
            !build_save_url(request_url, FORM_CAP, host, card, &request.values, &save_form) ||
            !still_connected(&request)) {
            publish(AUDIO_SAVE_UNCONFIRMED, request.session);
            continue;
        }

        bool attempted = read_audio_url(request_url, 15000);
        bool reloaded = still_connected(&request) && read_audio_url(url, 5000) && still_connected(&request);
        index = reloaded ? matching_card(&request) : -1;
        audio_values_t desired = request.values;
        // The Daphile web handler preserves the mode but resets the mixer selector on disabled cards.
        bool verified = index >= 0 &&
                        (desired.output == AUDIO_DISABLED ? catalog.cards[index].values.output == AUDIO_DISABLED :
                         audio_values_equal(&catalog.cards[index].values, &desired));
        if (verified) {
            catalog.saved_card = request.card;
            ESP_LOGI(TAG, "Verified saved Daphile audio card %u", request.card);
        } else {
            ESP_LOGW(TAG, "Daphile audio save could not be verified (response=%d)", attempted);
        }
        publish(verified ? AUDIO_READY : AUDIO_SAVE_UNCONFIRMED, request.session);
    }
}

void audio_settings_start(void)
{
    state_lock = xSemaphoreCreateMutex();
    requests = xQueueCreate(1, sizeof(audio_request_t));
    ESP_ERROR_CHECK(state_lock && requests ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(xTaskCreate(audio_settings_task, "audio_settings", 6144, NULL, 4, NULL) == pdPASS ?
                    ESP_OK : ESP_ERR_NO_MEM);
}

static bool queue_request(audio_request_t *request, uint32_t revision, unsigned expected_session)
{
    request->session = usb_network_session();
    request->peer = usb_network_peer();
    if (!request->session || (expected_session && request->session != expected_session)) return false;
    xSemaphoreTake(state_lock, portMAX_DELAY);
    bool available = published.state != AUDIO_READING && published.state != AUDIO_SAVING;
    if (request->save && (published_session != request->session || (expected_session && published.revision != revision))) available = false;
    if (available && request->save) {
        available = false;
        for (unsigned i = 0; i < published.count; ++i) {
            if (published.cards[i].number == request->card && !strcmp(published.cards[i].checksum, request->checksum) &&
                audio_values_equal(&published.cards[i].values, &request->original)) {
                request->signature = published_signatures[i];
                available = true;
                break;
            }
        }
    }
    bool queued = available && xQueueSend(requests, request, 0) == pdTRUE;
    if (queued) {
        published.state = request->save ? AUDIO_SAVING : AUDIO_READING;
        published.saved_card = -1;
    }
    xSemaphoreGive(state_lock);
    return queued;
}

bool audio_settings_read(void)
{
    audio_request_t request = {0};
    return queue_request(&request, 0, 0);
}

bool audio_settings_save_revision(const audio_card_t *card, const audio_values_t *values,
                                  uint32_t revision, unsigned session)
{
    audio_request_t request = {.save = true, .card = card->number, .original = card->values, .values = *values};
    strcpy(request.checksum, card->checksum);
    return queue_request(&request, revision, session);
}

bool audio_settings_save(const audio_card_t *card, const audio_values_t *values)
{
    return audio_settings_save_revision(card, values, 0, 0);
}

void audio_settings_snapshot(audio_catalog_t *output)
{
    xSemaphoreTake(state_lock, portMAX_DELAY);
    *output = published;
    xSemaphoreGive(state_lock);
}
