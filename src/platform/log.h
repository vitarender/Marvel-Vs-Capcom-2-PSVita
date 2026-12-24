#ifndef LOG_H
#define LOG_H

#include <stdarg.h>

#define DATA_DIR "ux0:data/mvc2"

void log_init(void);
/* The file is written by a thread of its own, within 200 ms of a line;
 * log_sync writes what is pending and every line after it at once (a crash's
 * report, a fatal error before the process ends). */
void log_sync(void);
void tlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void tlogv(const char *fmt, va_list ap);
/* Raw text from the game's stdout/stderr (no newline added). */
void tlog_raw(const char *text, int len);

#endif
