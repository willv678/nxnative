// The view of the in-game settings panel (game_panel.h): one card at the right of the picture, so a change to it is seen beside the panel, drawn in one view with the
// controls' places worked out by gp_layout, which the clicks use too. Built without a window by tests/t_game_panel_mac.m.
#pragma once
#include "game_panel.h"
#include "home_quit_mac.h"

typedef struct { CGFloat k; NSRect card, title, row[GP_ROWS], ctl[GP_ROWS], close; } gp_places;   // y grows downwards (the view is flipped); ctl: a slider's track, or the switch
static gp_places gp_layout_at(const game_panel *p, NSSize s, CGFloat k) {
    gp_places l = {.k = k}; CGFloat w = 380 * k, pad = 22 * k, in = 10 * k, y = pad;
    if (w > s.width - 24 * k) w = s.width - 24 * k;
    l.close = NSMakeRect(w - pad - 92 * k, y - 3 * k, 92 * k, 34 * k); l.title = NSMakeRect(pad, y, l.close.origin.x - pad, 28 * k); y += 44 * k;
    for (int r = 0; r < GP_ROWS; r++) {
        if (!gp_shown(p, (gp_row)r)) continue;
        int slider = r != GP_COUNTER; l.row[r] = NSMakeRect(pad - in, y, w - 2 * (pad - in), (slider ? 92 : 56) * k);
        l.ctl[r] = slider ? NSMakeRect(pad + 14 * k, y + 50 * k, w - 2 * pad - 28 * k, 6 * k) : NSMakeRect(w - pad - 50 * k, y + 13 * k, 50 * k, 30 * k);
        y = NSMaxY(l.row[r]) + 4 * k;
    }
    y += pad - in;
    CGFloat x = s.width - w - 28 * k, top = (s.height - y) / 2; if (x < 12 * k) x = (s.width - w) / 2; if (top < 0) top = 0;
    l.card = NSMakeRect(x, top, w, y); l.title = NSOffsetRect(l.title, x, top); l.close = NSOffsetRect(l.close, x, top);
    for (int r = 0; r < GP_ROWS; r++) if (gp_shown(p, (gp_row)r)) { l.row[r] = NSOffsetRect(l.row[r], x, top); l.ctl[r] = NSOffsetRect(l.ctl[r], x, top); }
    return l;
}
static gp_places gp_layout(const game_panel *p, NSSize s) {
    CGFloat k = hq_scale(s); gp_places l = gp_layout_at(p, s, k);
    if (l.card.size.height > s.height) l = gp_layout_at(p, s, k * s.height / l.card.size.height * 0.99);   // a very small window: a smaller card
    return l;
}
static CGFloat gp_stop_x(const game_panel *p, const gp_places *l, gp_row r, int i) { return l->ctl[r].origin.x + l->ctl[r].size.width * i / (gp_choices(p, r) - 1); }
static int gp_stop_at(const game_panel *p, const gp_places *l, gp_row r, CGFloat x) {   // the stop nearest to x
    int n = gp_choices(p, r), i = (int)lround((x - l->ctl[r].origin.x) / l->ctl[r].size.width * (n - 1)); return i < 0 ? 0 : i >= n ? n - 1 : i;
}
static void gp_text(NSString *s, NSRect r, CGFloat size, NSFontWeight w, NSColor *c, NSTextAlignment a) {   // one line, in the middle of r's height, smaller when it is too long
    NSFont *f = [NSFont monospacedDigitSystemFontOfSize:hq_fit(s, size, r.size.width) weight:w];
    NSMutableParagraphStyle *ps = [NSMutableParagraphStyle new]; ps.alignment = a; ps.lineBreakMode = NSLineBreakByTruncatingTail;
    CGFloat h = ceil(f.ascender - f.descender);
    [s drawInRect:NSMakeRect(r.origin.x, r.origin.y + (r.size.height - h) / 2, r.size.width, h) withAttributes:@{NSFontAttributeName: f, NSForegroundColorAttributeName: c, NSParagraphStyleAttributeName: ps}];
}
@interface GpView : HqScrim
@property(nonatomic) const game_panel *panel;
@property(nonatomic, copy) void (^picked)(gp_row row, int choice);   // a click on a control, or a slider dragged to another stop
@property(nonatomic, copy) void (^outside)(void);                    // a click on Close or beside the card
@end
@implementation GpView { int _drag; }   // the slider the mouse holds, + 1
- (BOOL)isFlipped { return YES; }
- (BOOL)acceptsFirstMouse:(NSEvent *)e { (void)e; return YES; }
- (void)drawRect:(NSRect)dirty {
    (void)dirty; const game_panel *p = self.panel; gp_places l = gp_layout(p, self.bounds.size); CGFloat k = l.k;
    NSBezierPath *card = [NSBezierPath bezierPathWithRoundedRect:l.card xRadius:22 * k yRadius:22 * k];
    [[HQ_BACKGROUND colorWithAlphaComponent:0.93] setFill]; [card fill];
    [[NSColor colorWithWhite:1 alpha:0.12] setStroke]; card.lineWidth = 1; [card stroke];
    gp_text(@"Settings", l.title, 20 * k, NSFontWeightBold, NSColor.whiteColor, NSTextAlignmentLeft);
    NSColor *dim = [NSColor colorWithWhite:1 alpha:0.55], *track = [NSColor colorWithWhite:1 alpha:0.18];
    for (int r = 0; r < GP_ROWS; r++) {
        if (!gp_shown(p, (gp_row)r)) continue;
        NSRect row = l.row[r], c = l.ctl[r]; int now = gp_choice(p, (gp_row)r), slider = r != GP_COUNTER;
        if ((int)p->row == r) { [[NSColor colorWithWhite:1 alpha:0.09] setFill]; [[NSBezierPath bezierPathWithRoundedRect:row xRadius:14 * k yRadius:14 * k] fill]; }
        NSRect head = NSMakeRect(l.title.origin.x, row.origin.y + (slider ? 10 * k : 0), NSMaxX(row) - 10 * k - l.title.origin.x, slider ? 24 * k : row.size.height);
        gp_text(@(gp_label((gp_row)r)), head, 15 * k, NSFontWeightMedium, NSColor.whiteColor, NSTextAlignmentLeft);
        if (!slider) {   // a switch
            CGFloat h = c.size.height; [(now ? NSColor.systemBlueColor : track) setFill]; [[NSBezierPath bezierPathWithRoundedRect:c xRadius:h / 2 yRadius:h / 2] fill];
            [NSColor.whiteColor setFill]; [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(now ? NSMaxX(c) - h + 3 * k : c.origin.x + 3 * k, c.origin.y + 3 * k, h - 6 * k, h - 6 * k)] fill];
            continue;
        }
        CGFloat x = gp_stop_x(p, &l, (gp_row)r, now), mid = NSMidY(c), h = c.size.height;
        [track setFill]; [[NSBezierPath bezierPathWithRoundedRect:c xRadius:h / 2 yRadius:h / 2] fill];
        [NSColor.systemBlueColor setFill]; [[NSBezierPath bezierPathWithRoundedRect:NSMakeRect(c.origin.x, c.origin.y, x - c.origin.x + h / 2, h) xRadius:h / 2 yRadius:h / 2] fill];
        for (int i = 0; i < gp_choices(p, (gp_row)r); i++) {
            CGFloat sx = gp_stop_x(p, &l, (gp_row)r, i); [[NSColor colorWithWhite:1 alpha:0.7] setFill];
            [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(sx - 2 * k, mid - 2 * k, 4 * k, 4 * k)] fill];
            gp_text(@(gp_choice_label(p, (gp_row)r, i)), NSMakeRect(sx - 26 * k, NSMaxY(c) + 10 * k, 52 * k, 18 * k), 12 * k, i == now ? NSFontWeightSemibold : NSFontWeightRegular, i == now ? NSColor.whiteColor : dim, NSTextAlignmentCenter);
        }
        [NSColor.whiteColor setFill]; [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(x - 10 * k, mid - 10 * k, 20 * k, 20 * k)] fill];
    }
    // the way out: at the top right, with the controller's button on it. Esc closes too
    [[NSColor colorWithWhite:1 alpha:0.14] setFill]; [[NSBezierPath bezierPathWithRoundedRect:l.close xRadius:l.close.size.height / 2 yRadius:l.close.size.height / 2] fill];
    NSRect b = NSMakeRect(l.close.origin.x + 8 * k, l.close.origin.y + 7 * k, 20 * k, 20 * k);
    [NSColor.whiteColor setFill]; [[NSBezierPath bezierPathWithOvalInRect:b] fill];
    gp_text(@"B", b, 12 * k, NSFontWeightBold, HQ_BACKGROUND, NSTextAlignmentCenter);
    gp_text(@"Close", NSMakeRect(NSMaxX(b) + 6 * k, l.close.origin.y, NSMaxX(l.close) - NSMaxX(b) - 14 * k, l.close.size.height), 14 * k, NSFontWeightSemibold, NSColor.whiteColor, NSTextAlignmentLeft);
}
- (void)mouseDown:(NSEvent *)e {
    NSPoint at = [self convertPoint:e.locationInWindow fromView:nil]; const game_panel *p = self.panel; gp_places l = gp_layout(p, self.bounds.size); _drag = 0;
    if (!NSPointInRect(at, l.card) || NSPointInRect(at, l.close)) { if (self.outside) self.outside(); return; }
    for (int r = 0; r < GP_ROWS; r++) {
        if (!gp_shown(p, (gp_row)r) || !NSPointInRect(at, l.row[r])) continue;
        if (r == GP_COUNTER) { if (self.picked) self.picked((gp_row)r, !gp_choice(p, (gp_row)r)); return; }
        _drag = r + 1; [self mouseDragged:e]; return;
    }
}
- (void)mouseDragged:(NSEvent *)e {
    if (!_drag) return;
    const game_panel *p = self.panel; gp_places l = gp_layout(p, self.bounds.size); gp_row r = (gp_row)(_drag - 1);
    int i = gp_stop_at(p, &l, r, [self convertPoint:e.locationInWindow fromView:nil].x);
    if ((i != gp_choice(p, r) || p->row != r) && self.picked) self.picked(r, i);
}
- (void)mouseUp:(NSEvent *)e { (void)e; _drag = 0; }
@end
static GpView *gp_view(NSRect bounds, const game_panel *p) {
    GpView *v = [[GpView alloc] initWithFrame:bounds]; v.panel = p; v.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable; v.wantsLayer = YES;
    v.layerContentsRedrawPolicy = NSViewLayerContentsRedrawOnSetNeedsDisplay;
    v.accessibilityElement = YES; v.accessibilityRole = NSAccessibilityGroupRole; v.accessibilityLabel = @"Settings";
    return v;
}
// The frame rate, small, at the top right. A click goes through it
@interface GpCounter : NSView
@property(nonatomic) int fps;
@end
@implementation GpCounter
- (BOOL)isFlipped { return YES; }
- (NSView *)hitTest:(NSPoint)p { (void)p; return nil; }
- (void)setFps:(int)f { if (f != _fps) { _fps = f; self.needsDisplay = YES; } }
- (void)drawRect:(NSRect)d {
    (void)d; CGFloat h = self.bounds.size.height;
    [[NSColor colorWithWhite:0 alpha:0.55] setFill]; [[NSBezierPath bezierPathWithRoundedRect:self.bounds xRadius:h * 0.32 yRadius:h * 0.32] fill];
    gp_text(self.fps > 0 ? [NSString stringWithFormat:@"%d", self.fps] : @"–", self.bounds, h * 0.58, NSFontWeightSemibold, NSColor.whiteColor, NSTextAlignmentCenter);
}
@end
static GpCounter *gp_counter(NSRect bounds) {
    CGFloat k = hq_scale(bounds.size), w = 46 * k, h = 26 * k;
    GpCounter *c = [[GpCounter alloc] initWithFrame:NSMakeRect(bounds.size.width - w - 14 * k, bounds.size.height - h - 14 * k, w, h)];
    c.autoresizingMask = NSViewMinXMargin | NSViewMinYMargin; c.wantsLayer = YES;
    return c;
}
