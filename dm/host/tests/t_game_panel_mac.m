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
        for (int i = 0; i < gp_choices(p, (gp_row)r); i++) {
            NSRect g = gp_segment(p, &l, (gp_row)r, i); NSPoint at = [v convertPoint:NSMakePoint(NSMidX(g), NSMidY(g)) toView:nil];
            [v mouseDown:[NSEvent mouseEventWithType:NSEventTypeLeftMouseDown location:at modifierFlags:0 timestamp:0 windowNumber:w.windowNumber context:nil eventNumber:0 clickCount:1 pressure:1]];
            CHECK(row == r && choice == i, "a click picks the control under it");
        }
    }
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
        game_panel p = {.has_fps = 1, .fps = 60, .has_hdr = 1, .hdr = 1};
        gp_modes_parse(&p, "quality:Quality:4K 30 fps|normal:Normal:1440p 60 fps|custom:Custom:1440p 60 fps", "normal"); gp_open(&p);
        show(&p, NSMakeSize(1280, 720), "panel"); show(&p, NSMakeSize(1728, 1117), "panel-full");
        gp_set(&p, GP_MODE, 0); p.row = GP_RESTART; show(&p, NSMakeSize(1280, 720), "panel-restart");
        game_panel q = {0}; gp_open(&q); show(&q, NSMakeSize(1280, 720), "panel-least"); show(&p, NSMakeSize(420, 420), "panel-tiny");
    }
    if (!fails) puts("t_game_panel_mac: ok");
    return fails != 0;
}
