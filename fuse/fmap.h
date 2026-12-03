/* fmap.h: what oofs-fuse turns between Linux's terms and the volume's, kept apart from libfuse so that the host
 * tests check it without FUSE: names (UTF-8 to Latin-1 and back, and which errno a refused name gets), the
 * library's errors as errno values, dates as time_t, and a record's mode bits. */
#ifndef OOFS_FMAP_H
#define OOFS_FMAP_H

#include <stdint.h>
#include <sys/types.h>
#include <time.h>
#include "oofs.h"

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

#endif
