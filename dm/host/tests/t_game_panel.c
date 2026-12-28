// The in-game settings panel's logic (game_panel.h): which rows are shown, what buttons do, what reaches the game, what is handed to the front end.
#include <assert.h>
#include "../game_panel.h"

#define M 32767
static gp_result pad(game_panel *p, uint64_t m, int *kept) { gp_result r; int k = gp_pad(p, 0, m, 0, 0, M, &r); if (kept) *kept = k; return r; }
static gp_result tap(game_panel *p, uint64_t m) { gp_result r = pad(p, m, NULL); pad(p, 0, NULL); return r; }

int main(void) {
    char s[128]; int kept; gp_result r;
    game_panel p = {.fps_max = 120, .fps = 60};
    gp_res_parse(&p, "360p:0.2|1080p:0.5|bad|:0.6|1440p:0.6667|again:0.6|4K:1|5K:1.5", "1440p");   // too small, broken, out of order and too large ones are dropped
    assert(p.nres == 3 && p.res == 1 && !strcmp(p.stops[2].label, "4K") && p.stops[0].scale == 0.5f);

    // closed: the game gets everything, one stick button included; both open it and are kept
    pad(&p, DM_BTN_LS, &kept); assert(!kept && !p.open);
    pad(&p, GP_COMBO, &kept); assert(kept && p.open && p.row == GP_RES);
    pad(&p, DM_BTN_LS, &kept); assert(kept && p.open);   // letting go of one, then pressing it again closes
    assert(pad(&p, GP_COMBO, NULL) == GP_CLOSE); gp_close(&p);
    pad(&p, DM_BTN_RS, &kept); assert(kept);             // still held from closing: not the game's
    pad(&p, 0, &kept); assert(!kept);
    pad(&p, DM_BTN_A, &kept); assert(!kept); pad(&p, 0, NULL);

    gp_open(&p); gp_out(&p, s, sizeof s); assert(!*s);
    assert(tap(&p, DM_BTN_RIGHT) == GP_CHANGED && p.res == 2 && tap(&p, DM_BTN_RIGHT) == GP_NONE && tap(&p, DM_BTN_A) == GP_NONE);   // no wrap
    tap(&p, DM_BTN_DOWN); assert(p.row == GP_FPS && tap(&p, DM_BTN_LEFT) == GP_CHANGED && p.fps == 30);
    gp_out(&p, s, sizeof s); assert(!strcmp(s, "res=4K\nframe_rate=30\n"));
    tap(&p, DM_BTN_DOWN); tap(&p, DM_BTN_DOWN); assert(p.row == GP_COUNTER && tap(&p, DM_BTN_A) == GP_CHANGED && p.counter);
    assert(gp_set(&p, GP_RES, 0) == GP_CHANGED && p.row == GP_RES && gp_set(&p, GP_RES, 0) == GP_MOVED && gp_set(&p, GP_RES, 9) == GP_NONE);
    gp_out(&p, s, sizeof s); assert(!strcmp(s, "res=1080p\nframe_rate=30\nfps=1\n"));
    p.row = GP_FPS; assert(tap(&p, DM_BTN_RIGHT) == GP_CHANGED && tap(&p, DM_BTN_RIGHT) == GP_CHANGED && p.fps == 120 && tap(&p, DM_BTN_RIGHT) == GP_NONE);
    p.fps = p.fps_max = 60; assert(gp_choices(&p, GP_FPS) == 2 && tap(&p, DM_BTN_RIGHT) == GP_NONE && p.fps == 60);   // a 60 Hz screen, or a game not checked above 60
    assert(tap(&p, DM_BTN_B) == GP_CLOSE); gp_close(&p);

    // the left stick moves once per push, along its longer axis
    gp_open(&p); gp_pad(&p, 0, 0, 4000, -30000, M, &r); assert(p.row == GP_FPS);
    gp_pad(&p, 0, 0, 5000, -31000, M, &r); assert(p.row == GP_FPS);
    gp_close(&p); assert(!gp_pad(&p, 0, 0, 0, -31000, M, &r));   // no button held: the stick is the game's again

    // another game: nothing the host can change but the counter, and one size is no choice
    game_panel q = {0}; gp_res_parse(&q, "4K:1", "4K"); gp_open(&q);
    assert(!q.nres && q.row == GP_COUNTER && !gp_shown(&q, GP_FPS));
    gp_res_parse(&q, "1440p:0.67|4K:1", "1152p"); assert(q.nres == 2 && q.res == 1);   // an unknown start: the size the game was started with
    puts("t_game_panel: ok"); return 0;
}
