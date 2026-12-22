/* The system clipboard's text (docs/design/input.md "剪贴板"). clipboard_mac.m: NSPasteboard. */
#ifndef YR_OS_CLIPBOARD_H
#define YR_OS_CLIPBOARD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* a number that changes whenever anything copies (cheap: poll it) */
int64_t yr_clip_count(void);
/* the text, at most cap - 1 bytes (cut at a character), NUL ended: its length; -1 when there is no text, or it is
 * marked concealed (a password manager's "do not sync") */
int yr_clip_text(char *out, size_t cap);
/* sets the text; returns the count after it (to tell this change from the person's) */
int64_t yr_clip_set_text(const char *text, size_t len);

#define YR_CLIP_IMAGE_MAX (64u << 20)   /* bytes of PNG (input.md: images up to 64 MB) */
#define YR_CLIP_FILES_MAX 16

/* the image on the clipboard as PNG (malloc'd into *png, the caller frees): its length; 0 when there is none, it is
 * bigger than YR_CLIP_IMAGE_MAX, or files are there too (copied files win) */
size_t yr_clip_image(uint8_t **png);
int64_t yr_clip_set_image(const uint8_t *png, size_t len);   /* the count after, as yr_clip_set_text */
/* the files on the clipboard (copied in Finder / Explorer): their paths (each malloc'd, UTF-8) into out: the count */
int yr_clip_files(char **out, int max);
int64_t yr_clip_set_files(const char *const *paths, int n);
/* what is there now is an image or files yr_clip_set_* put there, in this process or another of ours (they mark it): it
 * came from a connected computer, and is not sent on (two computers viewing each other would send it round for ever) */
bool yr_clip_from_remote(void);

#endif
