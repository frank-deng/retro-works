/*
 *  Copyright (C) 2026  frank-deng
 */

/*
 * PPP HDLC-like framing (RFC 1662): flag framing, byte stuffing, FCS-16.
 */

#ifndef PPP_HDLC_H
#define PPP_HDLC_H

#include <cstdint>
#include <cstddef>
#include <vector>

#include "ppp_defs.h"

class PppHdlcReceiver {
public:
	typedef void (*FrameHandler)(void* ctx, const uint8_t* frame, size_t len);

	PppHdlcReceiver();
	void Init(FrameHandler handler, void* ctx);
	void Reset();
	void SetAccm(uint32_t accm) { this->accm = accm; }
	/* Feed one received byte from the serial line. The frame handler is
	 * called synchronously when a complete frame with a valid FCS is
	 * received. The handler receives the frame *without* the FCS. */
	void Feed(uint8_t byte);

	uint32_t good_frames;
	uint32_t bad_fcs_frames;
	uint32_t aborted_frames;
	uint32_t overrun_frames;

private:
	FrameHandler handler;
	void* ctx;
	uint32_t accm;
	uint8_t buf[PPP_MAX_FRAME];
	size_t len;
	bool in_frame;
	bool escaped;
};

class PppHdlcSender {
public:
	static uint16_t Fcs16(const uint8_t* data, size_t len, uint16_t fcs = 0xffff);
	/* Append a complete PPP frame (flag, escaped payload + FCS, flag)
	 * to 'out'. */
	static void Encode(const uint8_t* data, size_t len, uint32_t accm,
	                   std::vector<uint8_t>& out);
private:
	static void InitTable(void);
	static void EmitByte(uint8_t b, uint32_t accm, std::vector<uint8_t>& out);
};

#endif /* PPP_HDLC_H */
