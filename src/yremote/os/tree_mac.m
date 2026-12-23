#include "yremote/os/tree.h"

#import <Foundation/Foundation.h>

int yr_trash(const char *path) {
    @autoreleasepool {
        NSString *p = [NSString stringWithUTF8String:path];
        NSError *e = nil;
        yr_tstat s;
        int r = p ? yr_tstat_of(path, &s) : YR_TE_NAME;
        if (r) return r;
        /* (the link itself goes, not what it points at: a URL from a path does not follow it) */
        if ([[NSFileManager defaultManager] trashItemAtURL:[NSURL fileURLWithPath:p isDirectory:s.kind == YR_T_DIR] resultingItemURL:nil error:&e]) return 0;
        if ([e.domain isEqualToString:NSCocoaErrorDomain]) {
            if (e.code == NSFeatureUnsupportedError) return YR_TE_NOTRASH;
            if (e.code == NSFileWriteNoPermissionError || e.code == NSFileWriteVolumeReadOnlyError) return YR_TE_DENIED;
            if (e.code == NSFileNoSuchFileError) return YR_TE_NOENT;
        }
        return YR_TE_IO;
    }
}
