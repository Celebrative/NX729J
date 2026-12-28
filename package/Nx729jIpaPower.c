/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#include "Nx729jIpaPower.h"

#include <string.h>

#define BCM_CMD_COMMIT (1u << 30)
#define BCM_CMD_VALID  (1u << 29)
#define BCM_VOTE_MAX   0x3fffu
#define CMD_DB_MAGIC   0x0c0330dbu

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (uint16_t)p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)le16(p) | (uint32_t)le16(p + 2) << 16; }

/* Raw command-database lookup.  Unlike QcomRpmh's qcom_cmd_db_find (which
 * interprets aux data as a zero-padded list of regulator levels), BCM entries
 * carry a binary struct bcm_db { le32 unit; le16 width; u8 vcd; u8 reserved; }
 * whose zero words are meaningful, so return the aux bytes verbatim. */
static int cmd_db_lookup(const uint8_t *db, size_t bytes, const char *name, uint32_t *address,
                         const uint8_t **aux, uint32_t *aux_len)
{
    if (!db || !name || !address || !aux || !aux_len || bytes < 144 || le32(db + 4) != CMD_DB_MAGIC) return -1;
    char id[8] = {0};
    for (unsigned i = 0; i < 8 && name[i]; ++i) id[i] = name[i];
    for (unsigned s = 0; s < 8; ++s) {
        const uint8_t *slave = db + 8 + 16 * s;
        if (!le16(slave)) break;
        const size_t heads = 144u + le16(slave + 2), data = 144u + le16(slave + 4), count = le16(slave + 6);
        if (heads > bytes || count > (bytes - heads) / 24u) return -1;
        for (size_t e = 0; e < count; ++e) {
            const uint8_t *entry = db + heads + 24 * e;
            unsigned same = 1;
            for (unsigned i = 0; i < 8 && same; ++i) same = entry[i] == (uint8_t)id[i];
            if (!same) continue;
            const uint32_t addr = le32(entry + 16);
            const uint32_t len = le16(entry + 20), off = le16(entry + 22);
            if (!addr || data > bytes || off > bytes - data || len > bytes - data - off) return -1;
            *address = addr;
            *aux = db + data + off;
            *aux_len = len;
            return 0;
        }
    }
    return -1;
}

static uint64_t bw_div(uint64_t n, uint64_t d)
{
    if (!n || !d) return 0;
    return n < d ? 1 : n / d;
}

static int vote_bcm(const uint8_t *db, size_t bytes, const Nx729jIpaPowerBcm *bcm, Nx729jIpaPower *power,
                    unsigned slot, const Nx729jIpaPowerOps *ops, uint32_t *vcd_out)
{
    uint32_t address = 0, aux_len = 0;
    const uint8_t *aux = NULL;
    if (cmd_db_lookup(db, bytes, bcm->name, &address, &aux, &aux_len) || aux_len < 8) {
        power->bcm_skipped++;
        return 1;
    }
    const uint32_t unit = le32(aux);
    const uint32_t width = le16(aux + 4);
    const uint32_t vcd = aux[6];
    if (!unit || !width || !bcm->buswidth || !bcm->channels) {
        power->bcm_skipped++;
        return 1;
    }
    uint64_t x = 0, y = bcm->mask;
    if (!y) {
        x = bw_div(bw_div(bcm->avg * width, (uint64_t)bcm->buswidth * bcm->channels) * 1000, unit);
        y = bw_div(bw_div(bcm->peak * width, bcm->buswidth) * 1000, unit);
    }
    if (x > BCM_VOTE_MAX) x = BCM_VOTE_MAX;
    if (y > BCM_VOTE_MAX) y = BCM_VOTE_MAX;
    if (slot >= NX729J_IPA_POWER_MAX_BCMS) return -1;
    power->bcm_address[slot] = address;
    power->bcm_data[slot] = (uint32_t)((x << 14) | y) | ((x || y) ? BCM_CMD_VALID : 0u);
    *vcd_out = vcd;
    if (ops->trace) ops->trace(ops->context, bcm->name, address, x, y, power->bcm_data[slot]);
    return 0;
}

int nx729j_ipa_power_enable(Nx729jIpaPower *power, const uint8_t *cmd_db, size_t cmd_db_bytes,
                            const Nx729jIpaPowerOps *ops)
{
    if (!power || !cmd_db || !cmd_db_bytes || !ops || !ops->send) return NxIpaPowerErrArgument;
    memset(power, 0, sizeof *power);
    power->last_error = NxIpaPowerOk;

    /* ---- BCM votes, ordered by VCD with commit on the last BCM of each VCD (bcm-voter.c tcs_list_gen) ---- */
    uint32_t vcds[NX729J_IPA_POWER_MAX_BCMS];
    unsigned count = 0;
    const unsigned total = (unsigned)(sizeof kNx729jIpaPowerBcms / sizeof kNx729jIpaPowerBcms[0]);
    for (unsigned i = 0; i < total && count < NX729J_IPA_POWER_MAX_BCMS; ++i) {
        uint32_t vcd = 0;
        const int rc = vote_bcm(cmd_db, cmd_db_bytes, &kNx729jIpaPowerBcms[i], power, count, ops, &vcd);
        if (rc < 0) return NxIpaPowerErrBcm;
        if (rc > 0) continue;
        vcds[count] = vcd;
        count++;
    }
    power->bcm_count = count;
    if (count) {
        unsigned order[NX729J_IPA_POWER_MAX_BCMS], sorted = 0;
        for (uint32_t want = 0; want < 256u && sorted < count; ++want)
            for (unsigned i = 0; i < count; ++i)
                if (vcds[i] == want) order[sorted++] = i;
        uint32_t sorted_address[NX729J_IPA_POWER_MAX_BCMS], sorted_data[NX729J_IPA_POWER_MAX_BCMS];
        for (unsigned i = 0; i < sorted; ++i) {
            sorted_address[i] = power->bcm_address[order[i]];
            sorted_data[i] = power->bcm_data[order[i]];
            if (i + 1 == sorted || vcds[order[i + 1]] != vcds[order[i]])
                sorted_data[i] |= BCM_CMD_COMMIT;
        }
        for (unsigned at = 0; at < sorted;) {
            unsigned take = sorted - at;
            if (take > NX729J_IPA_POWER_MAX_BATCH) take = NX729J_IPA_POWER_MAX_BATCH;
            if (ops->send(ops->context, sorted_address + at, sorted_data + at, take)) {
                power->last_error = NxIpaPowerErrSend;
                return NxIpaPowerErrSend;
            }
            power->batches++;
            power->batches_sent++;
            at += take;
        }
    }

    /* ---- RPMH_IPA_CLK (cmd-db "IP0", BCM clock): active-only state = rate / (unit * 1000) ---- */
    uint32_t address = 0, aux_len = 0;
    const uint8_t *aux = NULL;
    if (cmd_db_lookup(cmd_db, cmd_db_bytes, "IP0", &address, &aux, &aux_len) || aux_len < 4 || !address) {
        power->last_error = NxIpaPowerErrClock;
        return NxIpaPowerErrClock;
    }
    const uint32_t unit = le32(aux);
    uint64_t state = unit ? NX729J_IPA_POWER_CORE_CLOCK_HZ / ((uint64_t)unit * 1000u) : 0;
    if (!state) state = 1;
    if (state > BCM_VOTE_MAX) state = BCM_VOTE_MAX;
    power->clock_address = address;
    power->clock_unit = unit;
    power->clock_state = (uint32_t)state;
    power->clock_data = BCM_CMD_COMMIT | BCM_CMD_VALID | (uint32_t)state;
    if (ops->trace) ops->trace(ops->context, "IP0", address, 0, state, power->clock_data);
    if (ops->send(ops->context, &power->clock_address, &power->clock_data, 1)) {
        power->last_error = NxIpaPowerErrSend;
        return NxIpaPowerErrSend;
    }
    power->clock_sent = 1;
    return NxIpaPowerOk;
}
