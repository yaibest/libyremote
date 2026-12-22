#import <CoreText/CoreText.h>
#import <Foundation/Foundation.h>

#include "yremote/os/font.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

/* the file of the font named ps (a PostScript name) and the face of it in that file (a collection's faces in order) */
static bool find(NSString *ps, yr_font_file *out) {
    CTFontRef f = CTFontCreateWithName((__bridge CFStringRef)ps, 12, NULL);
    if (!f) return false;
    NSURL *url = (__bridge_transfer NSURL *)CTFontCopyAttribute(f, kCTFontURLAttribute);
    NSString *got = (__bridge_transfer NSString *)CTFontCopyPostScriptName(f);
    CFRelease(f);
    if (!url || ![got isEqualToString:ps]) return false;   /* (CoreText gave another font: not installed) */
    NSArray *descs = (__bridge_transfer NSArray *)CTFontManagerCreateFontDescriptorsFromURL((__bridge CFURLRef)url);
    int face = -1;
    for (NSUInteger i = 0; i < descs.count; i++) {
        NSString *n = (__bridge_transfer NSString *)CTFontDescriptorCopyAttribute((__bridge CTFontDescriptorRef)descs[i], kCTFontNameAttribute);
        if ([n isEqualToString:ps]) { face = (int)i; break; }
    }
    if (face < 0) return false;
    int fd = open(url.fileSystemRepresentation, O_RDONLY);
    if (fd < 0) return false;
    struct stat st;
    void *p = fstat(fd, &st) == 0 && st.st_size > 0 ? mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    close(fd);
    if (p == MAP_FAILED) return false;
    out->data = p;
    out->size = (size_t)st.st_size;
    out->face = face;
    return true;
}

bool yr_font_cjk(bool medium, yr_font_file *out) {
    @autoreleasepool {
        NSArray *names = medium ? @[ @"PingFangSC-Medium", @"HiraginoSansGB-W6", @"STHeitiSC-Medium" ]
                                : @[ @"PingFangSC-Regular", @"HiraginoSansGB-W3", @"STHeitiSC-Light" ];
        for (NSString *n in names) if (find(n, out)) return true;
        return false;
    }
}
