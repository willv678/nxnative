// The in-game settings panel's logic (game_panel.h): which rows are shown, what buttons do, what reaches the game, what is handed to the front end.
#include <assert.h>
#include "../game_panel.h"

#define M 32767
static gp_result pad(game_panel *p, uint64_t m, int *kept) { gp_result r; int k = gp_pad(p, 0, m, 0, 0, M, &r); if (kept) *kept = k; return r; }
static gp_result tap(game_panel *p, uint64_t m) { gp_result r = pad(p, m, NULL); pad(p, 0, NULL); return r; }

int main(void) {
    char s[128]; int kept; gp_result r;
    game_panel p = {.has_fps = 1, .fps = 60, .has_hdr = 1, .hdr = 1};
    gp_modes_parse(&p, "quality:Quality:4K 30 fps|normal:Normal:1440p 60 fps|bad|:x|e:", "normal");
    assert(p.nmode == 2 && p.mode == 1 && p.mode_now == 1 && !strcmp(p.modes[0].detail, "4K 30 fps"));

    // closed: the game gets everything, one stick button included; both open it and are kept
    pad(&p, DM_BTN_LS, &kept); assert(!kept && !p.open);
    pad(&p, GP_COMBO, &kept); assert(kept && p.open && p.row == GP_MODE);
    pad(&p, DM_BTN_LS, &kept); assert(kept && p.open);   // letting go of one, then pressing it again closes
    assert(pad(&p, GP_COMBO, NULL) == GP_CLOSE); gp_close(&p);
    pad(&p, DM_BTN_RS, &kept); assert(kept);             // still held from closing: not the game's
    pad(&p, 0, &kept); assert(!kept);
    pad(&p, DM_BTN_A, &kept); assert(!kept); pad(&p, 0, NULL);

    // a mode needs the restart row; closing forgets it
    gp_open(&p); assert(!gp_shown(&p, GP_RESTART) && tap(&p, DM_BTN_RIGHT) == GP_NONE);   // no wrap
    tap(&p, DM_BTN_LEFT); assert(p.mode == 0 && gp_shown(&p, GP_RESTART) && !p.changed);
    tap(&p, DM_BTN_A); assert(p.row == GP_RESTART);
    gp_close(&p); assert(p.mode == 1);

    // rows that change now
    gp_open(&p); tap(&p, DM_BTN_DOWN); assert(p.row == GP_FPS);
    assert(tap(&p, DM_BTN_LEFT) == GP_CHANGED && p.fps == 30 && tap(&p, DM_BTN_LEFT) == GP_NONE);
    gp_out(&p, 0, s, sizeof s); assert(!strcmp(s, "frame_rate=30\n"));
    tap(&p, DM_BTN_DOWN); assert(p.row == GP_HDR && tap(&p, DM_BTN_A) == GP_CHANGED && !p.hdr);
    tap(&p, DM_BTN_DOWN); tap(&p, DM_BTN_DOWN); assert(p.row == GP_COUNTER && tap(&p, DM_BTN_A) == GP_CHANGED && p.counter);
    gp_out(&p, 0, s, sizeof s); assert(!strcmp(s, "frame_rate=30\nhdr=0\nfps=1\n"));
    assert(gp_set(&p, GP_MODE, 0) == GP_MOVED && gp_set(&p, GP_RESTART, 0) == GP_DO_RESTART);
    gp_out(&p, 1, s, sizeof s); assert(!strcmp(s, "mode=quality\nhdr=0\nfps=1\nrestart=1\n"));   // the mode's own frame rate
    assert(tap(&p, DM_BTN_B) == GP_CLOSE); gp_close(&p);

    // the left stick moves once per push, along its longer axis
    gp_open(&p); gp_pad(&p, 0, 0, 4000, -30000, M, &r); assert(p.row == GP_FPS);
    gp_pad(&p, 0, 0, 5000, -31000, M, &r); assert(p.row == GP_FPS);
    gp_close(&p); assert(!gp_pad(&p, 0, 0, 0, -31000, M, &r));   // no button held: the stick is the game's again

    // another game: nothing the host can change but the counter, and one mode is no choice
    game_panel q = {0}; gp_modes_parse(&q, "normal:Normal:", "normal"); gp_open(&q);
    assert(!q.nmode && q.row == GP_COUNTER && !gp_shown(&q, GP_FPS) && !gp_shown(&q, GP_HDR));
    gp_modes_parse(&q, "a:A:1|b:B:2", "custom"); assert(q.nmode == 2 && q.mode == -1 && !gp_shown(&q, GP_RESTART));
    gp_open(&q); tap(&q, DM_BTN_RIGHT); assert(q.mode == 0 && gp_shown(&q, GP_RESTART));
    puts("t_game_panel: ok"); return 0;
}
