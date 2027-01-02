/*
 *  Copyright (C) 2026  frank-deng
 */

// Host-side unit test for the PPP protocol stack.
#include "ppp_server.h"
#include "ppp_hdlc.h"
#include "ppp_lcp.h"
#include "ppp_ipcp.h"
#include "ppp_auth.h"
#include "port_remap.h"
#include "terminal_login.h"
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>
#include <vector>
#include "ppp_log.h"

int ppp_log_enabled = 0;

struct SFrame { uint16_t proto; std::vector<uint8_t> payload; };
static std::deque<SFrame> cq;           // frames received by the simulated client
static PppLcp* g_lcp = nullptr;
static PppIpcp* g_ipcp = nullptr;
static PppAuth* g_auth = nullptr;
static bool g_lcp_up = false, g_ipcp_up = false, g_auth_done = false, g_auth_ok = false;

static void client_frame(void* ctx, const uint8_t* frame, size_t len)
{
    (void)ctx;
    if (len < 4) return;
    SFrame f;
    f.proto = ppp_get16(frame + 2);
    f.payload.assign(frame + 4, frame + len);
    cq.push_back(f);
}

static PppHdlcReceiver crecv;

static void ServerSend(uint16_t proto, const uint8_t* data, int len)
{
    uint8_t frame[1600];
    frame[0] = 0xff; frame[1] = 0x03; ppp_put16(frame + 2, proto);
    memcpy(frame + 4, data, len);
    std::vector<uint8_t> wire;
    PppHdlcSender::Encode(frame, len + 4, 0xffffffff, wire);
    for (size_t i = 0; i < wire.size(); i++) crecv.Feed(wire[i]);
}

/* fake PppServer methods: the protocol layers only call out through these */
void PppServer::SendPacket(uint16_t proto, const uint8_t* data, int len) { ServerSend(proto, data, len); }
void PppServer::OnLcpUp(void) { g_lcp_up = true; }
void PppServer::OnLcpDown(void) {}
void PppServer::OnLcpFinished(void) {}
void PppServer::OnEchoFailure(void) {}
void PppServer::OnIpcpUp(void) { g_ipcp_up = true; }
void PppServer::OnIpcpDown(void) {}
void PppServer::OnIpcpFinished(void) {}
void PppServer::OnAuthResult(bool ok) { g_auth_done = true; g_auth_ok = ok; }
void PppServer::OnSlirpIPv4(const uint8_t*, int) {}
void PppServer::OnFrame(const uint8_t*, size_t) {}
void PppServer::CloseLink(const char*) {}

static PppHdlcReceiver srecv;
static void server_frame(void* ctx, const uint8_t* frame, size_t len)
{
    (void)ctx;
    if (len < 4) return;
    uint16_t proto = ppp_get16(frame + 2);
    const uint8_t* p = frame + 4; int plen = (int)len - 4;
    if (proto == PPP_PROTO_LCP && g_lcp) g_lcp->Input(p, plen);
    else if (proto == PPP_PROTO_CHAP && g_auth) g_auth->ChapInput(p, plen);
    else if (proto == PPP_PROTO_PAP && g_auth) g_auth->PapInput(p, plen);
    else if (proto == PPP_PROTO_IPCP && g_ipcp) g_ipcp->Input(p, plen);
}

static void ClientSend(uint16_t proto, const uint8_t* payload, int len)
{
    uint8_t frame[1600];
    frame[0] = 0xff; frame[1] = 0x03; ppp_put16(frame + 2, proto);
    memcpy(frame + 4, payload, len);
    std::vector<uint8_t> wire;
    PppHdlcSender::Encode(frame, len + 4, 0xffffffff, wire);
    for (size_t i = 0; i < wire.size(); i++) srecv.Feed(wire[i]);
}

static SFrame Pop(uint16_t expect_proto, uint8_t expect_code)
{
    if (cq.empty()) { printf("FAIL: no frame (expected proto %04x code %d)\n", expect_proto, expect_code); exit(1); }
    SFrame f = cq.front(); cq.pop_front();
    if (f.proto != expect_proto || f.payload.size() < 4 || f.payload[0] != expect_code) {
        printf("FAIL: unexpected frame proto=%04x code=%d len=%d (expected %04x code %d)\n",
               f.proto, f.payload.size() ? f.payload[0] : -1, (int)f.payload.size(), expect_proto, expect_code);
        printf("payload:"); for (auto b : f.payload) printf(" %02x", b); printf("\n");
        while (!cq.empty()) { SFrame g = cq.front(); cq.pop_front(); printf("queued proto=%04x code=%d len=%d\n", g.proto, g.payload.size()?g.payload[0]:-1, (int)g.payload.size()); }
        exit(1);
    }
    return f;
}

static void auth_send(void*, uint16_t proto, const uint8_t* d, int len) { ServerSend(proto, d, len); }
static void auth_result(void*, bool ok) { g_auth_done = true; g_auth_ok = ok; }

static void test_hdlc()
{
    uint8_t data[10] = { 0xff, 0x03, 0xc0, 0x21, 0x7e, 0x7d, 0x00, 0x11, 0x13, 0x22 };
    std::vector<uint8_t> wire;
    PppHdlcSender::Encode(data, sizeof(data), 0xffffffff, wire);
    static int got = 0; static uint8_t out[64]; static size_t outlen = 0;
    struct H {
        static void cb(void* ctx, const uint8_t* f, size_t l) { got++; memcpy(out, f, l); outlen = l; }
    };
    PppHdlcReceiver r; r.Init(H::cb, nullptr);
    for (auto b : wire) r.Feed(b);
    if (got != 1 || outlen != sizeof(data) || memcmp(out, data, sizeof(data)) != 0) {
        printf("FAIL hdlc roundtrip\n"); exit(1);
    }
    /* corrupt a byte in the middle and expect bad FCS */
    got = 0;
    PppHdlcReceiver r2; r2.Init(H::cb, nullptr);
    wire[5] ^= 0x01;
    for (auto b : wire) r2.Feed(b);
    if (got != 0 || r2.bad_fcs_frames != 1) { printf("FAIL hdlc bad fcs (%d,%u)\n", got, r2.bad_fcs_frames); exit(1); }
    printf("PASS hdlc\n");
}

static void send_client_lcp_confreq(bool include_unknown, uint16_t auth_opt)
{
    uint8_t p[200]; int n = 0;
    p[n++] = PPP_CONFREQ; p[n++] = 0x55; n = 4;
    int o = 4;
    p[o++] = LCP_CI_MRU; p[o++] = 4; ppp_put16(p + o, 1500); o += 2;
    p[o++] = LCP_CI_ASYNCMAP; p[o++] = 6; ppp_put32(p + o, 0xffffffff); o += 4;
    if (auth_opt == PPP_PROTO_CHAP) {
        p[o++] = LCP_CI_AUTHTYPE; p[o++] = 5; ppp_put16(p + o, PPP_PROTO_CHAP); o += 2; p[o++] = 5;
    } else if (auth_opt == PPP_PROTO_PAP) {
        p[o++] = LCP_CI_AUTHTYPE; p[o++] = 4; ppp_put16(p + o, PPP_PROTO_PAP); o += 2;
    }
    p[o++] = LCP_CI_MAGICNUMBER; p[o++] = 6; ppp_put32(p + o, 0x12345678); o += 4;
    if (include_unknown) {
        p[o++] = LCP_CI_PCOMPRESSION; p[o++] = 2;
    }
    ppp_put16(p + 2, (uint16_t)o);
    ClientSend(PPP_PROTO_LCP, p, o);
}

static void bring_lcp_up(PppLcp& lcp, bool& rejected_pfc, uint16_t* srv_auth_opt = nullptr)
{
    g_lcp = &lcp;
    ppp_fsm_lowerup(&lcp.fsm);
    ppp_fsm_open(&lcp.fsm);
    SFrame f = Pop(PPP_PROTO_LCP, PPP_CONFREQ);      // server's ConfReq
    std::vector<uint8_t> sreq = f.payload;
    uint16_t srv_auth = 0;
    for (size_t i = 4; i + 2 <= sreq.size(); ) {
        uint8_t t = sreq[i], l = sreq[i + 1];
        if (l < 2 || i + l > sreq.size()) break;
        if (t == LCP_CI_AUTHTYPE && l >= 4) srv_auth = ppp_get16(&sreq[i + 2]);
        i += l;
    }
    if (srv_auth_opt) *srv_auth_opt = srv_auth;
    send_client_lcp_confreq(true, PPP_PROTO_CHAP);    // includes PFC to be rejected
    SFrame rej = Pop(PPP_PROTO_LCP, PPP_CONFREJ);     // server rejects PFC
    rejected_pfc = (rej.payload.size() == 6 && rej.payload[4] == LCP_CI_PCOMPRESSION);
    uint16_t auth_opt = PPP_PROTO_CHAP;
    for (int attempt = 0; attempt < 2; attempt++) {
        send_client_lcp_confreq(false, auth_opt);
        if (cq.empty()) { printf("FAIL: no response to client ConfReq\n"); exit(1); }
        SFrame r = cq.front();
        if (r.proto == PPP_PROTO_LCP && r.payload[0] == PPP_CONFACK) { cq.pop_front(); break; }
        if (r.proto == PPP_PROTO_LCP && r.payload[0] == PPP_CONFNAK) {
            cq.pop_front();
            auth_opt = PPP_PROTO_PAP;
            continue;
        }
        printf("FAIL: unexpected reply code=%d to client ConfReq\n", r.payload[0]);
        exit(1);
    }
    std::vector<uint8_t> ack = sreq;
    ack[0] = PPP_CONFACK;
    ClientSend(PPP_PROTO_LCP, ack.data(), (int)ack.size());
    if (lcp.fsm.state != PPP_FSM_OPENED || !g_lcp_up) { printf("FAIL lcp up (state %d)\n", lcp.fsm.state); exit(1); }
    /* An opened layer must not keep retransmitting Configure-Request */
    ppp_fsm_tick(&lcp.fsm, 5000);
    if (!cq.empty()) { printf("FAIL lcp retransmits after opened\n"); exit(1); }
}

static void run_auth_and_ipcp(PppServer* fake, PppLcp& lcp, PppIpcp& ipcp, PppAuth& auth, PppAuthConfig& acfg, uint32_t guest_ip)
{
    g_ipcp = &ipcp; g_auth = &auth;
    /* Addresses are passed in network byte order (struct in_addr.s_addr) */
    uint32_t gw = 0, dns = 0;
    { uint8_t b[4] = {10,0,2,2}; memcpy(&gw, b, 4); }
    { uint8_t b[4] = {10,0,2,3}; memcpy(&dns, b, 4); }
    (void)lcp;
    ipcp.Init(fake, gw, guest_ip, dns);
    ppp_fsm_lowerup(&ipcp.fsm);
    ppp_fsm_open(&ipcp.fsm);
    SFrame sreq = Pop(PPP_PROTO_IPCP, PPP_CONFREQ);
    /* server ConfReq must carry the gateway address in wire (big endian) order */
    if (sreq.payload.size() < 10 || sreq.payload[4] != IPCP_CI_ADDR || sreq.payload[5] != 6 ||
        sreq.payload[6] != 10 || sreq.payload[7] != 0 || sreq.payload[8] != 2 || sreq.payload[9] != 2) {
        printf("FAIL ipcp server addr option byte order\n"); exit(1);
    }
    // client requests address 0.0.0.0
    uint8_t req[64]; int o = 0;
    req[o++] = PPP_CONFREQ; req[o++] = 0x77; o = 4; /* skip length field */
    req[o++] = IPCP_CI_ADDR; req[o++] = 6; ppp_put32(req + o, 0); o += 4;
    ppp_put16(req + 2, (uint16_t)o);
    ClientSend(PPP_PROTO_IPCP, req, o);
    SFrame nak = Pop(PPP_PROTO_IPCP, PPP_CONFNAK);
    uint32_t assigned = (nak.payload.size() >= 10 && nak.payload[4] == IPCP_CI_ADDR) ? ppp_get32(&nak.payload[6]) : 0;
    /* 10.0.2.15 as it appears on the wire (big endian) */
    if (assigned != 0x0a00020fu) { printf("FAIL ipcp nak addr 0x%08x\n", assigned); exit(1); }
    // retry with assigned address
    o = 0; req[o++] = PPP_CONFREQ; req[o++] = 0x78; o = 4;
    req[o++] = IPCP_CI_ADDR; req[o++] = 6; ppp_put32(req + o, assigned); o += 4;
    ppp_put16(req + 2, (uint16_t)o);
    ClientSend(PPP_PROTO_IPCP, req, o);
    Pop(PPP_PROTO_IPCP, PPP_CONFACK);
    // ack server ConfReq
    std::vector<uint8_t> ack = sreq.payload;
    ack[0] = PPP_CONFACK;
    ClientSend(PPP_PROTO_IPCP, ack.data(), (int)ack.size());
    if (ipcp.fsm.state != PPP_FSM_OPENED || !g_ipcp_up) { printf("FAIL ipcp up (state %d)\n", ipcp.fsm.state); exit(1); }
    /* An opened layer must not keep retransmitting Configure-Request */
    ppp_fsm_tick(&ipcp.fsm, 5000);
    if (!cq.empty()) { printf("FAIL ipcp retransmits after opened\n"); exit(1); }
    printf("PASS ipcp address assignment\n");
    (void)acfg; (void)guest_ip; (void)gw; (void)dns;
}

static void test_chap(bool good_password)
{
    PppLcp lcp; PppIpcp ipcp; PppAuth auth; PppAuthConfig acfg;
    char dummy[sizeof(PppServer)];
    PppServer* fake = (PppServer*)dummy; memset(dummy, 0, sizeof(dummy));
    acfg.allow_pap = true; acfg.allow_chap = true; acfg.require_auth = true;
    PppUserEntry u; u.name = "alice"; u.password = "secret"; acfg.users.push_back(u);
    acfg.server_name = "test-isp";
    lcp.Init(fake, true, true, true);
    g_auth = &auth; g_lcp = &lcp;
    auth.SetConfig(&acfg); auth.SetSender(nullptr, auth_send); auth.SetResultCallback(nullptr, auth_result);
    g_lcp_up = g_ipcp_up = g_auth_done = g_auth_ok = false;
    bool rejected_pfc = false;
    bring_lcp_up(lcp, rejected_pfc);
    if (!rejected_pfc) { printf("FAIL lcp did not reject PFC\n"); exit(1); }
    if (lcp.peer_auth_proto != PPP_PROTO_CHAP) { printf("FAIL expected CHAP negotiated, got %04x\n", lcp.peer_auth_proto); exit(1); }
    auth.Reset(); auth.ChapStart();
    SFrame chal = Pop(PPP_PROTO_CHAP, CHAP_CHALLENGE);
    uint8_t cid = chal.payload[1];
    uint8_t clen = chal.payload[4];
    const uint8_t* ch = &chal.payload[5];
    uint8_t resp[600]; int n = 0;
    resp[n++] = CHAP_RESPONSE; resp[n++] = cid; n = 4; /* skip length field */
    resp[n++] = 16;
    uint8_t msg[300]; int m = 0;
    msg[m++] = cid;
    const char* pw = good_password ? "secret" : "wrong";
    memcpy(msg + m, pw, strlen(pw)); m += (int)strlen(pw);
    memcpy(msg + m, ch, clen); m += clen;
    uint8_t dig[16]; ppp_md5_buffer(msg, m, dig);
    memcpy(resp + n, dig, 16); n += 16;
    memcpy(resp + n, "alice", 5); n += 5;
    ppp_put16(resp + 2, (uint16_t)n);
    ClientSend(PPP_PROTO_CHAP, resp, n);
    if (good_password) {
        Pop(PPP_PROTO_CHAP, CHAP_SUCCESS);
        if (!g_auth_done || !g_auth_ok) { printf("FAIL chap auth result\n"); exit(1); }
        uint32_t gip = 0; { uint8_t b[4] = {10,0,2,15}; memcpy(&gip, b, 4); }
        run_auth_and_ipcp(fake, lcp, ipcp, auth, acfg, gip);
        printf("PASS chap-md5 good password + ipcp\n");
    } else {
        Pop(PPP_PROTO_CHAP, CHAP_FAILURE);
        if (!g_auth_done || g_auth_ok) { printf("FAIL chap should fail\n"); exit(1); }
        printf("PASS chap-md5 bad password rejected\n");
    }
}

static void test_pap_preferred()
{
    PppLcp lcp; PppIpcp ipcp; PppAuth auth; PppAuthConfig acfg;
    char dummy[sizeof(PppServer)];
    PppServer* fake = (PppServer*)dummy; memset(dummy, 0, sizeof(dummy));
    acfg.allow_pap = true; acfg.allow_chap = true; acfg.require_auth = true;
    acfg.server_name = "test-isp";
    (void)ipcp; (void)auth; (void)acfg;
    lcp.Init(fake, true, true, true, true);   /* both allowed, PAP preferred */
    g_lcp = &lcp;
    g_lcp_up = g_ipcp_up = g_auth_done = g_auth_ok = false;
    bool rejected_pfc = false;
    uint16_t srv_auth = 0;
    bring_lcp_up(lcp, rejected_pfc, &srv_auth);
    if (srv_auth != PPP_PROTO_PAP) {
        printf("FAIL expected server to propose PAP first, got %04x\n", srv_auth); exit(1);
    }
    if (lcp.peer_auth_proto != PPP_PROTO_PAP) {
        printf("FAIL expected PAP negotiated, got %04x\n", lcp.peer_auth_proto); exit(1);
    }
    printf("PASS pap preferred when configured (preferred over chap)\n");
}

static void test_pap(bool good_password)
{
    PppLcp lcp; PppIpcp ipcp; PppAuth auth; PppAuthConfig acfg;
    char dummy[sizeof(PppServer)];
    PppServer* fake = (PppServer*)dummy; memset(dummy, 0, sizeof(dummy));
    acfg.allow_pap = true; acfg.allow_chap = false; acfg.require_auth = true;
    PppUserEntry u; u.name = "bob"; u.password = "pass123"; acfg.users.push_back(u);
    acfg.server_name = "test-isp";
    lcp.Init(fake, true, false, true);
    g_auth = &auth; g_lcp = &lcp;
    auth.SetConfig(&acfg); auth.SetSender(nullptr, auth_send); auth.SetResultCallback(nullptr, auth_result);
    g_lcp_up = g_ipcp_up = g_auth_done = g_auth_ok = false;
    bool rejected_pfc = false;
    bring_lcp_up(lcp, rejected_pfc);
    if (lcp.peer_auth_proto != PPP_PROTO_PAP) { printf("FAIL expected PAP negotiated, got %04x\n", lcp.peer_auth_proto); exit(1); }
    auth.Reset(); auth.PapStart();
    const char* user = "bob";
    const char* pass = good_password ? "pass123" : "nope";
    uint8_t pkt[128]; int n = 0;
    pkt[n++] = PAP_AUTHREQ; pkt[n++] = 0x42; n = 4; /* skip length field */
    pkt[n++] = (uint8_t)strlen(user); memcpy(pkt + n, user, strlen(user)); n += (int)strlen(user);
    pkt[n++] = (uint8_t)strlen(pass); memcpy(pkt + n, pass, strlen(pass)); n += (int)strlen(pass);
    ppp_put16(pkt + 2, (uint16_t)n);
    ClientSend(PPP_PROTO_PAP, pkt, n);
    if (good_password) {
        Pop(PPP_PROTO_PAP, PAP_AUTHACK);
        if (!g_auth_done || !g_auth_ok) { printf("FAIL pap auth result\n"); exit(1); }
        uint32_t gip = 0; { uint8_t b[4] = {10,0,2,15}; memcpy(&gip, b, 4); }
        run_auth_and_ipcp(fake, lcp, ipcp, auth, acfg, gip);
        printf("PASS pap good password + ipcp\n");
    } else {
        Pop(PPP_PROTO_PAP, PAP_AUTHNAK);
        if (!g_auth_done || g_auth_ok) { printf("FAIL pap should fail\n"); exit(1); }
        printf("PASS pap bad password rejected\n");
    }
}

/* ---- port remap tests ---- */
static uint16_t test_checksum16(const uint8_t* data, size_t len)
{
    uint32_t sum = 0;
    size_t i = 0;
    for (; i + 1 < len; i += 2)
        sum += ((uint32_t)data[i] << 8) | data[i + 1];
    if (i < len)
        sum += (uint32_t)data[i] << 8;
    while (sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    return (uint16_t)~sum;
}

static uint16_t test_l4_checksum(uint32_t src, uint32_t dst, uint8_t proto, const uint8_t* l4, size_t len)
{
    uint32_t sum = ((src >> 16) & 0xffff) + (src & 0xffff) +
                   ((dst >> 16) & 0xffff) + (dst & 0xffff) + proto + (uint32_t)len;
    size_t i = 0;
    for (; i + 1 < len; i += 2)
        sum += ((uint32_t)l4[i] << 8) | l4[i + 1];
    if (i < len)
        sum += (uint32_t)l4[i] << 8;
    while (sum >> 16)
        sum = (sum & 0xffff) + (sum >> 16);
    return (uint16_t)~sum;
}

static std::vector<uint8_t> build_ipv4(uint32_t src, uint32_t dst, uint8_t proto,
                                        const uint8_t* l4, size_t l4len, uint16_t frag_offset = 0)
{
    std::vector<uint8_t> p(20 + l4len, 0);
    p[0] = 0x45;
    ppp_put16(&p[2], (uint16_t)p.size());
    ppp_put16(&p[4], 0x4242);
    ppp_put16(&p[6], frag_offset);
    p[8] = 64;
    p[9] = proto;
    ppp_put32(&p[12], src);
    ppp_put32(&p[16], dst);
    ppp_put16(&p[10], test_checksum16(&p[0], 20));
    memcpy(&p[20], l4, l4len);
    return p;
}

static std::vector<uint8_t> build_udp(uint32_t src, uint32_t dst, uint16_t sport, uint16_t dport,
                                       const char* payload = "", bool with_checksum = true,
                                       uint16_t frag_offset = 0)
{
    size_t plen = strlen(payload);
    std::vector<uint8_t> l4(8 + plen, 0);
    ppp_put16(&l4[0], sport);
    ppp_put16(&l4[2], dport);
    ppp_put16(&l4[4], (uint16_t)(8 + plen));
    memcpy(&l4[8], payload, plen);
    if (with_checksum) {
        uint16_t c = test_l4_checksum(src, dst, 17, l4.data(), l4.size());
        if (c == 0) c = 0xffff;
        ppp_put16(&l4[6], c);
    }
    return build_ipv4(src, dst, 17, l4.data(), l4.size(), frag_offset);
}

static std::vector<uint8_t> build_tcp(uint32_t src, uint32_t dst, uint16_t sport, uint16_t dport)
{
    std::vector<uint8_t> l4(20, 0);
    ppp_put16(&l4[0], sport);
    ppp_put16(&l4[2], dport);
    l4[12] = 0x50;
    l4[13] = 0x02;
    ppp_put16(&l4[14], 65535);
    uint16_t c = test_l4_checksum(src, dst, 6, l4.data(), l4.size());
    if (c == 0) c = 0xffff;
    ppp_put16(&l4[16], c);
    return build_ipv4(src, dst, 6, l4.data(), l4.size());
}

static uint64_t g_fake_now = 1000000000000ULL;
static uint64_t FakeRemapNow() { return g_fake_now; }

static void test_port_remap()
{
    const uint32_t guest = 0x0a00020fu; /* 10.0.2.15 */
    const uint32_t host  = 0x0a000202u; /* 10.0.2.2 */
    const uint32_t dns   = 0x0a000203u; /* 10.0.2.3 */

    PortRemapper r;
    r.AddRules(6, "80:8080 8000-8010:9000-9010 10.0.2.2:82:8383 10.0.2.0/24:82:8282", "TCP");
    r.AddRules(17, "53:5353", "UDP");
    if (r.Empty()) { printf("FAIL remap: rules empty\n"); exit(1); }

    std::vector<uint8_t> out;

    /* UDP outbound: 53 -> 5353, checksum still valid */
    std::vector<uint8_t> p = build_udp(guest, dns, 4000, 53, "hi");
    if (!r.RemapOutbound(p.data(), p.size(), out)) { printf("FAIL remap: udp outbound miss\n"); exit(1); }
    if (ppp_get16(&out[22]) != 5353) { printf("FAIL remap: udp dport %u\n", ppp_get16(&out[22])); exit(1); }
    if (ppp_get16(&out[20]) != 4000) { printf("FAIL remap: udp sport changed\n"); exit(1); }
    if (test_l4_checksum(guest, dns, 17, &out[20], out.size() - 20) != 0) {
        printf("FAIL remap: udp checksum\n"); exit(1);
    }

    /* UDP inbound reply: source port rewritten back to 53 */
    std::vector<uint8_t> rep = build_udp(dns, guest, 5353, 4000, "ok");
    if (!r.RemapInbound(rep.data(), rep.size(), out)) { printf("FAIL remap: udp inbound miss\n"); exit(1); }
    if (ppp_get16(&out[20]) != 53) { printf("FAIL remap: udp reply sport %u\n", ppp_get16(&out[20])); exit(1); }
    if (ppp_get16(&out[22]) != 4000) { printf("FAIL remap: udp reply dport changed\n"); exit(1); }
    if (test_l4_checksum(dns, guest, 17, &out[20], out.size() - 20) != 0) {
        printf("FAIL remap: udp reply checksum\n"); exit(1);
    }

    /* UDP with checksum 0 stays 0 */
    std::vector<uint8_t> z = build_udp(guest, dns, 4001, 53, "z", false);
    if (!r.RemapOutbound(z.data(), z.size(), out)) { printf("FAIL remap: udp zero checksum miss\n"); exit(1); }
    if (ppp_get16(&out[22]) != 5353) { printf("FAIL remap: udp zero checksum dport\n"); exit(1); }
    if (ppp_get16(&out[26]) != 0) { printf("FAIL remap: udp zero checksum overwritten\n"); exit(1); }

    /* TCP outbound 80 -> 8080 */
    std::vector<uint8_t> t = build_tcp(guest, host, 12345, 80);
    if (!r.RemapOutbound(t.data(), t.size(), out)) { printf("FAIL remap: tcp miss\n"); exit(1); }
    if (ppp_get16(&out[22]) != 8080) { printf("FAIL remap: tcp dport %u\n", ppp_get16(&out[22])); exit(1); }
    if (test_l4_checksum(guest, host, 6, &out[20], out.size() - 20) != 0) {
        printf("FAIL remap: tcp checksum\n"); exit(1);
    }

    /* longest prefix wins: 10.0.2.2:82 -> 8383 (/32), 10.0.2.3:82 -> 8282 (/24) */
    std::vector<uint8_t> t32 = build_tcp(guest, host, 1111, 82);
    if (!r.RemapOutbound(t32.data(), t32.size(), out) || ppp_get16(&out[22]) != 8383) {
        printf("FAIL remap: /32 rule priority\n"); exit(1);
    }
    std::vector<uint8_t> t24 = build_tcp(guest, dns, 1112, 82);
    if (!r.RemapOutbound(t24.data(), t24.size(), out) || ppp_get16(&out[22]) != 8282) {
        printf("FAIL remap: /24 rule\n"); exit(1);
    }

    /* port range 8005 -> 9005 */
    std::vector<uint8_t> tr = build_tcp(guest, host, 5555, 8005);
    if (!r.RemapOutbound(tr.data(), tr.size(), out) || ppp_get16(&out[22]) != 9005) {
        printf("FAIL remap: range mapping\n"); exit(1);
    }

    /* passthrough: unmatched port, ICMP, non-first fragment, IPv6 */
    std::vector<uint8_t> miss = build_tcp(guest, host, 12345, 81);
    if (r.RemapOutbound(miss.data(), miss.size(), out)) { printf("FAIL remap: unmatched port rewritten\n"); exit(1); }

    std::vector<uint8_t> icmp(28, 0);
    icmp[0] = 0x45; ppp_put16(&icmp[2], 28); icmp[8] = 64; icmp[9] = 1;
    ppp_put32(&icmp[12], guest); ppp_put32(&icmp[16], host);
    if (r.RemapOutbound(icmp.data(), icmp.size(), out)) { printf("FAIL remap: icmp rewritten\n"); exit(1); }

    std::vector<uint8_t> frag = build_udp(guest, dns, 4000, 53, "hi", true, 0x0010);
    if (r.RemapOutbound(frag.data(), frag.size(), out)) { printf("FAIL remap: non-first fragment rewritten\n"); exit(1); }

    std::vector<uint8_t> v6(40, 0);
    v6[0] = 0x60;
    if (r.RemapOutbound(v6.data(), v6.size(), out)) { printf("FAIL remap: ipv6 rewritten\n"); exit(1); }

    /* invalid rules are ignored */
    PortRemapper bad;
    bad.AddRules(6, "80:8080-8090 80:80 foo:bar 1-2:3-5 badip:80:8080 10.0.2.0/33:80:8080", "TCP");
    if (!bad.Empty()) { printf("FAIL remap: invalid rules accepted\n"); exit(1); }

    /* expiry: connection table entry is dropped after the UDP timeout */
    PortRemapper e;
    e.SetClockForTest(FakeRemapNow);
    e.AddRules(17, "53:5353", "UDP");
    std::vector<uint8_t> ep = build_udp(guest, dns, 4002, 53, "hi");
    if (!e.RemapOutbound(ep.data(), ep.size(), out)) { printf("FAIL remap: expire setup\n"); exit(1); }
    g_fake_now += 61ULL * 1000 * 1000 * 1000;
    e.Expire();
    std::vector<uint8_t> er = build_udp(dns, guest, 5353, 4002, "ok");
    if (e.RemapInbound(er.data(), er.size(), out)) { printf("FAIL remap: expired mapping still active\n"); exit(1); }

    printf("PASS port remap\n");
}

/* ------------------------------------------------------------------ */
/* Terminal (text) login                                              */
/* ------------------------------------------------------------------ */

static std::string login_drain(TerminalLogin& tl)
{
    std::string s;
    uint8_t b[256];
    size_t n;
    while ((n = tl.TakeBytes(b, sizeof(b))) > 0) s.append((const char*)b, n);
    return s;
}

static void expect_str(const char* what, const std::string& got, const std::string& want)
{
    if (got != want) {
        printf("FAIL terminal login (%s): got \"%s\" want \"%s\"\n", what, got.c_str(), want.c_str());
        exit(1);
    }
}

static void expect_result(const char* what, TerminalLogin::Result got, TerminalLogin::Result want)
{
    if (got != want) {
        printf("FAIL terminal login (%s): result %d want %d\n", what, (int)got, (int)want);
        exit(1);
    }
}

static void test_terminal_login()
{
    TerminalLoginConfig cfg;
    cfg.banner = "Banner";
    cfg.ok_msg = "Succeed";
    cfg.timeout_ms = 5000;
    cfg.max_attempts = 3;
    std::vector<PppUserEntry> users;
    PppUserEntry u;
    u.name = "alice";
    u.password = "secret";
    users.push_back(u);

    /* greeting, username echo, silent password, ok marker, leftover PPP bytes */
    {
        TerminalLogin tl;
        tl.Start(cfg, users);
        expect_str("greeting", login_drain(tl), "\r\nBanner\r\n\r\nlogin: ");
        size_t off = 0;
        const char name[] = "alice\r";
        expect_result("username", tl.FeedBytes((const uint8_t*)name, sizeof(name) - 1, &off),
                      TerminalLogin::LOGIN_BUSY);
        if (off != sizeof(name) - 1) { printf("FAIL terminal login: consumed %u\n", (unsigned)off); exit(1); }
        expect_str("username echo", login_drain(tl), "alice\r\nPassword: ");
        const char tail[] = "secret\r\n\x7e\xff\x03";
        TerminalLogin::Result r = tl.FeedBytes((const uint8_t*)tail, sizeof(tail) - 1, &off);
        expect_result("password", r, TerminalLogin::LOGIN_OK);
        expect_str("ok message", login_drain(tl), "\r\nSucceed\r\n");
        if (off != 8 || (uint8_t)tail[off] != 0x7e) {
            printf("FAIL terminal login: leftover offset %u (want 8)\n", (unsigned)off);
            exit(1);
        }
        if (tl.User() != "alice") { printf("FAIL terminal login: user '%s'\n", tl.User().c_str()); exit(1); }
    }

    /* backspace editing and LF terminator */
    {
        TerminalLogin tl;
        tl.Start(cfg, users);
        login_drain(tl);
        const char name[] = "aliX\bce\n";
        tl.FeedBytes((const uint8_t*)name, sizeof(name) - 1, nullptr);
        expect_str("backspace", login_drain(tl), "aliX\b \bce\r\nPassword: ");
        const char pw[] = "secret\n";
        size_t off = 0;
        expect_result("lf terminator", tl.FeedBytes((const uint8_t*)pw, sizeof(pw) - 1, &off),
                      TerminalLogin::LOGIN_OK);
        expect_str("lf ok", login_drain(tl), "\r\nSucceed\r\n");
        if (off != sizeof(pw) - 1) { printf("FAIL terminal login: lf leftover %u\n", (unsigned)off); exit(1); }
    }

    /* unknown user is prompted for a password too (no user enumeration),
     * wrong passwords until attempts run out */
    {
        TerminalLoginConfig c2 = cfg;
        c2.max_attempts = 2;
        TerminalLogin tl;
        tl.Start(c2, users);
        login_drain(tl);
        const char n1[] = "bob\r";
        tl.FeedBytes((const uint8_t*)n1, sizeof(n1) - 1, nullptr);
        expect_str("unknown user", login_drain(tl), "bob\r\nPassword: ");
        const char p1[] = "whatever\r";
        expect_result("attempt 1", tl.FeedBytes((const uint8_t*)p1, sizeof(p1) - 1, nullptr),
                      TerminalLogin::LOGIN_BUSY);
        expect_str("retry prompt", login_drain(tl), "\r\nLogin incorrect\r\n\r\nlogin: ");
        const char n2[] = "alice\r";
        tl.FeedBytes((const uint8_t*)n2, sizeof(n2) - 1, nullptr);
        expect_str("retry echo", login_drain(tl), "alice\r\nPassword: ");
        const char p2[] = "wrong\r";
        expect_result("attempt 2", tl.FeedBytes((const uint8_t*)p2, sizeof(p2) - 1, nullptr),
                      TerminalLogin::LOGIN_REJECTED);
        expect_str("final reject", login_drain(tl), "\r\nLogin incorrect\r\n");
    }

    /* timeout */
    {
        TerminalLogin tl;
        tl.Start(cfg, users);
        login_drain(tl);
        tl.Tick(4999);
        expect_result("before timeout", tl.GetResult(), TerminalLogin::LOGIN_BUSY);
        tl.Tick(1);
        expect_result("timeout", tl.GetResult(), TerminalLogin::LOGIN_REJECTED);
        expect_str("timeout message", login_drain(tl), "\r\nLogin timed out\r\n");
    }

    /* PPP frame instead of a login line */
    {
        TerminalLogin tl;
        tl.Start(cfg, users);
        login_drain(tl);
        const char frame[] = "\x7e\xff\x03\xc0\x21";
        expect_result("ppp frame", tl.FeedBytes((const uint8_t*)frame, sizeof(frame) - 1, nullptr),
                      TerminalLogin::LOGIN_REJECTED);
    }

    /* a leading '~' that is not a PPP flag must be taken literally */
    {
        TerminalLogin tl;
        tl.Start(cfg, users);
        login_drain(tl);
        const char name[] = "~alice\r";
        expect_result("tilde name", tl.FeedBytes((const uint8_t*)name, sizeof(name) - 1, nullptr),
                      TerminalLogin::LOGIN_BUSY);
        expect_str("tilde echo", login_drain(tl), "~alice\r\nPassword: ");
    }

    printf("PASS terminal login\n");
}

int main()
{
    crecv.Init(client_frame, nullptr);
    srecv.Init(server_frame, nullptr);
    test_hdlc();
    test_chap(true);
    cq.clear();
    test_chap(false);
    cq.clear();
    g_lcp_up = g_ipcp_up = g_auth_done = g_auth_ok = false;
    test_pap(true);
    cq.clear();
    g_lcp_up = g_ipcp_up = g_auth_done = g_auth_ok = false;
    test_pap(false);
    cq.clear();
    g_lcp_up = g_ipcp_up = g_auth_done = g_auth_ok = false;
    test_pap_preferred();
    cq.clear();
    test_port_remap();
    test_terminal_login();
    printf("ALL TESTS PASSED\n");
    return 0;
}
