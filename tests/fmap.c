/* fmap.c: F4's host tests of what oofs-fuse turns between Linux and the volume, without FUSE: names from UTF-8
 * and back with the errno each refusal gets, the library's errors as errno values, dates through the host's zone
 * at two-second steps and clamped to the format's range, and the mode bits with the LOCKED flag. */
#define _XOPEN_SOURCE 700
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "fmap.h"

static int failures, checks;

#define CHECK_EQ(a, b) do { long long a_ = (long long)(a), b_ = (long long)(b); checks++; if (a_ != b_) { \
    failures++; fprintf(stderr, "%s:%d: %s is %lld, not %lld\n", __FILE__, __LINE__, #a, a_, b_); } } while (0)

static int in(const char *s)
{
    uint8_t out[OOFS_NAME_MAX];
    return fmap_name_in(s, strlen(s), out);
}

static void test_names(void)
{
    uint8_t out[OOFS_NAME_MAX];
    char back[2 * OOFS_NAME_MAX + 1], longname[300];
    int n;

    n = fmap_name_in("\xc3\x89" "cole", 6, out);           /* "École" */
    CHECK_EQ(n, 5);
    CHECK_EQ(out[0], 0xC9);
    CHECK_EQ(fmap_name_out(out, (uint8_t)n, back), 6);
    CHECK_EQ(strcmp(back, "\xc3\x89" "cole"), 0);
    CHECK_EQ(in("plain.txt"), 9);
    CHECK_EQ(in("\xc3\xbf"), 1);                            /* ÿ, U+00FF: the last of Latin-1 */
    CHECK_EQ(in("\xc4\x80"), -EILSEQ);                      /* U+0100 */
    CHECK_EQ(in("\xe2\x82\xac"), -EILSEQ);                  /* the euro sign */
    CHECK_EQ(in("\xf0\x9f\x98\x80"), -EILSEQ);              /* an emoji */
    CHECK_EQ(in("\xc1\x81"), -EILSEQ);                      /* an overlong 'A' */
    CHECK_EQ(in("\xc3"), -EILSEQ);                          /* cut short */
    CHECK_EQ(in("\xe9t\xe9"), -EILSEQ);                     /* Latin-1 bytes, not UTF-8 */
    CHECK_EQ(in("a:b"), -EILSEQ);
    CHECK_EQ(in("tab\there"), -EILSEQ);
    CHECK_EQ(in("del\x7f"), -EILSEQ);
    CHECK_EQ(in("\xc2\x85"), -EILSEQ);                      /* U+0085, a C1 control */
    CHECK_EQ(in("no\xc2\xa0" "break"), -EILSEQ);            /* the no-break space */
    CHECK_EQ(in("soft\xc2\xad"), -EILSEQ);                  /* the soft hyphen */
    CHECK_EQ(in("."), -EINVAL);
    CHECK_EQ(in(".."), -EINVAL);
    CHECK_EQ(in("..."), 3);
    CHECK_EQ(in(""), -EINVAL);
    memset(longname, 'a', 255);
    longname[255] = 0;
    CHECK_EQ(in(longname), 255);
    longname[255] = 'a';
    longname[256] = 0;
    CHECK_EQ(in(longname), -ENAMETOOLONG);
    /* 128 two-byte characters: 128 characters, 256 bytes */
    for (n = 0; n < 128; n++) {
        longname[2 * n] = (char)0xC3;
        longname[2 * n + 1] = (char)0xA9;
    }
    longname[256] = 0;
    CHECK_EQ(in(longname), -ENAMETOOLONG);
    longname[254] = 'x';
    longname[255] = 0;                                      /* 127 é and an x: 255 bytes */
    CHECK_EQ(in(longname), 128);
}

static void test_errors(void)
{
    CHECK_EQ(fmap_errno(OOFS_OK), 0);
    CHECK_EQ(fmap_errno(OOFS_ENOENT), ENOENT);
    CHECK_EQ(fmap_errno(OOFS_EEXIST), EEXIST);
    CHECK_EQ(fmap_errno(OOFS_ENOTEMPTY), ENOTEMPTY);
    CHECK_EQ(fmap_errno(OOFS_ENOTDIR), ENOTDIR);
    CHECK_EQ(fmap_errno(OOFS_EISDIR), EISDIR);
    CHECK_EQ(fmap_errno(OOFS_EFBIG), EFBIG);
    CHECK_EQ(fmap_errno(OOFS_ENOSPC), ENOSPC);
    CHECK_EQ(fmap_errno(OOFS_EROFS), EROFS);
    CHECK_EQ(fmap_errno(OOFS_ENAME), EILSEQ);
    CHECK_EQ(fmap_errno(OOFS_ECORRUPT), EUCLEAN);
    CHECK_EQ(fmap_errno(OOFS_EIO), EIO);
    CHECK_EQ(fmap_errno(-99), EIO);
}

static void test_dates(void)
{
    struct oofs_tm t = { 2026, 12, 3, 14, 30, 58 };
    uint32_t d;
    time_t s;

    setenv("TZ", "UTC0", 1);
    tzset();
    oofs_date_pack(&t, &d);
    s = fmap_time(d);
    CHECK_EQ(s, 1796308258LL);                              /* 2026-12-03 14:30:58 UTC */
    CHECK_EQ(fmap_date(s), d);
    CHECK_EQ(fmap_date(s + 1), d);                          /* an odd second rounds down */
    CHECK_EQ(fmap_time(fmap_date(s + 2)), s + 2);
    CHECK_EQ(fmap_time(0), 0);                              /* no date */
    CHECK_EQ(fmap_time(fmap_date(0)), 315532800LL);         /* 1970 clamps to 1980-01-01 */
    CHECK_EQ(fmap_time(fmap_date(-5)), 315532800LL);
    CHECK_EQ(fmap_time(fmap_date((time_t)4354819198LL + 1000)), 4354819198LL);   /* 2107-12-31 23:59:58 */
    setenv("TZ", "EST5", 1);                                /* local time: the host's zone */
    tzset();
    CHECK_EQ(fmap_time(d), 1796308258LL + 5 * 3600);
    CHECK_EQ(fmap_date(1796308258LL + 5 * 3600), d);
}

static void test_modes(void)
{
    CHECK_EQ(fmap_mode(OOFS_KIND_FILE, 0, 022), S_IFREG | 0755);
    CHECK_EQ(fmap_mode(OOFS_KIND_FOLDER, 0, 077), S_IFDIR | 0700);
    CHECK_EQ(fmap_mode(OOFS_KIND_FILE, OOFS_FL_LOCKED, 022), S_IFREG | 0555);
    CHECK_EQ(fmap_mode(OOFS_KIND_FILE, OOFS_FL_LOCKED | OOFS_FL_HIDDEN, 0), S_IFREG | 0555);
    CHECK_EQ(fmap_chmod(0, 0444), OOFS_FL_LOCKED);          /* chmod a-w */
    CHECK_EQ(fmap_chmod(OOFS_FL_LOCKED | OOFS_FL_HIDDEN, 0644), OOFS_FL_HIDDEN);    /* u+w */
    CHECK_EQ(fmap_chmod(OOFS_FL_LOCKED, 0020), 0);          /* any write bit */
    CHECK_EQ(fmap_chmod(OOFS_FL_ARCHIVED, 0755), OOFS_FL_ARCHIVED);
}

int main(void)
{
    test_names();
    test_errors();
    test_dates();
    test_modes();
    printf("fmap: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
