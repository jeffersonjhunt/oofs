/* clock.c: the host's local time as liboofs's clock, or a fixed one (-T, or SOURCE_DATE_EPOCH). */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "oofs_host.h"

static void from_tm(const struct tm *lt, struct oofs_tm *tm)
{
    tm->year = (uint16_t)(lt->tm_year + 1900);
    tm->month = (uint8_t)(lt->tm_mon + 1);
    tm->day = (uint8_t)lt->tm_mday;
    tm->hour = (uint8_t)lt->tm_hour;
    tm->minute = (uint8_t)lt->tm_min;
    tm->second = (uint8_t)(lt->tm_sec > 59 ? 59 : lt->tm_sec);
}

int oofs_hostclock(void *user, struct oofs_tm *tm)
{
    struct oofs_hostclock *c = user;
    struct tm lt;
    time_t now;

    if (c && c->fixed) {
        *tm = c->tm;
        return OOFS_OK;
    }
    now = time(NULL);
    if (!localtime_r(&now, &lt))
        return OOFS_ERANGE;
    from_tm(&lt, tm);
    return OOFS_OK;
}

int oofs_hostclock_env(struct oofs_hostclock *c)
{
    const char *s = getenv("SOURCE_DATE_EPOCH"), *p;
    unsigned long long n = 0;
    struct oofs_tm t;
    struct tm ut;
    time_t secs;
    uint32_t date;

    if (c->fixed || !s)
        return 0;
    if (!*s)
        return -1;
    for (p = s; *p; p++) {
        if (*p < '0' || *p > '9' || n > 0xFFFFFFFFFFULL)    /* digits only; far past 2107 stops */
            return -1;
        n = n * 10 + (unsigned)(*p - '0');
    }
    secs = (time_t)n;
    if ((unsigned long long)secs != n || !gmtime_r(&secs, &ut))
        return -1;
    from_tm(&ut, &t);
    if (ut.tm_year + 1900 < 1980 || ut.tm_year + 1900 > 2107 || oofs_date_pack(&t, &date))
        return -1;
    c->tm = t;
    c->fixed = 1;
    return 0;
}

int oofs_hostclock_parse(struct oofs_hostclock *c, const char *s)
{
    unsigned y, mo, d, h, mi, se;
    uint32_t date;
    char end;

    if (sscanf(s, "%4u-%2u-%2uT%2u:%2u:%2u%c", &y, &mo, &d, &h, &mi, &se, &end) != 6)
        return -1;
    c->tm.year = (uint16_t)y;
    c->tm.month = (uint8_t)mo;
    c->tm.day = (uint8_t)d;
    c->tm.hour = (uint8_t)h;
    c->tm.minute = (uint8_t)mi;
    c->tm.second = (uint8_t)se;
    if (y > 2107 || mo > 12 || d > 31 || h > 23 || mi > 59 || se > 59 || oofs_date_pack(&c->tm, &date))
        return -1;
    c->fixed = 1;
    return 0;
}
