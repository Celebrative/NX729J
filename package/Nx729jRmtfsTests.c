/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host tests for the NX729J RMTFS QMI service (no hardware, model only). */
#include "Nx729jRmtfs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { printf("%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static uint8_t part1[0x4000], part2[0x4000];
static uint8_t shared[0x280000];
static uint8_t out[512];
static uint32_t out_len, last_node, last_port;
static int send_rc;

static int send_cb(void *ctx, uint32_t node, uint32_t port, const void *data, uint32_t length)
{
    (void)ctx;
    if (send_rc) return send_rc;
    if (!data || length > sizeof out) return -1;
    memcpy(out, data, length);
    out_len = length;
    last_node = node;
    last_port = port;
    return 0;
}

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, (uint16_t)v); put16(p + 2, (uint16_t)(v >> 16)); }
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | (uint16_t)p[1] << 8); }
static uint32_t get32(const uint8_t *p) { return (uint32_t)get16(p) | (uint32_t)get16(p + 2) << 16; }

static uint32_t put_tlv(uint8_t *p, uint32_t at, uint8_t type, const uint8_t *value, uint16_t len)
{
    p[at] = type; put16(p + at + 1, len);
    if (len) memcpy(p + at + 3, value, len);
    return at + 3u + len;
}

static uint32_t make_request(uint8_t *p, uint16_t txn, uint16_t id, const uint8_t *body, uint16_t blen)
{
    p[0] = 0; put16(p + 1, txn); put16(p + 3, id); put16(p + 5, blen);
    if (blen) memcpy(p + 7, body, blen);
    return 7u + blen;
}

static const uint8_t *find_tlv(const uint8_t *p, uint32_t len, uint8_t type, uint32_t *size)
{
    const uint8_t *body = p + 7;
    const uint32_t blen = get16(p + 5);
    if (blen > len - 7u) return NULL;
    for (uint32_t at = 0; at + 3 <= blen;) {
        const uint16_t n = get16(body + at + 1);
        if (n > blen - at - 3u) return NULL;
        if (body[at] == type) { *size = n; return body + at + 3u; }
        at += 3u + n;
    }
    return NULL;
}

static void check_result(const uint8_t *p, uint32_t len, uint16_t txn, uint16_t id, uint16_t code, uint16_t error)
{
    CHECK(len >= 7u && p[0] == 2u && get16(p + 1) == txn && get16(p + 3) == id && get16(p + 5) == len - 7u);
    uint32_t n = 0;
    const uint8_t *r = find_tlv(p, len, 2, &n);
    CHECK(r != NULL && n >= 4u && get16(r) == code && get16(r + 2) == error);
}

int main(void)
{
    memset(part1, 0x11, sizeof part1);
    memset(part2, 0x22, sizeof part2);
    memset(shared, 0, sizeof shared);
    Nx729jRmtfsConfig cfg = {};
    cfg.part[0] = (Nx729jRmtfsPartition){"/boot/modem_fs1", part1, sizeof part1};
    cfg.part[1] = (Nx729jRmtfsPartition){"/boot/modem_fs2", part2, sizeof part2};
    cfg.part_count = 2;
    cfg.shared_virt = shared;
    cfg.shared_phys = 0x9c900000ull;
    cfg.shared_bytes = sizeof shared;
    cfg.send = send_cb;
    Nx729jRmtfs r;
    CHECK(nx729j_rmtfs_init(&r, &cfg) == 0);

    uint8_t req[256], body[200];

    /* OPEN a known path: result 0/0 and caller id 1 in TLV 16. */
    uint32_t blen = put_tlv(body, 0, 1, (const uint8_t *)"/boot/modem_fs1", 15);
    uint32_t rlen = make_request(req, 0x1234, 1, body, (uint16_t)blen);
    out_len = 0;
    CHECK(nx729j_rmtfs_receive(&r, 5, 0x4010, req, rlen) == 0);
    check_result(out, out_len, 0x1234, 1, 0, 0);
    uint32_t n = 0;
    const uint8_t *v = find_tlv(out, out_len, 16, &n);
    CHECK(v != NULL && n == 4u && get32(v) == 1u);
    CHECK(last_node == 5 && last_port == 0x4010 && r.opens == 1 && r.opened[0] == 1);

    /* OPEN an unknown path reports failure. */
    blen = put_tlv(body, 0, 1, (const uint8_t *)"/boot/nope", 10);
    rlen = make_request(req, 0x1235, 1, body, (uint16_t)blen);
    CHECK(nx729j_rmtfs_receive(&r, 5, 0x4010, req, rlen) == 0);
    check_result(out, out_len, 0x1235, 1, 1, 1);
    CHECK(r.open_failures == 1);

    /* ALLOC_BUFF 0x280000: modem address in TLV 16 is the shared physical address (64-bit LE). */
    memset(body, 0, 8); put32(body, (uint32_t)sizeof shared);
    blen = put_tlv(body + 4, 0, 2, body, 4);
    rlen = make_request(req, 0x2000, 4, body + 4, (uint16_t)blen);
    CHECK(nx729j_rmtfs_receive(&r, 5, 0x4010, req, rlen) == 0);
    check_result(out, out_len, 0x2000, 4, 0, 0);
    v = find_tlv(out, out_len, 16, &n);
    CHECK(v != NULL && n == 8u && get32(v) == 0x9c900000u && get32(v + 4) == 0u && r.alloc_calls == 1);
    /* An oversized allocation is refused without an address. */
    put32(body, (uint32_t)sizeof shared + 1u);
    blen = put_tlv(body + 4, 0, 2, body, 4);
    rlen = make_request(req, 0x2001, 4, body + 4, (uint16_t)blen);
    CHECK(nx729j_rmtfs_receive(&r, 5, 0x4010, req, rlen) == 0);
    check_result(out, out_len, 0x2001, 4, 1, 1);
    CHECK(r.alloc_failures == 1);

    /* RW_IOVEC direction 0 (modem read): file caller 1 sector 2 -> shared offset 0x2000. */
    memset(shared + 0x2000, 0, 512);
    uint32_t at = 0;
    uint8_t caller[4]; put32(caller, 1);
    at = put_tlv(body, at, 1, caller, 4);
    uint8_t dir = 0; at = put_tlv(body, at, 2, &dir, 1);
    uint8_t iov[1 + 12]; iov[0] = 1;
    put32(iov + 1, 2); put32(iov + 5, 0x9c902000u); put32(iov + 9, 1);
    at = put_tlv(body, at, 3, iov, sizeof iov);
    rlen = make_request(req, 0x3000, 3, body, (uint16_t)at);
    CHECK(nx729j_rmtfs_receive(&r, 5, 0x4010, req, rlen) == 0);
    check_result(out, out_len, 0x3000, 3, 0, 0);
    CHECK(r.sectors == 1 && shared[0x2000] == 0x11 && shared[0x21ff] == 0x11 && part1[2 * 512] == 0x11);

    /* RW_IOVEC direction 1 (modem write): shared sector at offset 0 -> file caller 1 sectors 2..3. */
    memset(shared, 0x5a, 512);
    iov[0] = 1; put32(iov + 1, 2); put32(iov + 5, 0x9c900000u); put32(iov + 9, 1);
    at = 0;
    at = put_tlv(body, at, 1, caller, 4);
    dir = 1; at = put_tlv(body, at, 2, &dir, 1);
    at = put_tlv(body, at, 3, iov, sizeof iov);
    rlen = make_request(req, 0x3001, 3, body, (uint16_t)at);
    CHECK(nx729j_rmtfs_receive(&r, 5, 0x4010, req, rlen) == 0);
    check_result(out, out_len, 0x3001, 3, 0, 0);
    CHECK(r.sectors == 2 && part1[2 * 512] == 0x5a && part1[3 * 512 - 1] == 0x5a && part1[512] == 0x11);

    /* A sector past the partition end is refused and moves nothing. */
    memset(shared, 0x77, 512);
    iov[0] = 1; put32(iov + 1, (uint32_t)(sizeof part1 / 512)); put32(iov + 5, 0x9c900000u); put32(iov + 9, 1);
    at = 0;
    at = put_tlv(body, at, 1, caller, 4);
    dir = 0; at = put_tlv(body, at, 2, &dir, 1);
    at = put_tlv(body, at, 3, iov, sizeof iov);
    rlen = make_request(req, 0x3002, 3, body, (uint16_t)at);
    CHECK(nx729j_rmtfs_receive(&r, 5, 0x4010, req, rlen) == 0);
    check_result(out, out_len, 0x3002, 3, 1, 1);
    CHECK(r.rw_errors == 1 && r.sectors == 2 && part1[0] == 0x11);

    /* CLOSE and GET_DEV_ERROR answer successes. */
    rlen = make_request(req, 0x4000, 2, body, 0);
    CHECK(nx729j_rmtfs_receive(&r, 5, 0x4010, req, rlen) == 0);
    check_result(out, out_len, 0x4000, 2, 0, 0);
    CHECK(r.closes == 1);
    rlen = make_request(req, 0x4001, 5, body, 0);
    CHECK(nx729j_rmtfs_receive(&r, 5, 0x4010, req, rlen) == 0);
    check_result(out, out_len, 0x4001, 5, 0, 0);
    v = find_tlv(out, out_len, 16, &n);
    CHECK(v != NULL && n == 1u && v[0] == 0u && r.dev_errors == 1);

    /* An unknown request is ignored, and a send failure is reported. */
    out_len = 0;
    rlen = make_request(req, 0x5000, 0x99, body, 0);
    CHECK(nx729j_rmtfs_receive(&r, 5, 0x4010, req, rlen) == 0);
    CHECK(out_len == 0 && r.unhandled == 1);
    send_rc = 1;
    blen = put_tlv(body, 0, 1, (const uint8_t *)"/boot/modem_fs1", 15);
    rlen = make_request(req, 0x1236, 1, body, (uint16_t)blen);
    CHECK(nx729j_rmtfs_receive(&r, 5, 0x4010, req, rlen) == -2 && r.send_failures == 1);

    if (failures) {
        printf("FAIL Nx729jRmtfs host tests: %d checks failed\n", failures);
        return 1;
    }
    puts("PASS Nx729jRmtfs host tests");
    return 0;
}
