/*
 *  Copyright (C) 2026  frank-deng
 */

/*
 * Minimal PPP protocol definitions for the built-in ISP server emulation.
 * Implemented from RFC 1661 (PPP), RFC 1662 (HDLC-like framing),
 * RFC 1332 (IPCP), RFC 1334 (PAP) and RFC 1994 (CHAP-MD5).
 */

#ifndef PPP_DEFS_H
#define PPP_DEFS_H

#include <cstdint>
#include <cstring>

static const uint16_t PPP_PROTO_IP    = 0x0021;
static const uint16_t PPP_PROTO_IPV6  = 0x0057;
static const uint16_t PPP_PROTO_IPCP  = 0x8021;
static const uint16_t PPP_PROTO_LCP   = 0xc021;
static const uint16_t PPP_PROTO_PAP   = 0xc023;
static const uint16_t PPP_PROTO_CHAP  = 0xc223;

/* Control Protocol codes (RFC 1661 / RFC 1332) */
static const uint8_t PPP_CONFREQ = 1;
static const uint8_t PPP_CONFACK = 2;
static const uint8_t PPP_CONFNAK = 3;
static const uint8_t PPP_CONFREJ = 4;
static const uint8_t PPP_TERMREQ = 5;
static const uint8_t PPP_TERMACK = 6;
static const uint8_t PPP_CODEREJ = 7;

/* LCP codes */
static const uint8_t PPP_PROTREJ = 8;
static const uint8_t PPP_ECHOREQ = 9;
static const uint8_t PPP_ECHOREP = 10;
static const uint8_t PPP_DISCREQ = 11;
static const uint8_t PPP_IDENT    = 12;
static const uint8_t PPP_TIMEREM  = 13;

/* LCP configuration options */
static const uint8_t LCP_CI_MRU        = 1;
static const uint8_t LCP_CI_ASYNCMAP   = 2;
static const uint8_t LCP_CI_AUTHTYPE   = 3;
static const uint8_t LCP_CI_QUALITY    = 4;
static const uint8_t LCP_CI_MAGICNUMBER= 5;
static const uint8_t LCP_CI_PCOMPRESSION = 7;
static const uint8_t LCP_CI_ACCOMPRESSION= 8;
static const uint8_t LCP_CI_FCSALTERN  = 9;
static const uint8_t LCP_CI_SDP        = 10;
static const uint8_t LCP_CI_NUMBERED   = 11;
static const uint8_t LCP_CI_CALLBACK   = 13;
static const uint8_t LCP_CI_MRRU       = 17;
static const uint8_t LCP_CI_SSNHF      = 18;
static const uint8_t LCP_CI_EPDISC     = 19;

/* IPCP configuration options */
static const uint8_t IPCP_CI_ADDRS       = 1;
static const uint8_t IPCP_CI_COMPRESSTYPE= 2;
static const uint8_t IPCP_CI_ADDR        = 3;
static const uint8_t IPCP_CI_MS_DNS1     = 129;
static const uint8_t IPCP_CI_MS_WINS1    = 130;
static const uint8_t IPCP_CI_MS_DNS2     = 131;
static const uint8_t IPCP_CI_MS_WINS2    = 132;

/* CHAP algorithm */
static const uint8_t CHAP_ALG_MD5 = 5;

/* PAP codes */
static const uint8_t PAP_AUTHREQ = 1;
static const uint8_t PAP_AUTHACK = 2;
static const uint8_t PAP_AUTHNAK = 3;

/* CHAP codes */
static const uint8_t CHAP_CHALLENGE = 1;
static const uint8_t CHAP_RESPONSE  = 2;
static const uint8_t CHAP_SUCCESS   = 3;
static const uint8_t CHAP_FAILURE   = 4;

static const int PPP_MIN_MRU = 128;
static const int PPP_DEF_MRU = 1500;
static const int PPP_MAX_FRAME = 1600; /* worst case un-escaped frame incl. 4 byte header */
static const uint32_t PPP_ACCM_DEFAULT = 0xffffffffu;
static const int PPP_CP_HEADERLEN = 4;

inline uint16_t ppp_get16(const uint8_t* p) {
	return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}
inline void ppp_put16(uint8_t* p, uint16_t v) {
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)(v & 0xff);
}
inline uint32_t ppp_get32(const uint8_t* p) {
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
inline void ppp_put32(uint8_t* p, uint32_t v) {
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)(v & 0xff);
}

#endif /* PPP_DEFS_H */
