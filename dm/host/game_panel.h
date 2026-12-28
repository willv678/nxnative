// The in-game settings panel (front_mac.m): the few things worth changing in the middle of a game, all from one frame to the next. Pure logic, no window
// (tests/t_game_panel.c); the view is game_panel_mac.h.
// Rows: resolution (the size of the 3D views, a share of what the game was started with: DM_PANEL_RES names the stops), frame rate (30, 60 or up to 120, a game whose
// step the host decides) and the frame rate counter. A row that cannot do anything on this game is left out. HDR, shadows and the like are chosen once, before the game.
// What the player changes goes to DM_PANEL_OUT, one key=value per line, for the front end to keep.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dm_input.h"

#define GP_STOPS 6
#define GP_PLAYERS 8
typedef enum { GP_RES, GP_FPS, GP_COUNTER, GP_ROWS } gp_row;
typedef enum { GP_NONE, GP_MOVED, GP_CHANGED, GP_CLOSE } gp_result;   // GP_CHANGED: the focused row has a new value the host applies now
typedef struct { char label[12]; float scale; } gp_stop;
typedef struct {
    gp_stop stops[GP_STOPS]; int nres, res;   // smallest first; the chosen one
    int fps_max, fps;       // the highest of GP_FPS_STOPS this game and screen take (0: no row), and the chosen one
    int counter;
    int open; gp_row row;
    unsigned changed;       // 1 << row: the player set it during this run
    uint64_t held[GP_PLAYERS]; uint8_t settle[GP_PLAYERS];   // buttons down at the last report; the panel closed and this controller has not let go yet
} game_panel;

// "1080p:0.5|1440p:0.6667|4K:1", smallest first; `now` is the label the game starts at (else the largest). Fewer than two good stops: no row
static inline void gp_res_parse(game_panel *p, const char *list, const char *now) {
    p->nres = p->res = 0;
    while (list && *list && p->nres < GP_STOPS) {
        char one[48]; size_t n = strcspn(list, "|"); snprintf(one, sizeof one, "%.*s", (int)(n < sizeof one ? n : sizeof one - 1), list);
        list += n + (list[n] == '|');
        gp_stop *s = &p->stops[p->nres]; char *c = strchr(one, ':'); if (!c || c == one) continue;
        *c++ = 0; float f = strtof(c, NULL); if (!(f >= 0.5f && f <= 1) || (p->nres && f <= s[-1].scale)) continue;
        snprintf(s->label, sizeof s->label, "%s", one); s->scale = f; p->nres++;
    }
    if (p->nres < 2) { p->nres = 0; return; }
    p->res = p->nres - 1;
    for (int i = 0; now && i < p->nres; i++) if (!strcmp(now, p->stops[i].label)) p->res = i;
}
static const int GP_FPS_STOPS[3] = {30, 60, 120};
static inline int gp_fps_stop(int fps) { return fps <= 30 ? 0 : fps <= 60 ? 1 : 2; }
static inline int gp_shown(const game_panel *p, gp_row r) { return r == GP_RES ? p->nres > 0 : r == GP_FPS ? p->fps_max > 0 : r == GP_COUNTER; }
static inline int gp_choices(const game_panel *p, gp_row r) { return r == GP_RES ? p->nres : r == GP_FPS ? gp_fps_stop(p->fps_max) + 1 : 2; }
static inline int gp_choice(const game_panel *p, gp_row r) { return r == GP_RES ? p->res : r == GP_FPS ? gp_fps_stop(p->fps) : p->counter; }
static inline const char *gp_label(gp_row r) { static const char *const l[GP_ROWS] = {"Resolution", "Frame rate", "Show frame rate"}; return l[r]; }
static inline const char *gp_choice_label(const game_panel *p, gp_row r, int i) { return r == GP_RES ? p->stops[i].label : r == GP_FPS ? (i == 2 ? "120" : i ? "60" : "30") : i ? "On" : "Off"; }
static inline void gp_open(game_panel *p) {
    p->open = 1; p->row = GP_RES;
    while (!gp_shown(p, p->row)) p->row++;   // GP_COUNTER is always there
}
static inline void gp_close(game_panel *p) {
    p->open = 0;
    for (int i = 0; i < GP_PLAYERS; i++) p->settle[i] = p->held[i] != 0;
}
static inline gp_result gp_set(game_panel *p, gp_row r, int i) {
    if (!gp_shown(p, r) || i < 0 || i >= gp_choices(p, r)) return GP_NONE;
    p->row = r;
    if (gp_choice(p, r) == i) return GP_MOVED;
    if (r == GP_RES) p->res = i; else if (r == GP_FPS) p->fps = GP_FPS_STOPS[i]; else p->counter = i;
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
    if (b & (DM_BTN_LEFT | DM_BTN_RIGHT)) return gp_set(p, p->row, gp_choice(p, p->row) + (b & DM_BTN_LEFT ? -1 : 1));   // no wrap: the ends are the ends
    if (b & DM_BTN_A && p->row == GP_COUNTER) return gp_set(p, p->row, !gp_choice(p, p->row));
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
// What the front end keeps: only what the player changed
static inline int gp_out(const game_panel *p, char *s, size_t n) {
    int k = 0; s[0] = 0;
    #define P(...) do { if ((size_t)k < n) k += snprintf(s + k, n - k, __VA_ARGS__); } while (0)
    if (p->changed & 1u << GP_RES) P("res=%s\n", p->stops[p->res].label);
    if (p->changed & 1u << GP_FPS) P("frame_rate=%d\n", p->fps);
    if (p->changed & 1u << GP_COUNTER) P("fps=%d\n", p->counter);
    #undef P
    return k;
}
