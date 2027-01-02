/*
 *  Copyright (C) 2026  frank-deng
 */

#include <cstring>

#include "terminal_login.h"
#include "ppp_log.h"

namespace {

const size_t kMaxLine = 64;	/* max username / password length */

} // namespace

TerminalLogin::TerminalLogin()
	: phase(PHASE_USERNAME), result(LOGIN_REJECTED), out_pos(0),
	  timeout_ms(0), attempts_left(0), pending_lf(false), pending_7e(false)
{
}

void TerminalLogin::Start(const TerminalLoginConfig& c,
                          const std::vector<PppUserEntry>& u)
{
	cfg = c;
	users = u;
	phase = PHASE_USERNAME;
	result = LOGIN_BUSY;
	line.clear();
	username.clear();
	out.clear();
	out_pos = 0;
	timeout_ms = cfg.timeout_ms;
	attempts_left = cfg.max_attempts > 0 ? cfg.max_attempts : 1;
	pending_lf = false;
	pending_7e = false;

	if (!cfg.banner.empty()) {
		Put("\r\n");
		Put(cfg.banner);
		Put("\r\n\r\n");
	}
	Put(cfg.login_prompt);
}

void TerminalLogin::Put(const std::string& s)
{
	out.insert(out.end(), s.begin(), s.end());
}

size_t TerminalLogin::TakeBytes(uint8_t* dst, size_t maxlen)
{
	size_t n = 0;
	while (n < maxlen && out_pos < out.size()) dst[n++] = out[out_pos++];
	if (out_pos >= out.size()) {
		out.clear();
		out_pos = 0;
	}
	return n;
}

TerminalLogin::Result TerminalLogin::FeedBytes(const uint8_t* data, size_t len,
                                               size_t* leftover_off)
{
	size_t i = 0;
	while (i < len && result == LOGIN_BUSY) {
		uint8_t b = data[i++];

		if (pending_lf) {
			pending_lf = false;
			if (b == '\n') continue;	/* second half of a CRLF */
		}
		if (pending_7e) {
			pending_7e = false;
			if (b == 0xff || b == 0x7e) {
				LOG_MSG("terminal login: PPP frame received before login");
				result = LOGIN_REJECTED;
				break;
			}
			/* the 0x7e was a literal '~' */
			if (line.size() < kMaxLine) {
				line.push_back('~');
				if (phase == PHASE_USERNAME) Put("~");
			}
			/* fall through and process b normally */
		}
		if (b == 0x7e && line.empty()) {
			/* Either the HDLC flag of a client that skipped the login, or a
			 * literal '~' typed as the first character: decide on the next
			 * byte. */
			pending_7e = true;
			continue;
		}
		if (b == '\r' || b == '\n') {
			if (b == '\r') pending_lf = true;
			Put("\r\n");
			LineDone();
			continue;
		}
		if (b == 0x08 || b == 0x7f) {
			if (!line.empty()) {
				line.erase(line.size() - 1);
				if (phase == PHASE_USERNAME) Put("\b \b");
			}
			continue;
		}
		if (b < 0x20 || b >= 0x7f) continue;	/* drop control / 8-bit bytes */
		if (line.size() >= kMaxLine) continue;
		line.push_back((char)b);
		if (phase == PHASE_USERNAME) Put(std::string(1, (char)b));
	}
	/* Swallow the LF of a CRLF that terminated the line which completed the
	 * login, so it does not get fed to the PPP stack as a stray byte. */
	if (result == LOGIN_OK && pending_lf && i < len && data[i] == '\n') i++;
	if (leftover_off) *leftover_off = i;
	return result;
}

void TerminalLogin::LineDone(void)
{
	if (phase == PHASE_USERNAME) {
		username = line;
		line.clear();
		if (username.empty()) {
			Put(cfg.login_prompt);
			return;
		}
		phase = PHASE_PASSWORD;
		Put(cfg.password_prompt);
		return;
	}

	/* Password line: no echo, just evaluate it. */
	bool ok = ppp_check_user(users, username, line);
	for (size_t i = 0; i < line.size(); i++) line[i] = 0;
	line.clear();

	if (ok) {
		result = LOGIN_OK;
		LOG_MSG("terminal login succeeded for user '%s'", username.c_str());
		if (!cfg.ok_msg.empty()) {
			Put(cfg.ok_msg);
			Put("\r\n");
		}
		return;
	}

	attempts_left--;
	LOG_MSG("terminal login failed for user '%s' (%d attempt(s) left)",
	        username.c_str(), attempts_left);
	username.clear();
	if (attempts_left <= 0) {
		Put("Login incorrect\r\n");
		result = LOGIN_REJECTED;
		return;
	}
	phase = PHASE_USERNAME;
	Put("Login incorrect\r\n\r\n");
	Put(cfg.login_prompt);
}

void TerminalLogin::Tick(uint32_t ms)
{
	if (result != LOGIN_BUSY || timeout_ms == 0) return;
	if (ms >= timeout_ms) {
		timeout_ms = 0;
		LOG_MSG("terminal login timed out");
		Put("\r\nLogin timed out\r\n");
		result = LOGIN_REJECTED;
	} else {
		timeout_ms -= ms;
	}
}
