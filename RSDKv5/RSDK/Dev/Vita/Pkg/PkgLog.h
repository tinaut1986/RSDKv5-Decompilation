#ifndef PKG_LOG_H
#define PKG_LOG_H

/* pkg.c's log: each program that uses it defines log_line (the game: its updater's log; the helper: its own file). */
#ifdef __cplusplus
extern "C" {
#endif
void log_line(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#ifdef __cplusplus
}
#endif

#endif
