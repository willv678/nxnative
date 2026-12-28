// The in-game settings panel (front_mac.m): the few things worth changing while a game runs. Pure logic, no window (tests/t_game_panel.c); the view is game_panel_mac.h.
// Rows: the front end's modes (DM_PANEL_MODES; they need a restart, because output size and patches are fixed when the game starts), then what the host changes from one
// frame to the next: the frame rate (a game whose step the host decides, loader.c dm_fps_target_set), HDR and the frame rate counter. A row that cannot do anything on this
// game or screen is left out. What the player changes goes to DM_PANEL_OUT, one key=value per line, for the front end to keep; `restart=1` asks it to start the game again.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "dm_input.h"

#define GP_MODES 4
#define GP_PLAYERS 8
typedef enum { GP_MODE, GP_RESTART, GP_FPS, GP_HDR, GP_COUNTER, GP_ROWS } gp_row;
typedef enum { GP_NONE, GP_MOVED, GP_CHANGED, GP_CLOSE, GP_DO_RESTART } gp_result;   // GP_CHANGED: the focused row has a new value the host applies now
typedef struct { char id[16], label[24], detail[32]; } gp_mode;
typedef struct {
    gp_mode modes[GP_MODES]; int nmode, mode, mode_now;   // chosen, and the one the game runs in (-1: none of them)
    int has_fps, fps;       // 30 or 60
    int has_hdr, hdr;
    int counter;
    int open; gp_row row;
    unsigned changed;       // 1 << row: the player set it during this run
    uint64_t held[GP_PLAYERS]; uint8_t settle[GP_PLAYERS];   // buttons down at the last report; the panel closed and this controller has not let go yet
} game_panel;

// "id:label:detail|id:label:detail"; entries without a label, or too many, are dropped
static inline void gp_modes_parse(game_panel *p, const char *list, const char *now) {
    p->nmode = 0; p->mode = p->mode_now = -1;
    while (list && *list && p->nmode < GP_MODES) {
        char one[96]; size_t n = strcspn(list, "|"); snprintf(one, sizeof one, "%.*s", (int)(n < sizeof one ? n : sizeof one - 1), list);
        list += n + (list[n] == '|');
        gp_mode *m = &p->modes[p->nmode]; char *b = strchr(one, ':'); if (!b || b == one || !b[1] || b[1] == ':') continue;
        *b++ = 0; char *c = strchr(b, ':'); if (c) *c++ = 0;
        snprintf(m->id, sizeof m->id, "%s", one); snprintf(m->label, sizeof m->label, "%s", b); snprintf(m->detail, sizeof m->detail, "%s", c ? c : "");
        if (now && !strcmp(now, m->id)) p->mode = p->mode_now = p->nmode;
        p->nmode++;
    }
    if (p->nmode < 2) p->nmode = 0;   // nothing to choose
}
static inline int gp_shown(const game_panel *p, gp_row r) {
    return r == GP_MODE ? p->nmode > 0 : r == GP_RESTART ? p->nmode > 0 && p->mode != p->mode_now : r == GP_FPS ? p->has_fps : r == GP_HDR ? p->has_hdr : r == GP_COUNTER;
}
static inline int gp_choices(const game_panel *p, gp_row r) { return r == GP_MODE ? p->nmode : r == GP_RESTART ? 1 : 2; }
static inline int gp_choice(const game_panel *p, gp_row r) {   // the chosen one's index, -1 = none
    return r == GP_MODE ? p->mode : r == GP_FPS ? p->fps == 60 : r == GP_HDR ? p->hdr : r == GP_COUNTER ? p->counter : -1;
}
static inline const char *gp_label(gp_row r) { static const char *const l[GP_ROWS] = {"Mode", "Restart", "Frame rate", "HDR", "Show frame rate"}; return l[r]; }
static inline const char *gp_choice_label(const game_panel *p, gp_row r, int i) {
    return r == GP_MODE ? p->modes[i].label : r == GP_RESTART ? "Restart to apply" : r == GP_FPS ? (i ? "60" : "30") : i ? "On" : "Off";
}
static inline void gp_open(game_panel *p) {
    p->open = 1; p->row = GP_MODE;
    while (!gp_shown(p, p->row)) p->row++;   // GP_COUNTER is always there
}
static inline void gp_close(game_panel *p) {
    p->open = 0; p->mode = p->mode_now;   // a mode only counts once the player restarts into it
    for (int i = 0; i < GP_PLAYERS; i++) p->settle[i] = p->held[i] != 0;
}
static inline gp_result gp_set(game_panel *p, gp_row r, int i) {
    if (!gp_shown(p, r) || i < 0 || i >= gp_choices(p, r)) return GP_NONE;
    p->row = r;
    if (r == GP_RESTART) return GP_DO_RESTART;
    if (gp_choice(p, r) == i) return GP_MOVED;
    if (r == GP_MODE) { p->mode = i; return GP_MOVED; }
    if (r == GP_FPS) p->fps = i ? 60 : 30; else if (r == GP_HDR) p->hdr = i; else p->counter = i;
    p->changed |= 1u << r;
    return GP_CHANGED;
}
static inline gp_result gp_press(game_panel *p, uint64_t b) {   // the buttons that just went down
    if (b & DM_BTN_B) return GP_CLOSE;
    if (b & (DM_BTN_UP | DM_BTN_DOWN)) {
        int d = b & DM_BTN_UP ? -1 : 1, r = (int)p->row + d;
        while (r >= 0 && r < GP_ROWS && !gp_shown(p, (gp_row)r)) r += d;
        if (r >= 0 && r < GP_ROWS) p->row = (gp_row)r;
        return GP_MOVED;
    }
    int c = gp_choice(p, p->row);
    if (b & (DM_BTN_LEFT | DM_BTN_RIGHT)) {
        if (p->row == GP_RESTART) return GP_NONE;
        int to = c < 0 ? 0 : c + (b & DM_BTN_LEFT ? -1 : 1);   // no wrap: the ends are the ends
        return gp_set(p, p->row, to);
    }
    if (b & DM_BTN_A) {
        if (p->row == GP_MODE) { if (gp_shown(p, GP_RESTART)) { p->row = GP_RESTART; return GP_MOVED; } return GP_NONE; }
        return gp_set(p, p->row, p->row == GP_RESTART ? 0 : !c);
    }
    return GP_NONE;
}
// A controller's report. Returns whether the panel keeps it from the game; *res says what it did. Both sticks pressed open and close the panel.
#define GP_COMBO (DM_BTN_LS | DM_BTN_RS)
static inline int gp_pad(game_panel *p, int player, uint64_t m, int32_t lx, int32_t ly, int32_t stick_max, gp_result *res) {
    *res = GP_NONE;
    if (player < 0 || player >= GP_PLAYERS) return p->open;
    uint64_t was = p->held[player], b = m;
    if (p->open) {   // the left stick moves too, the longer axis only
        int32_t half = stick_max / 2, ax = lx < 0 ? -lx : lx, ay = ly < 0 ? -ly : ly;
        if (ax >= ay && ax > half) b |= lx < 0 ? DM_BTN_LEFT : DM_BTN_RIGHT;
        else if (ay > ax && ay > half) b |= ly < 0 ? DM_BTN_DOWN : DM_BTN_UP;
    }
    p->held[player] = b;
    int combo = (b & GP_COMBO) == GP_COMBO && (was & GP_COMBO) != GP_COMBO;
    if (p->settle[player]) { if (!m) p->settle[player] = 0; else return 1; }
    if (!p->open) { if (!combo) return 0; *res = GP_CHANGED; gp_open(p); return 1; }
    *res = combo ? GP_CLOSE : gp_press(p, b & ~was);
    return 1;
}
// What the front end keeps. With a restart the mode decides the frame rate, so a change made to it before is not passed on
static inline int gp_out(const game_panel *p, int restart, char *s, size_t n) {
    int k = 0; s[0] = 0;
    #define P(...) do { if ((size_t)k < n) k += snprintf(s + k, n - k, __VA_ARGS__); } while (0)
    if (restart && p->mode >= 0) P("mode=%s\n", p->modes[p->mode].id);
    else if (p->changed & 1u << GP_FPS) P("frame_rate=%d\n", p->fps);
    if (p->changed & 1u << GP_HDR) P("hdr=%d\n", p->hdr);
    if (p->changed & 1u << GP_COUNTER) P("fps=%d\n", p->counter);
    if (restart) P("restart=1\n");
    #undef P
    return k;
}
