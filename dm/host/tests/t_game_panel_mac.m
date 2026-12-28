// The in-game settings panel's view (game_panel_mac.h), without a game or a visible window: every row inside the card, the card inside the picture, clicks on the right control.
// DM_GAME_PANEL_CAPTURE=<folder> also draws it over a stand-in picture into PNG files there.
#import "../game_panel_mac.h"
static int fails;
#define CHECK(c, msg) do { if (!(c)) { fails++; fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); } } while (0)
@interface Backdrop : NSView @end
@implementation Backdrop
- (void)drawRect:(NSRect)r {
    (void)r; [[[NSGradient alloc] initWithColors:@[hq_color(0.20, 0.42, 0.62, 1), hq_color(0.42, 0.62, 0.30, 1), hq_color(0.86, 0.74, 0.42, 1)]] drawInRect:self.bounds angle:-70];
}
@end
static void show(game_panel *p, NSSize s, const char *name) {
    NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(-100000, -100000, s.width, s.height) styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
    Backdrop *b = [[Backdrop alloc] initWithFrame:NSMakeRect(0, 0, s.width, s.height)]; w.contentView = b;
    GpView *v = gp_view(b.bounds, p); [b addSubview:v]; GpCounter *c = gp_counter(b.bounds); c.fps = 60; [b addSubview:c];
    gp_places l = gp_layout(p, s);
    CHECK(NSContainsRect(v.bounds, l.card), name);
    __block int row = -1, choice = -1, out = 0; v.picked = ^(gp_row r, int i) { row = r; choice = i; }; v.outside = ^{ out = 1; };
    for (int r = 0; r < GP_ROWS; r++) {
        if (!gp_shown(p, (gp_row)r)) continue;
        CHECK(NSContainsRect(l.card, l.row[r]) && NSContainsRect(l.row[r], l.ctl[r]), "a row is inside the card");
        for (int o = 0; o < r; o++) if (gp_shown(p, (gp_row)o)) CHECK(!NSIntersectsRect(l.row[r], l.row[o]), "rows do not overlap");
        NSEvent *(^at)(NSEventType, CGFloat) = ^(NSEventType t, CGFloat x) { return [NSEvent mouseEventWithType:t location:[v convertPoint:NSMakePoint(x, NSMidY(l.ctl[r])) toView:nil] modifierFlags:0 timestamp:0 windowNumber:w.windowNumber context:nil eventNumber:0 clickCount:1 pressure:1]; };
        if (r == GP_COUNTER) { [v mouseDown:at(NSEventTypeLeftMouseDown, NSMidX(l.ctl[r]))]; CHECK(row == r && choice == !p->counter, "a click flips the switch"); continue; }
        int n = gp_choices(p, (gp_row)r), now = gp_choice(p, (gp_row)r), to = now ? 0 : n - 1; CGFloat near = (gp_stop_x(p, &l, (gp_row)r, 1) - gp_stop_x(p, &l, (gp_row)r, 0)) * 0.3;
        p->row = GP_COUNTER; [v mouseDown:at(NSEventTypeLeftMouseDown, gp_stop_x(p, &l, (gp_row)r, now) + (now ? -near : near))]; CHECK(row == r && choice == now, "a click near a stop snaps to it");
        choice = -1; [v mouseDragged:at(NSEventTypeLeftMouseDragged, to ? 1e5 : -1e5)]; CHECK(row == r && choice == to, "a drag past the end is the last stop");
        [v mouseUp:at(NSEventTypeLeftMouseUp, 0)]; choice = -1; [v mouseDragged:at(NSEventTypeLeftMouseDragged, gp_stop_x(p, &l, (gp_row)r, to))]; CHECK(choice == -1, "nothing is dragged after the button is up");
    }
    p->row = GP_RES; if (!gp_shown(p, GP_RES)) p->row = GP_COUNTER;
    [v mouseDown:[NSEvent mouseEventWithType:NSEventTypeLeftMouseDown location:NSMakePoint(5, 5) modifierFlags:0 timestamp:0 windowNumber:w.windowNumber context:nil eventNumber:0 clickCount:1 pressure:1]];
    CHECK(out, "a click beside the card"); out = 0;
    [v mouseDown:[NSEvent mouseEventWithType:NSEventTypeLeftMouseDown location:[v convertPoint:NSMakePoint(NSMidX(l.close), NSMidY(l.close)) toView:nil] modifierFlags:0 timestamp:0 windowNumber:w.windowNumber context:nil eventNumber:0 clickCount:1 pressure:1]];
    CHECK(out && NSContainsRect(l.card, l.close), "a click on Close");
    CHECK(![c hitTest:c.frame.origin], "the counter takes no clicks");
    const char *dir = getenv("DM_GAME_PANEL_CAPTURE"); if (!dir) return;
    NSBitmapImageRep *rep = [b bitmapImageRepForCachingDisplayInRect:b.bounds]; [b cacheDisplayInRect:b.bounds toBitmapImageRep:rep];
    [[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:[NSString stringWithFormat:@"%s/%s.png", dir, name] atomically:YES];
}
int main(void) {
    @autoreleasepool {
        [NSApplication sharedApplication];
        game_panel p = {.fps_max = 120, .fps = 60, .counter = 1};
        gp_res_parse(&p, "1080p:0.5|1440p:0.6667|1800p:0.8333|4K:1", "1440p"); gp_open(&p);
        show(&p, NSMakeSize(1280, 720), "panel"); show(&p, NSMakeSize(1728, 1117), "panel-full"); show(&p, NSMakeSize(300, 200), "panel-tiny");
        game_panel q = {0}; gp_open(&q); show(&q, NSMakeSize(1280, 720), "panel-least");
    }
    if (!fails) puts("t_game_panel_mac: ok");
    return fails != 0;
}
