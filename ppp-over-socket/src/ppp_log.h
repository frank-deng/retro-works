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

inline void ppp_log_msg(const char* fmt, ...)
{
	if (!ppp_log_enabled) return;
	va_list ap;
	va_start(ap, fmt);
	fprintf(stderr, "PPP: ");
	vfprintf(stderr, fmt, ap);
	fprintf(stderr, "\n");
	va_end(ap);
}

#define LOG_MSG(...) do { ppp_log_msg(__VA_ARGS__); } while (0)

#endif /* PPP_LOG_H */
