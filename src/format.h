// Dates, times, numbers and sizes as the UI language writes them.
#ifndef WINLOSE_FORMAT_H
#define WINLOSE_FORMAT_H

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

// strftime with translated weekday and month names and AM/PM. %B and %b give
// the month as dates write it ("23 декабря").
void fmt_date(char *out, size_t n, const char *pattern, const struct tm *tm);
// The clock, "14:05", or "2:05 PM" when `clock24` is off.
void fmt_time(char *out, size_t n, const struct tm *tm, bool clock24, bool seconds);

const char *fmt_month(int month);        // 0..11, as a calendar heading: "Декабрь"
const char *fmt_weekday_short(int wday); // 0 is Sunday: "Su", "Вс"

// v with `decimals` digits after the language's decimal separator.
void fmt_number(char *out, size_t n, int decimals, double v);
void fmt_size(long long bytes, char *out, size_t n); // "1.5 MB", "1,5 МБ"

#endif
