/* (os/http.h) NSURLSession, waited for on this (worker) thread. */
#include "yremote/os/fetch.h"
#include "yremote/base/ident.h"
#include "yremote/base/yrutil.h"

#import <Foundation/Foundation.h>

#include <stdlib.h>
#include <string.h>

int yr_http(const char *url, const char *body, size_t body_len, int timeout_s, char **out, size_t *out_len, char *err, size_t errcap) {
    *out = NULL;
    *out_len = 0;
    @autoreleasepool {
        NSURL *u = [NSURL URLWithString:[NSString stringWithUTF8String:url ? url : ""]];
        if (!u || !u.scheme || !u.host) { yb_snprintf(err, errcap, "not an address"); return -1; }
        NSMutableURLRequest *rq = [NSMutableURLRequest requestWithURL:u cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
                                                      timeoutInterval:timeout_s];
        if (body) {
            rq.HTTPMethod = @"POST";
            rq.HTTPBody = [NSData dataWithBytes:body length:body_len];
            [rq setValue:@"application/json" forHTTPHeaderField:@"Content-Type"];
        }
        [rq setValue:(NSString *_Nonnull)[NSString stringWithUTF8String:yr_ident_get()->title] forHTTPHeaderField:@"User-Agent"];
        __block int status = -1;
        __block NSData *got = nil;
        __block NSString *why = nil;
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        NSURLSessionConfiguration *cfg = [NSURLSessionConfiguration ephemeralSessionConfiguration];
        cfg.timeoutIntervalForRequest = timeout_s;
        cfg.timeoutIntervalForResource = timeout_s;
        NSURLSession *s = [NSURLSession sessionWithConfiguration:cfg];
        NSURLSessionDataTask *t = [s dataTaskWithRequest:rq completionHandler:^(NSData *d, NSURLResponse *r, NSError *e) {
            if (e) why = e.localizedDescription;
            else {
                status = (int)((NSHTTPURLResponse *)r).statusCode;
                got = d;
            }
            dispatch_semaphore_signal(done);
        }];
        [t resume];
        if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(timeout_s + 2) * NSEC_PER_SEC)) != 0) {
            [t cancel];
            [s invalidateAndCancel];
            yb_snprintf(err, errcap, "no answer in %d s", timeout_s);
            return -1;
        }
        [s finishTasksAndInvalidate];
        if (status < 0) { yb_snprintf(err, errcap, "%s", why ? why.UTF8String : "no answer"); return -1; }
        if (got.length > YR_HTTP_BODY_MAX) { yb_snprintf(err, errcap, "the answer is too long"); return -1; }
        *out = yb_malloc(got.length + 1);
        memcpy(*out, got.bytes, got.length);
        (*out)[got.length] = 0;
        *out_len = got.length;
        return status;
    }
}
