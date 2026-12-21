/*
 *  Copyright (C) 2026  frank-deng
 */

/*
 * Logging helpers for ppp-over-socket.
 */
#ifndef PPP_LOG_H
#define PPP_LOG_H

#include <cstdio>
#include <cstdint>
#include <cstdarg>

/* Set to 0 to silence informational messages (per-packet logs are controlled
 * separately by PppConfig::log). */
extern int ppp_log_enabled;

/* Destination of LOG_MSG output: stderr unless redirected by ppp_log_set_file. */
inline FILE*& ppp_log_output(void)
{
	static FILE* out = stderr;
	return out;
}

/* When nonzero, LOG_MSG output to stderr is suppressed (output to a log file
 * is unaffected). Set by -q/--quiet. */
inline int& ppp_log_quiet_stderr(void)
{
	static int quiet = 0;
	return quiet;
}

/* Redirect LOG_MSG output to 'path' (opened in append mode). Returns false on
 * failure, keeping the previous destination; errno is set by fopen. */
inline bool ppp_log_set_file(const char* path)
{
	if (!path || !*path) return false;
	FILE* f = fopen(path, "a");
	if (!f) return false;
	setvbuf(f, NULL, _IOLBF, 0);
	FILE* old = ppp_log_output();
	ppp_log_output() = f;
	if (old != stderr) fclose(old);
	return true;
}

inline void ppp_log_msg(const char* fmt, ...)
{
	if (!ppp_log_enabled) return;
	FILE* out = ppp_log_output();
	if (out == stderr && ppp_log_quiet_stderr()) return;
	va_list ap;
	va_start(ap, fmt);
	fputs("PPP: ", out);
	vfprintf(out, fmt, ap);
	fputc('\n', out);
	va_end(ap);
	fflush(out);
}

#define LOG_MSG(...) do { ppp_log_msg(__VA_ARGS__); } while (0)

#endif /* PPP_LOG_H */
