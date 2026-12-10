/* fmap.h: what oofs-fuse turns between Linux's terms and the volume's, kept apart from libfuse so that the host
 * tests check it without FUSE: names (UTF-8 to Latin-1 and back, and which errno a refused name gets), the
 * library's errors as errno values, dates as time_t, and a record's mode bits. */
#ifndef OOFS_FMAP_H
#define OOFS_FMAP_H

#include <stdint.h>
#include <sys/types.h>
#include <time.h>
#include <errno.h>
#include "oofs.h"

#ifndef EUCLEAN                 /* Linux's "structure needs cleaning"; macOS has none, so the nearest it has */
#define EUCLEAN EIO
#endif

/* A Linux name (UTF-8, len bytes, no '/') as a volume name in out (OOFS_NAME_MAX bytes): its length, or a
 * negative errno: -ENAMETOOLONG over 255 UTF-8 bytes or 255 characters; -EILSEQ for bytes that aren't UTF-8, a
 * character outside Latin-1, or one of the excluded codes (the control characters, ':', the no-break space, the
 * soft hyphen); -EINVAL for an empty name, "." or "..". */
int fmap_name_in(const char *name, size_t len, uint8_t *out);

/* A volume name (Latin-1, n bytes) as UTF-8 in out, NUL-terminated (out holds 2 * n + 1 bytes): its length. */
size_t fmap_name_out(const uint8_t *name, uint8_t n, char *out);

/* The library's error as a positive errno value (0 for OOFS_OK). */
int fmap_errno(int oofs_err);

/* A date (FAT's packed form, local time) as a time_t, through the host's zone; 0 for no date. */
time_t fmap_time(uint32_t date);
/* A time_t as a date, local time, at two-second steps, clamped to 1980-01-01 00:00:00 .. 2107-12-31 23:59:58. */
uint32_t fmap_date(time_t t);

/* The mode Linux sees: the type, 0777 less the mount's umask, and the write bits clear when LOCKED. */
mode_t fmap_mode(uint16_t kind, uint16_t flags, mode_t umask_bits);
/* The flags after a chmod to mode: LOCKED set when it has no write bit, cleared when it has one. */
uint16_t fmap_chmod(uint16_t flags, mode_t mode);

/* ---- Extended attributes (F5; README.md, "Extended attributes") ---- */

/* What an xattr name is: another namespace's (ENOTSUP), a user.* name the volume doesn't map, one of the
 * user.oofs.* fields, or an item of the attribute stream (user.oofs.a.TAG, the tag in tag) or a name like one whose
 * tag isn't valid. */
enum fmap_xattr {
    FX_OTHER_NS, FX_USER_OTHER, FX_BAD_ITEM, FX_ITEM,
    FX_TYPE, FX_CREATOR, FX_FLAGS, FX_FINDER, FX_CRTIME, FX_BACKUP, FX_CHANGE
};
#define FMAP_ITEM_PREFIX "user.oofs.a."
#define FMAP_BACKUP_TAG  "BKUP"         /* the attribute stream's item that keeps the backup date (point 41) */
/* The name's kind; for FX_ITEM, its tag (1-4 characters, padded with spaces) in tag. */
int fmap_xattr_name(const char *name, uint8_t *tag);
/* An item's name, user.oofs.a.TAG with the tag's trailing spaces left off, NUL-terminated (out holds 17 bytes):
 * its length. */
size_t fmap_item_name(const uint8_t *tag, char *out);

/* The flags as words, "locked,hidden,..." in the order of their bits, NUL-terminated (out holds 64): its length. */
size_t fmap_flags_text(uint16_t flags, char *out);
/* Words separated by commas (spaces around them ignored; empty: none) as flags: 0, or -EINVAL for a word that
 * isn't a flag's. */
int fmap_flags_parse(const char *s, size_t n, uint16_t *flags);
/* A date as "YYYY-MM-DD HH:MM:SS", the volume's own (local) time, NUL-terminated (out holds 20): its length. */
size_t fmap_date_text(uint32_t date, char *out);
/* "YYYY-MM-DD HH:MM:SS" (or with 'T' between), a trailing newline ignored, as a date: 0, or -EINVAL unless a date
 * from 1980 to 2107 (an odd second is rounded down). */
int fmap_date_parse(const char *s, size_t n, uint32_t *date);
/* A type or creator from 0-4 bytes, padded with spaces (0 bytes: none, four 0 bytes): 0, or -E2BIG past 4. */
int fmap_code_parse(const char *s, size_t n, uint8_t *code);

#endif
