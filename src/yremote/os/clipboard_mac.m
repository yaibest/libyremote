#import <Cocoa/Cocoa.h>
#include "yremote/os/clipboard.h"
#include "yremote/base/yrutil.h"

int64_t yr_clip_count(void) { return (int64_t)[NSPasteboard generalPasteboard].changeCount; }

int yr_clip_text(char *out, size_t cap) {
    @autoreleasepool {
        NSPasteboard *pb = [NSPasteboard generalPasteboard];
        /* (nspasteboard.org: marked concealed or transient by password managers) */
        for (NSString *t in pb.types)
            if ([t isEqualToString:@"org.nspasteboard.ConcealedType"] || [t isEqualToString:@"org.nspasteboard.TransientType"]) return -1;
        NSString *s = [pb stringForType:NSPasteboardTypeString];
        if (!s || !cap) return -1;
        const char *u = s.UTF8String;
        size_t n = strlen(u), k = yb_utf8_cut(u, n, cap - 1);
        memcpy(out, u, k);
        out[k] = 0;
        return (int)k;
    }
}

int64_t yr_clip_set_text(const char *text, size_t len) {
    @autoreleasepool {
        NSString *s = [[NSString alloc] initWithBytes:text length:len encoding:NSUTF8StringEncoding];
        if (!s) return yr_clip_count();
        NSPasteboard *pb = [NSPasteboard generalPasteboard];
        [pb clearContents];
        [pb setString:s forType:NSPasteboardTypeString];
        return (int64_t)pb.changeCount;
    }
}

static NSPasteboardType const FROM_REMOTE = @"best.yai.yremote.from-remote";

bool yr_clip_from_remote(void) {
    @autoreleasepool { return [[NSPasteboard generalPasteboard].types containsObject:FROM_REMOTE]; }
}

static bool concealed(NSPasteboard *pb) {
    for (NSString *t in pb.types)
        if ([t isEqualToString:@"org.nspasteboard.ConcealedType"] || [t isEqualToString:@"org.nspasteboard.TransientType"]) return true;
    return false;
}

static NSArray<NSURL *> *file_urls(NSPasteboard *pb) {
    return [pb readObjectsForClasses:@[ [NSURL class] ] options:@{ NSPasteboardURLReadingFileURLsOnlyKey : @YES }];
}

size_t yr_clip_image(uint8_t **png) {
    @autoreleasepool {
        *png = NULL;
        NSPasteboard *pb = [NSPasteboard generalPasteboard];
        if (concealed(pb) || file_urls(pb).count) return 0;
        NSData *d = [pb dataForType:NSPasteboardTypePNG];
        if (!d) {   /* (screenshots and most apps put TIFF: made PNG here) */
            NSData *t = [pb dataForType:NSPasteboardTypeTIFF];
            NSBitmapImageRep *rep = t ? [NSBitmapImageRep imageRepWithData:t] : nil;
            d = rep ? [rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] : nil;
        }
        if (!d || !d.length || d.length > YR_CLIP_IMAGE_MAX) return 0;
        *png = yb_malloc(d.length);
        memcpy(*png, d.bytes, d.length);
        return d.length;
    }
}

int64_t yr_clip_set_image(const uint8_t *png, size_t len) {
    @autoreleasepool {
        NSPasteboard *pb = [NSPasteboard generalPasteboard];
        NSData *d = [NSData dataWithBytes:png length:len];
        NSBitmapImageRep *rep = [NSBitmapImageRep imageRepWithData:d];
        if (!rep) return yr_clip_count();   /* (not an image: nothing set) */
        [pb clearContents];
        [pb setData:d forType:NSPasteboardTypePNG];
        NSData *tiff = [rep TIFFRepresentation];   /* (apps that read only TIFF) */
        if (tiff) [pb setData:tiff forType:NSPasteboardTypeTIFF];
        [pb setData:[NSData data] forType:FROM_REMOTE];
        return (int64_t)pb.changeCount;
    }
}

int yr_clip_files(char **out, int max) {
    @autoreleasepool {
        NSPasteboard *pb = [NSPasteboard generalPasteboard];
        if (concealed(pb)) return 0;
        int n = 0;
        for (NSURL *u in file_urls(pb)) {
            if (n == max) break;
            const char *p = u.path.fileSystemRepresentation;
            if (p) out[n++] = yb_strndup(p, strlen(p));
        }
        return n;
    }
}

int64_t yr_clip_set_files(const char *const *paths, int n) {
    @autoreleasepool {
        NSMutableArray *urls = [NSMutableArray array];
        for (int i = 0; i < n; i++) [urls addObject:[NSURL fileURLWithPath:[NSString stringWithUTF8String:paths[i]]]];
        NSPasteboard *pb = [NSPasteboard generalPasteboard];
        [pb clearContents];
        [pb writeObjects:urls];
        [pb addTypes:@[ FROM_REMOTE ] owner:nil];
        [pb setData:[NSData data] forType:FROM_REMOTE];
        return (int64_t)pb.changeCount;
    }
}
