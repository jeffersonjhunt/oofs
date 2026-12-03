/* clock.c: the host's local time as liboofs's clock. */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <time.h>
#include "oofs_host.h"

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
    tm->year = (uint16_t)(lt.tm_year + 1900);
    tm->month = (uint8_t)(lt.tm_mon + 1);
    tm->day = (uint8_t)lt.tm_mday;
    tm->hour = (uint8_t)lt.tm_hour;
    tm->minute = (uint8_t)lt.tm_min;
    tm->second = (uint8_t)(lt.tm_sec > 59 ? 59 : lt.tm_sec);
    return OOFS_OK;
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
