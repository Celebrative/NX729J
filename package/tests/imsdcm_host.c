/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host ASan/UBSan test for the NX729J owner IMSDCM bearer (Nx729jImsDcm.c),
 * the reconstructed QcomModemWdsSession.h state machine and the QcomQrtr
 * local-only port additions.  Model only: no phone, kernel or hardware. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "QcomQrtr.h"
#include "Nx729jImsDcm.h"

static unsigned checks;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } ++checks; } while (0)

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v) { wr16(p, (uint16_t)v); wr16(p + 2, (uint16_t)(v >> 16)); }

#define WIRE_PACKETS 160
#define WIRE_BYTES 512
typedef struct {
    uint8_t packet[WIRE_PACKETS][WIRE_BYTES];
    uint32_t length[WIRE_PACKETS];
    unsigned count;
    unsigned last;
} Wire;

static void wire_clear(Wire *w) { w->count = 0; w->last = 0; memset(w->length, 0, sizeof w->length); }

static int wire_send(void *context, const uint8_t *packet, uint32_t length)
{
    Wire *w = (Wire *)context;
    if (w->count == WIRE_PACKETS || length > WIRE_BYTES) return -1;
    memcpy(w->packet[w->count], packet, length);
    w->length[w->count++] = length;
    w->last = w->count - 1;
    return 0;
}

static void dummy_rx(void *context, QcomQrtr *q, uint32_t port, uint32_t node, uint32_t from, const uint8_t *data, uint32_t length)
{ (void)context; (void)q; (void)port; (void)node; (void)from; (void)data; (void)length; }

static uint32_t qrtr_make(uint8_t *p, uint32_t type, uint32_t src_node, uint32_t src_port,
                          uint32_t confirm, uint32_t dst_node, uint32_t dst_port,
                          const uint8_t *data, uint32_t size)
{
    wr32(p, 1); wr32(p + 4, type); wr32(p + 8, src_node); wr32(p + 12, src_port);
    wr32(p + 16, confirm); wr32(p + 20, size); wr32(p + 24, dst_node); wr32(p + 28, dst_port);
    if (size) memcpy(p + 32, data, size);
    const uint32_t padded = (size + 3u) & ~3u;
    if (padded > size) memset(p + 32 + size, 0, padded - size);
    return 32u + padded;
}

static uint32_t qrtr_ctrl(uint8_t *p, uint32_t cmd, uint32_t node, uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    uint8_t body[20];
    wr32(body, cmd); wr32(body + 4, a); wr32(body + 8, b); wr32(body + 12, c); wr32(body + 16, d);
    return qrtr_make(p, cmd, node, QCOM_QRTR_PORT_CTRL, 0, 1, QCOM_QRTR_PORT_CTRL, body, sizeof body);
}

static uint32_t qrtr_data(uint8_t *p, uint32_t src_port, uint32_t dst_port, const uint8_t *data, uint32_t size)
{
    return qrtr_make(p, QCOM_QRTR_DATA, 5, src_port, 0, 1, dst_port, data, size);
}

/* Find the last captured QRTR DATA packet sent from from_port to node/port. */
static const uint8_t *wire_find_data(const Wire *w, uint32_t from_port, uint32_t dst_node, uint32_t dst_port, uint32_t *length)
{
    for (unsigned i = w->count; i-- > 0;) {
        const uint8_t *p = w->packet[i];
        if (w->length[i] < 32 + QCOM_QMI_HEADER || rd32(p) != 1 || rd32(p + 4) != QCOM_QRTR_DATA) continue;
        if (rd32(p + 12) != from_port || rd32(p + 24) != dst_node || rd32(p + 28) != dst_port) continue;
        if (length) *length = rd32(p + 20);
        return p + 32;
    }
    return NULL;
}

static int wire_has_control(const Wire *w, uint32_t type, const uint32_t words[4], int match_all)
{
    for (unsigned i = 0; i < w->count; ++i) {
        const uint8_t *p = w->packet[i];
        if (w->length[i] < 52 || rd32(p) != 1 || rd32(p + 4) != type) continue;
        if (rd32(p + 32) != type) continue;
        if (match_all) {
            if (rd32(p + 36) == words[0] && rd32(p + 40) == words[1] &&
                rd32(p + 44) == words[2] && rd32(p + 48) == words[3]) return 1;
        } else return 1;
    }
    return 0;
}

static unsigned qmi_start(uint8_t *b, uint8_t type, uint16_t txn, uint16_t msg)
{
    b[0] = type; wr16(b + 1, txn); wr16(b + 3, msg); wr16(b + 5, 0);
    return 7;
}
static unsigned qmi_tlv(uint8_t *b, unsigned used, uint8_t type, const void *value, unsigned len)
{
    b[used] = type; wr16(b + used + 1, (uint16_t)len);
    if (len) memcpy(b + used + 3, value, len);
    return used + 3 + len;
}
static unsigned qmi_tlv_u8(uint8_t *b, unsigned used, uint8_t type, uint8_t v) { return qmi_tlv(b, used, type, &v, 1); }
static unsigned qmi_tlv_u32(uint8_t *b, unsigned used, uint8_t type, uint32_t v) { uint8_t x[4]; wr32(x, v); return qmi_tlv(b, used, type, x, 4); }
static unsigned qmi_finish(uint8_t *b, unsigned used) { wr16(b + 5, (uint16_t)(used - 7)); return used; }

static unsigned qmi_result_ok(uint8_t *b, unsigned used) { const uint8_t z[4] = {0, 0, 0, 0}; return qmi_tlv(b, used, 0x02, z, 4); }
static unsigned qmi_result_err(uint8_t *b, unsigned used, uint16_t err)
{
    uint8_t v[4] = {1, 0, (uint8_t)err, (uint8_t)(err >> 8)};
    return qmi_tlv(b, used, 0x02, v, 4);
}

static const uint8_t *qmi_find(const uint8_t *body, uint32_t size, uint8_t type, uint32_t *len)
{
    if (size < 7) return NULL;
    uint32_t total = rd16(body + 5);
    const uint8_t *tlvs = body + 7;
    if (total > size - 7) return NULL;
    for (uint32_t at = 0; at + 3 <= total;) {
        const uint32_t n = rd16(tlvs + at + 1);
        if (n > total - at - 3) return NULL;
        if (tlvs[at] == type) { if (len) *len = n; return tlvs + at + 3; }
        at += 3 + n;
    }
    return NULL;
}

typedef struct {
    unsigned calls;
    Nx729jImsDcmLink last;
    Nx729jImsDcmLink history[8];
} LinkLog;

static void link_cb(void *context, const Nx729jImsDcmLink *link)
{
    LinkLog *log = (LinkLog *)context;
    log->last = *link;
    if (log->calls < 8) log->history[log->calls] = *link;
    log->calls++;
}
static unsigned trace_calls;
static void trace_cb(void *context, const char *event, unsigned slot, unsigned a, unsigned b, unsigned c)
{
    (void)context; (void)event; (void)slot; (void)a; (void)b; (void)c;
    trace_calls++;
}

static Wire wire;
static QcomQrtr qrtr;

static void boot_qrtr(void)
{
    wire_clear(&wire);
    qcom_qrtr_init(&qrtr, 1, wire_send, &wire);
    /* Remote node 5 says hello; this announces local services and records node 5. */
    uint8_t p[256];
    uint32_t n = qrtr_ctrl(p, QCOM_QRTR_HELLO, 5, 0, 0, 0, 0);
    CHECK(qcom_qrtr_receive(&qrtr, p, n) == 0);
    CHECK(qrtr.remote_node == 5 && qrtr.hello_received);
    /* Modem WDS service 1 at node 5 port 0x1234. */
    n = qrtr_ctrl(p, QCOM_QRTR_NEW_SERVER, 5, 1, 0x101, 5, 0x1234);
    CHECK(qcom_qrtr_receive(&qrtr, p, n) == 0);
    CHECK(qcom_qrtr_find_remote(&qrtr, 1) >= 0);
}

static uint32_t build_activate(uint8_t *msg, const char *apn, uint32_t apn_type, uint32_t rat,
                               uint32_t family, uint32_t profile, uint32_t seq, uint32_t sub,
                               uint32_t slot, uint32_t inst, uint16_t txn, int with_optional)
{
    unsigned used = qmi_start(msg, QCOM_QMI_REQUEST, txn, NX729J_IMSDCM_DCM_ACTIVATE);
    uint8_t info[128];
    const unsigned apn_len = (unsigned)strlen(apn);
    info[0] = (uint8_t)apn_len;
    memcpy(info + 1, apn, apn_len);
    wr32(info + 1 + apn_len, apn_type);
    wr32(info + 5 + apn_len, rat);
    wr32(info + 9 + apn_len, family);
    wr32(info + 13 + apn_len, profile);
    used = qmi_tlv(msg, used, 0x01, info, 17 + apn_len);
    if (with_optional) {
        used = qmi_tlv_u32(msg, used, 0x10, seq);
        used = qmi_tlv_u32(msg, used, 0x11, sub);
        used = qmi_tlv_u32(msg, used, 0x12, slot);
        used = qmi_tlv_u32(msg, used, 0x13, inst);
    }
    return qmi_finish(msg, used);
}

static void feed_dcm_request(const uint8_t *msg, uint32_t len, uint32_t from_port)
{
    uint8_t p[512];
    uint32_t n = qrtr_data(p, from_port, NX729J_IMSDCM_SERVICE_PORT, msg, len);
    CHECK(qcom_qrtr_receive(&qrtr, p, n) == 0);
}

/* Latest DCM reply/indication sent by the owner to requester node 5 port: returns QMI body. */
static const uint8_t *last_dcm_out(uint32_t port, uint32_t *size)
{
    const uint8_t *body = wire_find_data(&wire, NX729J_IMSDCM_SERVICE_PORT, 5, port, size);
    CHECK(body != NULL);
    return body;
}

static void feed_wds_response(uint32_t slot, uint16_t txn, uint16_t msg, int is_error, uint16_t err,
                              const uint8_t *extra_tlv, unsigned extra_len, int with_handle, uint32_t handle)
{
    uint8_t qmi[128];
    unsigned used = qmi_start(qmi, QCOM_QMI_RESPONSE, txn, msg);
    used = is_error ? qmi_result_err(qmi, used, err) : qmi_result_ok(qmi, used);
    if (with_handle) used = qmi_tlv_u32(qmi, used, 0x01, handle);
    if (extra_tlv && extra_len) {
        memcpy(qmi + used, extra_tlv, extra_len);
        used += extra_len;
    }
    used = qmi_finish(qmi, used);
    uint8_t p[512];
    const uint32_t dst_port = NX729J_IMSDCM_WDS_PORT_BASE + slot;
    uint32_t n = qrtr_make(p, QCOM_QRTR_DATA, 5, 0x1234, 0, 1, dst_port, qmi, used);
    CHECK(qcom_qrtr_receive(&qrtr, p, n) == 0);
}

static const uint8_t *expect_wds_request(uint32_t slot, uint16_t *txn, uint16_t *msg, uint32_t *size)
{
    const uint8_t *body = wire_find_data(&wire, NX729J_IMSDCM_WDS_PORT_BASE + slot, 5, 0x1234, size);
    CHECK(body != NULL && *size >= 7);
    CHECK(body[0] == QCOM_QMI_REQUEST);
    *txn = rd16(body + 1);
    *msg = rd16(body + 3);
    CHECK(rd16(body + 5) == *size - 7);
    return body;
}

/* Full owner state used by tests. */
static Nx729jImsDcm state;
static LinkLog links;

static void start_slot(uint32_t slot, uint32_t family, uint32_t profile, uint32_t seq, uint32_t inst)
{
    uint8_t a[160];
    const uint32_t dcm_family = family == 6 ? 1u : 0u;
    uint32_t len = build_activate(a, "ims", 0, 2, dcm_family, profile, seq, slot, slot + 1, inst, 0x2222, 1);
    feed_dcm_request(a, len, 0x9000);
    uint32_t size = 0;
    const uint8_t *resp = last_dcm_out(0x9000, &size);
    CHECK(resp[0] == QCOM_QMI_RESPONSE && rd16(resp + 3) == NX729J_IMSDCM_DCM_ACTIVATE && rd16(resp + 1) == 0x2222);
    uint32_t tlen = 0;
    const uint8_t *res = qmi_find(resp, size, 0x02, &tlen);
    CHECK(res && tlen == 4 && rd16(res) == 0);
    const uint8_t *pdp = qmi_find(resp, size, 0x10, &tlen);
    CHECK(pdp && tlen == 1 && *pdp == slot + 1);
}

static void bring_up_slot(uint32_t slot, uint32_t family, uint8_t *address_tlv_out, unsigned *address_len_out)
{
    uint32_t size = 0;
    uint16_t txn = 0, msg = 0;
    const uint8_t *req = expect_wds_request(slot, &txn, &msg, &size);
    CHECK(msg == 0x00a2);
    uint32_t tlen = 0;
    const uint8_t *ep = qmi_find(req, size, 0x10, &tlen);
    CHECK(ep && tlen == 8 && rd32(ep) == 4 && rd32(ep + 4) == 1);
    const uint8_t *mux = qmi_find(req, size, 0x11, &tlen);
    CHECK(mux && tlen == 1 && *mux == 5 + slot);
    feed_wds_response(slot, txn, msg, 0, 0, NULL, 0, 0, 0);

    /* Bind Subscription */
    wire_clear(&wire);
    nx729j_imsdcm_poll(&state, 3000);
    req = expect_wds_request(slot, &txn, &msg, &size);
    CHECK(msg == 0x00af);
    const uint8_t *sub = qmi_find(req, size, 0x01, &tlen);
    CHECK(sub && tlen == 4 && rd32(sub) == slot + 1);
    feed_wds_response(slot, txn, msg, 0, 0, NULL, 0, 0, 0);

    /* Start Network */
    wire_clear(&wire);
    nx729j_imsdcm_poll(&state, 3200);
    req = expect_wds_request(slot, &txn, &msg, &size);
    CHECK(msg == 0x0020);
    const uint8_t *fam = qmi_find(req, size, 0x19, &tlen);
    CHECK(fam && tlen == 1 && *fam == family);
    const uint8_t *tech = qmi_find(req, size, 0x30, &tlen);
    CHECK(tech && tlen == 1 && *tech == 1);
    const uint8_t *prof = qmi_find(req, size, 0x31, &tlen);
    CHECK(prof && tlen == 1 && *prof == 2);
    const uint8_t *ct = qmi_find(req, size, 0x35, &tlen);
    CHECK(ct && tlen == 1 && *ct == 1);
    feed_wds_response(slot, txn, msg, 0, 0, NULL, 0, 1, 0x11223344u);

    /* Get Current Settings */
    wire_clear(&wire);
    nx729j_imsdcm_poll(&state, 3400);
    req = expect_wds_request(slot, &txn, &msg, &size);
    CHECK(msg == 0x002d);
    const uint8_t *mask = qmi_find(req, size, 0x10, &tlen);
    CHECK(mask && tlen == 4 && (rd32(mask) & 0x2100u) == 0x2100u);

    uint8_t tlvs[128];
    unsigned used = 0;
    uint8_t v4[4];
    if (family == 4) {
        wr32(v4, 0x0a000001u); /* 10.0.0.1 */
        used = qmi_tlv(tlvs, used, 0x1e, v4, 4);
        wr32(v4, 0x0a0000feu); /* 10.0.0.254 */
        used = qmi_tlv(tlvs, used, 0x20, v4, 4);
        wr32(v4, 0xffffff00u); /* 255.255.255.0 */
        used = qmi_tlv(tlvs, used, 0x21, v4, 4);
        wr32(v4, 0x08080808u);
        used = qmi_tlv(tlvs, used, 0x15, v4, 4);
    } else {
        static const uint8_t v6[17] = {0x20,0x01,0x0d,0xb8,0,0,0,0,0,0,0,0,0,0,0,1,64};
        used = qmi_tlv(tlvs, used, 0x25, v6, sizeof v6);
    }
    const uint8_t mtu[4] = {0xdc, 0x05, 0, 0};
    used = qmi_tlv(tlvs, used, 0x29, mtu, 4);
    const uint8_t fambyte = (uint8_t)family;
    used = qmi_tlv(tlvs, used, 0x2b, &fambyte, 1);
    feed_wds_response(slot, txn, msg, 0, 0, tlvs, used, 0, 0);

    wire_clear(&wire);
    nx729j_imsdcm_poll(&state, 3600);
    const uint8_t *ind = NULL;
    for (unsigned i = wire.count; i-- > 0;) {
        const uint8_t *p = wire.packet[i];
        if (wire.length[i] < 32 + 7 || rd32(p) != 1 || rd32(p + 4) != QCOM_QRTR_DATA) continue;
        if (rd32(p + 12) != NX729J_IMSDCM_SERVICE_PORT || rd32(p + 24) != 5 || rd32(p + 28) != 0x9000) continue;
        if (p[32] == QCOM_QMI_INDICATION && rd16(p + 35) == NX729J_IMSDCM_DCM_ACTIVATE) { ind = p + 32; size = rd32(p + 20); break; }
    }
    CHECK(ind != NULL);
    const uint8_t *res = qmi_find(ind, size, 0x02, &tlen);
    CHECK(res && tlen == 4 && rd16(res) == 0);
    const uint8_t *pdp = qmi_find(ind, size, 0x01, &tlen);
    CHECK(pdp && tlen == 1 && *pdp == slot + 1);
    const uint8_t *addr = qmi_find(ind, size, 0x11, &tlen);
    CHECK(addr != NULL);
    CHECK(rd32(addr) == (family == 6 ? 1u : 0u));
    CHECK(tlen == 5u + addr[4]);
    if (address_tlv_out && address_len_out) {
        memcpy(address_tlv_out, addr, tlen);
        *address_len_out = tlen;
    }
    CHECK(links.calls >= 1 && links.last.up == 1 && links.last.slot == slot && links.last.family == family);
    CHECK(links.last.mtu == 1500);
    if (family == 4) {
        static const uint8_t expect4[4] = {10, 0, 0, 1};
        CHECK(memcmp(links.last.ipv4, expect4, 4) == 0);
        static const uint8_t gw[4] = {10, 0, 0, 254};
        static const uint8_t mask[4] = {255, 255, 255, 0};
        CHECK(memcmp(links.last.gateway4, gw, 4) == 0 && memcmp(links.last.mask4, mask, 4) == 0);
    } else {
        CHECK(links.last.prefix6 == 64 && links.last.ipv6[0] == 0x20 && links.last.ipv6[1] == 0x01 && links.last.ipv6[15] == 1);
    }
}

int main(void)
{
    /* --- QRTR local-only port helpers --- */
    {
        Wire w; wire_clear(&w);
        QcomQrtr q; qcom_qrtr_init(&q, 1, wire_send, &w);
        CHECK(qcom_qrtr_add_port(&q, 0x4012, NULL, NULL) == -1);
        CHECK(qcom_qrtr_add_port(&q, 0x4012, dummy_rx, &w) == 0);
        CHECK(qcom_qrtr_add_port(&q, 0x4012, dummy_rx, &w) == -1);
        uint8_t p[256];
        uint32_t n = qrtr_ctrl(p, QCOM_QRTR_HELLO, 5, 0, 0, 0, 0);
        CHECK(qcom_qrtr_receive(&q, p, n) == 0);
        /* only the HELLO copy, no NEW_SERVER for the local-only port */
        for (unsigned i = 0; i < w.count; ++i)
            CHECK(rd32(w.packet[i] + 4) != QCOM_QRTR_NEW_SERVER);
        CHECK(qcom_qrtr_remove_port(&q, 0x4012) == 0);
        CHECK(qcom_qrtr_remove_port(&q, 0x4012) == -1);
    }

    /* --- DCM service registration + IPv4 bearer lifecycle --- */
    boot_qrtr();
    wire_clear(&wire);
    memset(&links, 0, sizeof links);
    trace_calls = 0;
    nx729j_imsdcm_init(&state, link_cb, &links, trace_cb, NULL);
    CHECK(nx729j_imsdcm_register(&state, &qrtr) == 0);
    CHECK(nx729j_imsdcm_register(&state, &qrtr) == 0);
    /* Service 0x302/1 was registered before HELLO, so it is announced now. */
    const uint32_t announce[4] = {NX729J_IMSDCM_SERVICE, NX729J_IMSDCM_INSTANCE, 1, NX729J_IMSDCM_SERVICE_PORT};
    CHECK(wire_has_control(&wire, QCOM_QRTR_NEW_SERVER, announce, 1));
    const uint32_t wds0[4] = {0xffffffffu, 0, 1, NX729J_IMSDCM_WDS_PORT_BASE};
    CHECK(!wire_has_control(&wire, QCOM_QRTR_NEW_SERVER, wds0, 1));
    nx729j_imsdcm_poll(&state, 1000);

    /* Malformed (missing optional TLVs) -> Missing 17. */
    {
        uint8_t a[128];
        uint32_t len = build_activate(a, "ims", 0, 2, 0, 1, 1, 0, 1, 1, 0x3333, 0);
        feed_dcm_request(a, len, 0x9000);
        uint32_t size = 0;
        const uint8_t *r = last_dcm_out(0x9000, &size);
        uint32_t tlen = 0;
        const uint8_t *res = qmi_find(r, size, 0x02, &tlen);
        CHECK(res && tlen == 4 && rd16(res) == 1 && rd16(res + 2) == NX729J_IMS_ERR_MISSING);
    }
    /* Unsupported APN -> 94. */
    {
        uint8_t a[160];
        uint32_t len = build_activate(a, "internet", 0, 2, 0, 1, 1, 0, 1, 1, 0x3334, 1);
        feed_dcm_request(a, len, 0x9000);
        uint32_t size = 0;
        const uint8_t *r = last_dcm_out(0x9000, &size);
        uint32_t tlen = 0;
        const uint8_t *res = qmi_find(r, size, 0x02, &tlen);
        CHECK(res && tlen == 4 && rd16(res + 2) == NX729J_IMS_ERR_UNSUPPORTED);
    }
    /* Unknown message -> 94. */
    {
        uint8_t m[32];
        unsigned used = qmi_start(m, QCOM_QMI_REQUEST, 0x3335, 0x55);
        used = qmi_finish(m, used);
        feed_dcm_request(m, used, 0x9000);
        uint32_t size = 0;
        const uint8_t *r = last_dcm_out(0x9000, &size);
        uint32_t tlen = 0;
        const uint8_t *res = qmi_find(r, size, 0x02, &tlen);
        CHECK(res && tlen == 4 && rd16(res + 2) == NX729J_IMS_ERR_UNSUPPORTED);
    }

    wire_clear(&wire);
    start_slot(0, 4, 2, 0x64, 1);
    CHECK(state.pdp[0].accepted && state.pdp[0].profile == 2 && state.pdp[0].ip_family == 4);
    nx729j_imsdcm_poll(&state, 2000);
    uint8_t addr[64]; unsigned addr_len = 0;
    bring_up_slot(0, 4, addr, &addr_len);
    CHECK(addr_len == 5 + 8 && memcmp(addr + 5, "10.0.0.1", 8) == 0);
    CHECK(state.pdp[0].indicated && state.pdp[0].linked);

    /* Duplicate activate returns the same PDP id; a different sequence is Busy. */
    {
        uint8_t a[160];
        uint32_t len = build_activate(a, "ims", 0, 2, 0, 2, 0x64, 0, 1, 1, 0x4444, 1);
        feed_dcm_request(a, len, 0x9000);
        uint32_t size = 0;
        const uint8_t *r = last_dcm_out(0x9000, &size);
        uint32_t tlen = 0;
        const uint8_t *res = qmi_find(r, size, 0x02, &tlen);
        const uint8_t *pdp = qmi_find(r, size, 0x10, &tlen);
        CHECK(res && rd16(res) == 0 && pdp && *pdp == 1);
        len = build_activate(a, "ims", 0, 2, 0, 2, 0x66, 0, 1, 1, 0x4445, 1);
        feed_dcm_request(a, len, 0x9000);
        r = last_dcm_out(0x9000, &size);
        res = qmi_find(r, size, 0x02, &tlen);
        CHECK(res && rd16(res + 2) == NX729J_IMS_ERR_BUSY);
    }

    /* Invalid Deactivate (bad PDP id) -> 48. */
    {
        uint8_t m[32];
        unsigned used = qmi_start(m, QCOM_QMI_REQUEST, 0x4446, NX729J_IMSDCM_DCM_DEACTIVATE);
        used = qmi_tlv_u8(m, used, 0x01, 9);
        used = qmi_finish(m, used);
        feed_dcm_request(m, used, 0x9000);
        uint32_t size = 0;
        const uint8_t *r = last_dcm_out(0x9000, &size);
        uint32_t tlen = 0;
        const uint8_t *res = qmi_find(r, size, 0x02, &tlen);
        CHECK(res && rd16(res + 2) == NX729J_IMS_ERR_INVALID);
    }

    /* Deactivate: response, Stop Network, failure indication, release + DEL_CLIENT. */
    wire_clear(&wire);
    {
        uint8_t m[32];
        unsigned used = qmi_start(m, QCOM_QMI_REQUEST, 0x5555, NX729J_IMSDCM_DCM_DEACTIVATE);
        used = qmi_tlv_u8(m, used, 0x01, 1);
        used = qmi_tlv_u32(m, used, 0x10, 1);
        used = qmi_finish(m, used);
        feed_dcm_request(m, used, 0x9000);
        uint32_t size = 0;
        const uint8_t *r = last_dcm_out(0x9000, &size);
        uint32_t tlen = 0;
        const uint8_t *res = qmi_find(r, size, 0x02, &tlen);
        CHECK(res && rd16(res) == 0 && rd16(r + 3) == NX729J_IMSDCM_DCM_DEACTIVATE);
        CHECK(state.pdp[0].closing && state.pdp[0].failure == NX729J_IMS_ERR_ABORTED && !state.pdp[0].indicated);
    }
    wire_clear(&wire);
    nx729j_imsdcm_poll(&state, 4000);
    {
        uint32_t size = 0;
        uint16_t txn = 0, msg = 0;
        const uint8_t *req = expect_wds_request(0, &txn, &msg, &size);
        CHECK(msg == 0x0021);
        uint32_t tlen = 0;
        const uint8_t *handle = qmi_find(req, size, 0x01, &tlen);
        CHECK(handle && tlen == 4 && rd32(handle) == 0x11223344u);
        const uint8_t *dis = qmi_find(req, size, 0x10, &tlen);
        CHECK(dis && tlen == 1 && *dis == 1);
        /* failure indication is sent in the same poll */
        const uint8_t *ind = last_dcm_out(0x9000, &tlen);
        CHECK(ind[0] == QCOM_QMI_INDICATION && rd16(ind + 3) == NX729J_IMSDCM_DCM_ACTIVATE);
        const uint8_t *res = qmi_find(ind, tlen, 0x02, &tlen);
        CHECK(res && rd16(res) == 1);
        feed_wds_response(0, txn, msg, 0, 0, NULL, 0, 0, 0);
    }
    wire_clear(&wire);
    nx729j_imsdcm_poll(&state, 4200);
    CHECK(!state.pdp[0].accepted);
    CHECK(links.last.up == 0 && links.last.slot == 0);
    {
        /* DEL_CLIENT control: cmd 6, local node 1, port 0x4012 */
        int found = 0;
        for (unsigned i = 0; i < wire.count; ++i) {
            const uint8_t *p = wire.packet[i];
            if (wire.length[i] < 52 || rd32(p + 4) != QCOM_QRTR_DEL_CLIENT) continue;
            if (rd32(p + 32) == QCOM_QRTR_DEL_CLIENT && rd32(p + 36) == 1 && rd32(p + 40) == NX729J_IMSDCM_WDS_PORT_BASE)
                found = 1;
        }
        CHECK(found);
    }

    /* --- IPv6 slot 2 and timeout/peer-loss path --- */
    start_slot(1, 6, 2, 0x65, 2);
    wire_clear(&wire);
    nx729j_imsdcm_poll(&state, 5000);
    bring_up_slot(1, 6, addr, &addr_len);
    CHECK(addr_len == 5 + 20 && memcmp(addr + 5, "2001:db8:0:0:0:0:0:1", 20) == 0);
    CHECK(state.pdp[1].indicated && state.pdp[1].linked && links.last.slot == 1 && links.last.family == 6);

    /* WDS Packet Service Status indication marks closing when reconfigure/not connected. */
    {
        uint8_t qmi[32];
        unsigned used = qmi_start(qmi, QCOM_QMI_INDICATION, 0, 0x0022);
        const uint8_t st[2] = {2, 1};
        used = qmi_tlv(qmi, used, 0x01, st, 2);
        used = qmi_finish(qmi, used);
        uint8_t p[128];
        uint32_t n = qrtr_make(p, QCOM_QRTR_DATA, 5, 0x1234, 0, 1, NX729J_IMSDCM_WDS_PORT_BASE + 1, qmi, used);
        CHECK(qcom_qrtr_receive(&qrtr, p, n) == 0);
        CHECK(state.pdp[1].closing);
    }
    /* Peer removal (DEL_SERVER service 1) -> Aborted and release. */
    wire_clear(&wire);
    {
        uint8_t p[128];
        uint32_t n = qrtr_ctrl(p, QCOM_QRTR_DEL_SERVER, 5, 1, 0x101, 5, 0x1234);
        CHECK(qcom_qrtr_receive(&qrtr, p, n) == 0);
        nx729j_imsdcm_poll(&state, 5200);
        CHECK(!state.pdp[1].accepted);
        CHECK(links.last.up == 0 && links.last.slot == 1);
    }

    /* WDS Start error -> DCM indication carries the remote protocol error. */
    wire_clear(&wire);
    {
        uint8_t p[128];
        uint32_t n = qrtr_ctrl(p, QCOM_QRTR_NEW_SERVER, 5, 1, 0x101, 5, 0x1234);
        CHECK(qcom_qrtr_receive(&qrtr, p, n) == 0);
    }
    nx729j_imsdcm_poll(&state, 6000);
    start_slot(0, 4, 2, 0x70, 1);
    wire_clear(&wire);
    nx729j_imsdcm_poll(&state, 6200);
    {
        uint32_t size = 0;
        uint16_t txn = 0, msg = 0;
        const uint8_t *req = expect_wds_request(0, &txn, &msg, &size);
        CHECK(msg == 0x00a2);
        feed_wds_response(0, txn, msg, 0, 0, NULL, 0, 0, 0);
        (void)req;
        wire_clear(&wire);
        nx729j_imsdcm_poll(&state, 6400);
        req = expect_wds_request(0, &txn, &msg, &size);
        CHECK(msg == 0x00af);
        feed_wds_response(0, txn, msg, 0, 0, NULL, 0, 0, 0);
        wire_clear(&wire);
        nx729j_imsdcm_poll(&state, 6600);
        req = expect_wds_request(0, &txn, &msg, &size);
        CHECK(msg == 0x0020);
        feed_wds_response(0, txn, msg, 1, 14, NULL, 0, 0, 0);
        wire_clear(&wire);
        nx729j_imsdcm_poll(&state, 6800);
        const uint8_t *ind = last_dcm_out(0x9000, &size);
        CHECK(ind[0] == QCOM_QMI_INDICATION);
        uint32_t tlen = 0;
        const uint8_t *res = qmi_find(ind, size, 0x02, &tlen);
        CHECK(res && rd16(res) == 1 && rd16(res + 2) == 14);
        /* failure indication and slot release happen in this poll */
        CHECK(!state.pdp[0].accepted);
    }

    /* Prepare timeout with no WDS Start (15 s) -> No Network indication. */
    start_slot(0, 4, 2, 0x71, 1);
    /* remove WDS service so no session can begin */
    {
        uint8_t p[128];
        uint32_t n = qrtr_ctrl(p, QCOM_QRTR_DEL_SERVER, 5, 1, 0x101, 5, 0x1234);
        CHECK(qcom_qrtr_receive(&qrtr, p, n) == 0);
        nx729j_imsdcm_poll(&state, 8000); /* set now_ms */
        /* start_slot used last now_ms (6600); prepare_by was set from that. Advance beyond it. */
        wire_clear(&wire);
        nx729j_imsdcm_poll(&state, 30000);
        uint32_t size = 0;
        const uint8_t *ind = last_dcm_out(0x9000, &size);
        uint32_t tlen = 0;
        const uint8_t *res = qmi_find(ind, size, 0x02, &tlen);
        CHECK(res && rd16(res) == 1 && rd16(res + 2) == NX729J_IMS_ERR_NO_NETWORK);
    }

    printf("PASS imsdcm owner host checks (%u checks, trace events %u)\n", checks, trace_calls);
    return 0;
}
