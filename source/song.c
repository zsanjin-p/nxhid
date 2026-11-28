#include "song.h"
#include "protocol.h"
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

bool song_parse_line(const char *line, SongEvent *event, bool *is_event) {
    char text[96];
    size_t len = strcspn(line, "#\r\n");
    *is_event = false;
    if (len >= sizeof(text)) return false;
    memcpy(text, line, len);
    text[len] = 0;
    while (len && (text[len - 1] == ' ' || text[len - 1] == '\t')) text[--len] = 0;
    const char *p = text;
    while (*p == ' ' || *p == '\t') p++;
    if (!*p) return true;
    unsigned long ms = 0;
    unsigned digits = 0;
    for (; *p >= '0' && *p <= '9' && digits < 9; p++, digits++) ms = ms * 10 + (unsigned long)(*p - '0');
    if (!digits || *p != ' ' || ms > SONG_MAX_MS) return false;
    while (*p == ' ') p++;
    if (!protocol_pad_fields(p, &event->pad)) return false;
    event->ms = (uint32_t)ms;
    *is_event = true;
    return true;
}

SongLoad song_load(const char *path, SongEvent *events, unsigned max, unsigned *count, unsigned *error_line) {
    *count = 0;
    *error_line = 0;
    FILE *file = fopen(path, "r");
    if (!file) return SONG_LOAD_OPEN;
    char line[128];
    unsigned number = 0;
    SongLoad result = SONG_LOAD_OK;
    while (fgets(line, sizeof(line), file)) {
        number++;
        if (!strchr(line, '\n') && !feof(file)) { // A line longer than the buffer is not a song line.
            result = SONG_LOAD_SYNTAX;
            break;
        }
        SongEvent event;
        bool is_event;
        if (!song_parse_line(line, &event, &is_event)) { result = SONG_LOAD_SYNTAX; break; }
        if (!is_event) continue;
        if (*count == max) { result = SONG_LOAD_TOO_LONG; break; }
        if (*count && event.ms < events[*count - 1].ms) { result = SONG_LOAD_ORDER; break; }
        events[(*count)++] = event;
    }
    fclose(file);
    if (result != SONG_LOAD_OK) *error_line = number;
    else if (!*count) result = SONG_LOAD_EMPTY;
    return result;
}

const char *song_load_message(SongLoad result) {
    switch (result) {
    case SONG_LOAD_OK: return "ok";
    case SONG_LOAD_OPEN: return "cannot open the song file";
    case SONG_LOAD_SYNTAX: return "bad line";
    case SONG_LOAD_ORDER: return "times go backwards";
    case SONG_LOAD_TOO_LONG: return "too many events";
    default: return "song has no events";
    }
}

static bool valid_stem(const char *name, size_t len) {
    if (!len || len >= SONG_NAME_MAX) return false;
    for (size_t i = 0; i < len; i++) {
        char c = name[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return false;
    }
    return true;
}

static int compare_names(const void *a, const void *b) { return strcmp((const char *)a, (const char *)b); }

static void scan(Player *player) {
    player->count = 0;
    DIR *directory = opendir(player->dir);
    if (!directory) return;
    const size_t extension = strlen(SONG_EXTENSION);
    struct dirent *entry;
    while ((entry = readdir(directory)) && player->count < SONG_MAX_SONGS) {
        size_t len = strlen(entry->d_name);
        if (len <= extension || strcmp(entry->d_name + len - extension, SONG_EXTENSION)) continue;
        if (!valid_stem(entry->d_name, len - extension)) continue;
        memcpy(player->names[player->count], entry->d_name, len - extension);
        player->names[player->count][len - extension] = 0;
        player->count++;
    }
    closedir(directory);
    qsort(player->names, player->count, sizeof(player->names[0]), compare_names);
}

// mkdir -p, best effort: every prefix ending at a slash, then the whole path ("sdmc:" itself is skipped).
static void make_directories(const char *dir) {
    char path[sizeof(((Player *)0)->dir)];
    snprintf(path, sizeof(path), "%s", dir);
    for (char *slash = strchr(path, '/'); ; slash = strchr(slash + 1, '/')) {
        if (slash) *slash = 0;
        size_t len = strlen(path);
        if (len && path[len - 1] != ':') mkdir(path, 0777);
        if (!slash) break;
        *slash = '/';
    }
}

void player_init(Player *player, const char *dir) {
    memset(player, 0, sizeof(*player));
    snprintf(player->dir, sizeof(player->dir), "%s", dir);
    make_directories(player->dir);
    scan(player);
}

void player_stop(Player *player, Commands *commands) {
    player->playing = false;
    commands_release(commands, SENDER_SONG);
}

void player_rescan(Player *player, Commands *commands) {
    player_stop(player, commands);
    scan(player);
}

bool player_play(Player *player, Commands *commands, unsigned index, uint64_t now_ms) {
    if (player->playing) player_stop(player, commands);
    player->last_error = SONG_LOAD_OK;
    player->last_error_line = 0;
    if (index >= player->count || !commands->sink->pad) return false;
    char path[sizeof(player->dir) + SONG_NAME_MAX + 8];
    snprintf(path, sizeof(path), "%s/%s%s", player->dir, player->names[index], SONG_EXTENSION);
    player->last_error = song_load(path, player->events, SONG_MAX_EVENTS, &player->length, &player->last_error_line);
    if (player->last_error != SONG_LOAD_OK) return false;
    player->next = 0;
    player->current = index;
    player->start = now_ms;
    player->playing = true;
    return true;
}

void player_tick(Player *player, Commands *commands, uint64_t now_ms) {
    if (!player->playing) return;
    // Everything that is due is applied in order, so a late tick catches up instead of drifting.
    while (player->next < player->length && now_ms - player->start >= player->events[player->next].ms)
        commands_set_pad(commands, SENDER_SONG, &player->events[player->next++].pad);
    if (player->next == player->length) player_stop(player, commands);
}

bool player_status(const Player *player, uint64_t now_ms, unsigned *index, uint32_t *elapsed_ms, uint32_t *total_ms) {
    if (!player->playing) return false;
    *index = player->current;
    *elapsed_ms = (uint32_t)(now_ms - player->start);
    *total_ms = player->events[player->length - 1].ms;
    return true;
}
