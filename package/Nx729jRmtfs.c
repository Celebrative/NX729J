/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "Nx729jRmtfs.h"

#include <string.h>

#define QMI_REQ 0u
#define QMI_RSP 2u
#define OUT_BYTES 128u

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (uint16_t)p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)le16(p) | (uint32_t)le16(p + 2) << 16; }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }

/* The shared RMTFS window is mapped write-combine (Device memory) on the board: XNU's memcpy/memset
 * can use unaligned accesses or DC ZVA that fault there. Use volatile byte accesses so the compiler
 * cannot widen or vectorize them; the kernel glue issues dsb sy around the transaction. */
static void shared_write(uint8_t *dst, const uint8_t *src, uint32_t bytes)
{
    volatile uint8_t *d = dst;
    for (uint32_t i = 0; i < bytes; ++i) d[i] = src[i];
}

static void shared_read(uint8_t *dst, const uint8_t *src, uint32_t bytes)
{
    const volatile uint8_t *s = src;
    for (uint32_t i = 0; i < bytes; ++i) dst[i] = s[i];
}

static int tlv_find(const uint8_t *body, uint32_t n, uint8_t want, const uint8_t **value, uint16_t *len)
{
    for (uint32_t at = 0; at + 3 <= n;) {
        const uint8_t type = body[at];
        const uint16_t l = le16(body + at + 1);
        if (l > n - at - 3u) return 0;
        if (type == want) {
            *value = body + at + 3;
            *len = l;
            return 1;
        }
        at += 3u + l;
    }
    return 0;
}

static uint32_t tlv_put(uint8_t *out, uint32_t capacity, uint32_t at, uint8_t type, const void *value, uint16_t len)
{
    if (at > capacity || capacity - at < 3u + len) return 0;
    out[at] = type;
    put16(out + at + 1, len);
    memcpy(out + at + 3, value, len);
    return at + 3u + len;
}

static void trace(Nx729jRmtfs *r, const char *event, uint32_t a, uint32_t b)
{
    if (r->config.trace) r->config.trace(r->config.trace_context, event, a, b);
}

static int send_response(Nx729jRmtfs *r, uint32_t node, uint32_t port, uint8_t *out, uint32_t at,
                         uint16_t txn, uint16_t id)
{
    out[0] = QMI_RSP;
    put16(out + 1, txn);
    put16(out + 3, id);
    put16(out + 5, at - 7u);
    if (!r->config.send || r->config.send(r->config.send_context, node, port, out, at)) {
        r->send_failures++;
        return -2;
    }
    r->responses++;
    return 0;
}

int nx729j_rmtfs_init(Nx729jRmtfs *rmtfs, const Nx729jRmtfsConfig *config)
{
    if (!rmtfs || !config || config->part_count > NX729J_RMTFS_MAX_PARTITIONS || !config->send) return -1;
    for (unsigned i = 0; i < config->part_count; ++i) {
        if (!config->part[i].path || !config->part[i].data || !config->part[i].bytes) return -1;
        if (strlen(config->part[i].path) >= NX729J_RMTFS_MAX_NAME) return -1;
        if (config->part[i].bytes % NX729J_RMTFS_SECTOR) return -1;
    }
    if (config->shared_virt && (!config->shared_bytes || (config->shared_phys & (NX729J_RMTFS_SECTOR - 1u)))) return -1;
    memset(rmtfs, 0, sizeof *rmtfs);
    rmtfs->config = *config;
    return 0;
}

int nx729j_rmtfs_receive(Nx729jRmtfs *rmtfs, uint32_t src_node, uint32_t src_port, const uint8_t *msg, uint32_t length)
{
    if (!rmtfs || !msg || length < 7) return -1;
    if (msg[0] != QMI_REQ) { rmtfs->bad_requests++; return -1; }
    const uint16_t txn = le16(msg + 1), id = le16(msg + 3), blen = le16(msg + 5);
    if (7u + blen > length) { rmtfs->bad_requests++; return -1; }
    const uint8_t *body = msg + 7;
    uint8_t out[OUT_BYTES];
    memset(out, 0, 7);
    uint32_t at = 7;
    uint16_t result[2] = {0, 0};
    const uint8_t *v = NULL;
    uint16_t l = 0;
    rmtfs->ops++;

    if (id == 1) {  /* OPEN: TLV 1 path -> TLV 2 result, TLV 16 caller id */
        char path[NX729J_RMTFS_MAX_NAME] = {0};
        int found = -1;
        if (tlv_find(body, blen, 1, &v, &l)) {
            const unsigned n = l < sizeof(path) - 1 ? l : (unsigned)sizeof(path) - 1;
            memcpy(path, v, n);
            path[n] = 0;
        }
        for (unsigned i = 0; i < rmtfs->config.part_count; ++i)
            if (!strcmp(path, rmtfs->config.part[i].path)) { found = (int)i; break; }
        if (found < 0) {
            result[0] = 1;
            result[1] = 1;
            rmtfs->open_failures++;
            trace(rmtfs, "open-fail", 0, 0);
        } else {
            rmtfs->opens++;
            rmtfs->opened[found]++;
            trace(rmtfs, "open", (uint32_t)found + 1u, rmtfs->config.part[found].bytes);
        }
        at = tlv_put(out, OUT_BYTES, at, 2, result, 4);
        if (found >= 0) {
            const uint32_t caller = (uint32_t)found + 1u;
            at = tlv_put(out, OUT_BYTES, at, 16, &caller, 4);
        }
        if (!at) return -1;
    } else if (id == 2) {  /* CLOSE */
        rmtfs->closes++;
        at = tlv_put(out, OUT_BYTES, at, 2, result, 4);
        if (!at) return -1;
    } else if (id == 3) {  /* RW_IOVEC: TLV 1 caller, TLV 2 direction, TLV 3 iovec list */
        uint32_t caller = 0;
        uint8_t direction = 6;
        if (tlv_find(body, blen, 1, &v, &l) && l >= 4) caller = le32(v);
        if (tlv_find(body, blen, 2, &v, &l) && l >= 1) direction = v[0];
        const Nx729jRmtfsPartition *part = caller >= 1 && caller <= rmtfs->config.part_count
                                               ? &rmtfs->config.part[caller - 1] : NULL;
        if (!part || !rmtfs->config.shared_virt || (direction != 0 && direction != 1) ||
            !tlv_find(body, blen, 3, &v, &l) || l < 1) {
            result[0] = 1;
            result[1] = 2;
            rmtfs->rw_errors++;
        } else {
            const uint32_t entries = v[0];
            if (entries > NX729J_RMTFS_MAX_IOVECS || 1u + entries * 12u > l) {
                result[0] = 1;
                result[1] = 2;
                rmtfs->rw_errors++;
            } else {
                for (uint32_t e = 0; e < entries && !result[0]; ++e) {
                    const uint8_t *entry = v + 1u + 12u * e;
                    const uint32_t sector = le32(entry), phys = le32(entry + 4), count = le32(entry + 8);
                    const uint64_t sector_off = (uint64_t)sector * NX729J_RMTFS_SECTOR;
                    const uint64_t bytes = (uint64_t)count * NX729J_RMTFS_SECTOR;
                    const uint64_t shared_end = (uint64_t)phys + bytes;
                    if (bytes > part->bytes || sector_off > part->bytes - bytes ||
                        (uint64_t)phys < rmtfs->config.shared_phys || shared_end < (uint64_t)phys ||
                        shared_end > (uint64_t)rmtfs->config.shared_phys + rmtfs->config.shared_bytes) {
                        result[0] = 1;
                        result[1] = 1;
                        rmtfs->rw_errors++;
                        break;
                    }
                    uint8_t *shared = rmtfs->config.shared_virt + ((uint64_t)phys - rmtfs->config.shared_phys);
                    if (direction) shared_read(part->data + sector_off, shared, (uint32_t)bytes);
                    else shared_write(shared, part->data + sector_off, (uint32_t)bytes);
                    rmtfs->sectors += count;
                }
            }
        }
        trace(rmtfs, "rw", (uint32_t)rmtfs->sectors, (uint32_t)result[0]);
        at = tlv_put(out, OUT_BYTES, at, 2, result, 4);
        if (!at) return -1;
    } else if (id == 4) {  /* ALLOC_BUFF: TLV 2 size -> TLV 2 result, TLV 16 u64 address */
        uint32_t size = 0;
        rmtfs->alloc_calls++;
        if (tlv_find(body, blen, 2, &v, &l) && l >= 4) size = le32(v);
        if (!rmtfs->config.shared_virt || size > rmtfs->config.shared_bytes) {
            result[0] = 1;
            result[1] = 1;
            rmtfs->alloc_failures++;
            trace(rmtfs, "alloc-fail", size, rmtfs->config.shared_bytes);
        } else {
            trace(rmtfs, "alloc", size, 0);
        }
        at = tlv_put(out, OUT_BYTES, at, 2, result, 4);
        if (at && !result[0]) {
            uint8_t address[8];
            put32(address, (uint32_t)rmtfs->config.shared_phys);
            put32(address + 4, (uint32_t)(rmtfs->config.shared_phys >> 32));
            at = tlv_put(out, OUT_BYTES, at, 16, address, 8);
        }
        if (!at) return -1;
    } else if (id == 5) {  /* GET_DEV_ERROR: TLV 2 result, TLV 16 status byte */
        const uint8_t status = 0;
        rmtfs->dev_errors++;
        at = tlv_put(out, OUT_BYTES, at, 2, result, 4);
        if (at) at = tlv_put(out, OUT_BYTES, at, 16, &status, 1);
        if (!at) return -1;
    } else {
        rmtfs->unhandled++;
        trace(rmtfs, "unhandled", id, 0);
        return 0;  /* unhandled requests are ignored without a response, as rmtfs.c / qmi_interface.c do */
    }
    return send_response(rmtfs, src_node, src_port, out, at, txn, id);
}
