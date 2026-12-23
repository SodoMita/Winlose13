#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "format.h"
#include "i18n.h"

const char *fmt_month(int m)
{
    const char *const names[12] = {
        tr_c("month", "January"),   tr_c("month", "February"), tr_c("month", "March"),
        tr_c("month", "April"),     tr_c("month", "May"),      tr_c("month", "June"),
        tr_c("month", "July"),      tr_c("month", "August"),   tr_c("month", "September"),
        tr_c("month", "October"),   tr_c("month", "November"), tr_c("month", "December"),
    };
    return names[(unsigned)m % 12];
}

// i18n: the month inside a date, such as "23 December"
static const char *month_in_date(int m)
{
    const char *const names[12] = {
        tr_c("month in a date", "January"), tr_c("month in a date", "February"), tr_c("month in a date", "March"),
        tr_c("month in a date", "April"),   tr_c("month in a date", "May"),      tr_c("month in a date", "June"),
        tr_c("month in a date", "July"),    tr_c("month in a date", "August"),   tr_c("month in a date", "September"),
        tr_c("month in a date", "October"), tr_c("month in a date", "November"), tr_c("month in a date", "December"),
    };
    return names[(unsigned)m % 12];
}

static const char *month_short(int m)
{
    const char *const names[12] = {
        tr_c("short month", "Jan"), tr_c("short month", "Feb"), tr_c("short month", "Mar"),
        tr_c("short month", "Apr"), tr_c("short month", "May"), tr_c("short month", "Jun"),
        tr_c("short month", "Jul"), tr_c("short month", "Aug"), tr_c("short month", "Sep"),
        tr_c("short month", "Oct"), tr_c("short month", "Nov"), tr_c("short month", "Dec"),
    };
    return names[(unsigned)m % 12];
}

static const char *weekday(int d)
{
    const char *const names[7] = {
        tr_c("weekday", "Sunday"),   tr_c("weekday", "Monday"), tr_c("weekday", "Tuesday"),
        tr_c("weekday", "Wednesday"), tr_c("weekday", "Thursday"), tr_c("weekday", "Friday"),
        tr_c("weekday", "Saturday"),
    };
    return names[(unsigned)d % 7];
}

const char *fmt_weekday_short(int d)
{
    const char *const names[7] = {
        tr_c("short weekday", "Su"), tr_c("short weekday", "Mo"), tr_c("short weekday", "Tu"),
        tr_c("short weekday", "We"), tr_c("short weekday", "Th"), tr_c("short weekday", "Fr"),
        tr_c("short weekday", "Sa"),
    };
    return names[(unsigned)d % 7];
}

void fmt_date(char *out, size_t n, const char *pattern, const struct tm *tm)
{
    // Put the names in the pattern, and let strftime do the rest.
    char full[512];
    size_t j = 0;
    for (const char *p = pattern; *p && j + 2 < sizeof full;) {
        if (*p != '%') {
            full[j++] = *p++;
            continue;
        }
        const char *start = p++;
        while (*p && strchr("-_0^#", *p)) p++;
        while (*p >= '0' && *p <= '9') p++;
        if (*p == 'E' || *p == 'O') p++;
        const char *name = NULL;
        switch (*p) {
        case 'A': name = weekday(tm->tm_wday); break;
        case 'a': name = fmt_weekday_short(tm->tm_wday); break;
        case 'B': name = month_in_date(tm->tm_mon); break;
        case 'b':
        case 'h': name = month_short(tm->tm_mon); break;
        case 'p': name = tm->tm_hour < 12 ? tr_c("time of day", "AM") : tr_c("time of day", "PM"); break;
        }
        if (*p) p++;
        if (!name) {
            for (const char *q = start; q < p && j + 1 < sizeof full; q++) full[j++] = *q;
            continue;
        }
        for (; *name && j + 2 < sizeof full; name++) {
            if (*name == '%') full[j++] = '%';
            full[j++] = *name;
        }
    }
    full[j] = 0;
    if (!strftime(out, n, full, tm) && n) out[0] = 0;
}

void fmt_time(char *out, size_t n, const struct tm *tm, bool clock24, bool seconds)
{
    const char *pattern = clock24 ? (seconds ? "%H:%M:%S" : "%H:%M")
                          // i18n: 12-hour clock; %p is AM or PM
                          : seconds ? tr_c("time", "%I:%M:%S %p") : tr_c("time", "%I:%M %p");
    fmt_date(out, n, pattern, tm);
}

void fmt_number(char *out, size_t n, int decimals, double v)
{
    snprintf(out, n, "%.*f", decimals, v);
    char *dot = strchr(out, '.');
    // i18n: the decimal separator, such as "," in Russian
    const char *sep = tr_c("decimal separator", ".");
    if (dot && sep[0] && !sep[1]) *dot = sep[0];
}

void fmt_size(long long bytes, char *out, size_t n)
{
    const char *const units[] = { tr_c("size", "B"), tr_c("size", "KB"), tr_c("size", "MB"), tr_c("size", "GB"),
                                  tr_c("size", "TB") };
    double v = (double)bytes;
    int i = 0;
    while (v >= 1024 && i < 4) v /= 1024, i++;
    char number[32];
    fmt_number(number, sizeof number, i && v < 10 ? 1 : 0, v);
    snprintf(out, n, "%s %s", number, units[i]);
}
