#import <Cocoa/Cocoa.h>
#include "yremote/os/cursor.h"
#include "yremote/base/codec.h"

/* the system's cursor told apart from the standard ones by its picture and hot spot */
static NSData *png_of(NSCursor *c) {
    NSImage *img = c.image;
    CGImageRef cg = [img CGImageForProposedRect:NULL context:nil hints:nil];
    if (!cg) return nil;
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithCGImage:cg];
    return [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
}

int yr_cursor_kind(void) {
    @autoreleasepool {
        static NSArray *stds;
        static NSArray *pngs;
        static const int kinds[] = { YR_CK_ARROW, YR_CK_HAND, YR_CK_TEXT, YR_CK_RESIZE_EW, YR_CK_RESIZE_NS, YR_CK_MOVE, YR_CK_NOT_ALLOWED };
        static int kind_of[8];
        if (!stds) {
            [NSApplication sharedApplication];   /* (a process with no window, the session process: AppKit set up) */
            NSCursor *all[7] = { [NSCursor arrowCursor], [NSCursor pointingHandCursor], [NSCursor IBeamCursor],
                                 [NSCursor resizeLeftRightCursor], [NSCursor resizeUpDownCursor], [NSCursor openHandCursor],
                                 [NSCursor operationNotAllowedCursor] };
            NSMutableArray *s = [NSMutableArray array], *p = [NSMutableArray array];
            for (int i = 0; i < 7; i++) {
                if (!all[i]) continue;   /* (none outside a window server session: those kinds are not told apart) */
                kind_of[s.count] = kinds[i];
                [s addObject:all[i]];
                [p addObject:png_of(all[i]) ?: [NSData data]];
            }
            stds = s;
            pngs = p;
        }
        NSCursor *cur = [NSCursor currentSystemCursor];
        if (!cur) return YR_CK_ARROW;
        NSData *d = png_of(cur);
        for (NSUInteger i = 0; i < stds.count; i++) {
            NSCursor *s = stds[i];
            if (NSEqualPoints(s.hotSpot, cur.hotSpot) && d && [d isEqualToData:pngs[i]]) return kind_of[i];
        }
        return YR_CK_ARROW;
    }
}
