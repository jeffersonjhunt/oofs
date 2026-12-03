/* date.c: FAT's packed date (spec/format.md, "Dates"). */
#include "oofs.h"

static uint8_t month_days(uint16_t year, uint8_t month)
{
    static const uint8_t days[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (month == 2 && (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0)))
        return 29;
    return days[month - 1];
}

static int tm_valid(const struct oofs_tm *tm)
{
    if (tm->year < 1980 || tm->year > 2107 || tm->month < 1 || tm->month > 12)
        return 0;
    if (tm->day < 1 || tm->day > month_days(tm->year, tm->month))
        return 0;
    return tm->hour <= 23 && tm->minute <= 59 && tm->second <= 59;
}

int oofs_date_pack(const struct oofs_tm *tm, uint32_t *date)
{
    if (!tm_valid(tm))
        return OOFS_ERANGE;
    *date = ((uint32_t)(tm->year - 1980) << 25) | ((uint32_t)tm->month << 21) | ((uint32_t)tm->day << 16)
          | ((uint32_t)tm->hour << 11) | ((uint32_t)tm->minute << 5) | (uint32_t)(tm->second >> 1);
    return OOFS_OK;
}

int oofs_date_unpack(uint32_t date, struct oofs_tm *tm)
{
    tm->year = (uint16_t)(1980 + (date >> 25));
    tm->month = (uint8_t)((date >> 21) & 15);
    tm->day = (uint8_t)((date >> 16) & 31);
    tm->hour = (uint8_t)((date >> 11) & 31);
    tm->minute = (uint8_t)((date >> 5) & 63);
    tm->second = (uint8_t)((date & 31) << 1);
    return tm_valid(tm) ? OOFS_OK : OOFS_ERANGE;
}

int oofs_date_valid(uint32_t date)
{
    struct oofs_tm tm;
    return oofs_date_unpack(date, &tm) == OOFS_OK;
}

uint32_t oofs_date_secs(uint32_t date)
{
    static const uint16_t before[12] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };
    struct oofs_tm tm;
    uint32_t y, days;

    if (oofs_date_unpack(date, &tm))
        return 0;
    y = tm.year - 1980u;
    days = 365 * y + (y + 3) / 4 - (tm.year > 2100) + before[tm.month - 1] + tm.day - 1u;
    if (tm.month > 2 && month_days(tm.year, 2) == 29)
        days++;
    return days * 86400UL + tm.hour * 3600UL + tm.minute * 60UL + tm.second;
}
