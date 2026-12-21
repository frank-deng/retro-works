/*
 *  Copyright (C) 2026  frank-deng
 */



#include "ppp_hdlc.h"

static uint16_t ppp_fcstab[256];
static bool ppp_fcstab_ready = false;

void PppHdlcSender::InitTable(void)
{
	if (ppp_fcstab_ready) return;
	for (int b = 0; b < 256; b++) {
		uint16_t v = (uint16_t)b;
		for (int i = 0; i < 8; i++) {
			if (v & 1) v = (uint16_t)((v >> 1) ^ 0x8408);
			else v = (uint16_t)(v >> 1);
		}
		ppp_fcstab[b] = v;
	}
	ppp_fcstab_ready = true;
}

uint16_t PppHdlcSender::Fcs16(const uint8_t* data, size_t len, uint16_t fcs)
{
	InitTable();
	while (len--) {
		fcs = (uint16_t)((fcs >> 8) ^ ppp_fcstab[(fcs ^ *data++) & 0xff]);
	}
	return fcs;
}

void PppHdlcSender::EmitByte(uint8_t b, uint32_t accm, std::vector<uint8_t>& out)
{
	bool escape = false;
	if (b == 0x7e || b == 0x7d) escape = true;
	else if (b < 0x20 && ((accm >> b) & 1)) escape = true;
	if (escape) {
		out.push_back(0x7d);
		out.push_back((uint8_t)(b ^ 0x20));
	} else {
		out.push_back(b);
	}
}

void PppHdlcSender::Encode(const uint8_t* data, size_t len, uint32_t accm,
                           std::vector<uint8_t>& out)
{
	out.push_back(0x7e);
	uint16_t fcs = 0xffff;
	for (size_t i = 0; i < len; i++) {
		fcs = Fcs16(&data[i], 1, fcs);
		EmitByte(data[i], accm, out);
	}
	fcs ^= 0xffff;
	EmitByte((uint8_t)(fcs & 0xff), accm, out);
	EmitByte((uint8_t)(fcs >> 8), accm, out);
	out.push_back(0x7e);
}

PppHdlcReceiver::PppHdlcReceiver()
	: good_frames(0), bad_fcs_frames(0), aborted_frames(0), overrun_frames(0),
	  handler(NULL), ctx(NULL), accm(PPP_ACCM_DEFAULT), len(0),
	  in_frame(false), escaped(false)
{
}

void PppHdlcReceiver::Init(FrameHandler h, void* c)
{
	handler = h;
	ctx = c;
	Reset();
}

void PppHdlcReceiver::Reset()
{
	len = 0;
	in_frame = false;
	escaped = false;
}

void PppHdlcReceiver::Feed(uint8_t byte)
{
	if (byte == 0x7e) {
		if (in_frame && len > 0) {
			if (len <= 2) {
				/* frame too short to contain FCS plus payload */
				aborted_frames++;
			} else {
				uint16_t fcs = PppHdlcSender::Fcs16(buf, len);
				if (fcs == 0xf0b8) {
					good_frames++;
					if (handler) handler(ctx, buf, len - 2);
				} else {
					bad_fcs_frames++;
				}
			}
		}
		in_frame = true;
		len = 0;
		escaped = false;
		return;
	}
	if (!in_frame) return;
	if (byte == 0x7d) {
		escaped = true;
		return;
	}
	if (escaped) {
		byte ^= 0x20;
		escaped = false;
	}
	/*
	 * Note: We do not discard unescaped characters that are within the
	 * negotiated ACCM. Some DOS clients are sloppy about escaping but
	 * still send perfectly valid frames; refusing them would only break
	 * those clients. The only characters that absolutely must not appear
	 * raw are 0x7e and 0x7d which are handled above.
	 */
	(void)accm;
	if (len >= sizeof(buf)) {
		overrun_frames++;
		in_frame = false;
		len = 0;
		return;
	}
	buf[len++] = byte;
}

