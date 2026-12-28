/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * NX729J SM8550 IPA v5.5 power-on votes (RPMh active-only TCS commands).
 *
 * Mainline Linux enables two things before touching IPA registers (ipa_power.c
 * ipa_power_enable() and ipa_probe() pm_runtime_get_sync()):
 *   1. the IPA interconnect paths, as Bus Clock Manager (BCM) votes on the RPMh:
 *        memory: MASTER_IPA -> SLAVE_EBI1   (ipa_data-v5.5.c: 600000 kBps avg, 1900000 kBps peak)
 *        config: MASTER_APPSS_PROC -> SLAVE_IPA_CFG (peak 76800 kBps, mask BCMs only)
 *      The SM8550 path nodes and BCM names come from the local extracted
 *      dataipa source / mainline sm8550 interconnect tables and are encoded in
 *      kNx729jIpaBcms below.  BCM votes are computed exactly as bcm-voter.c and
 *      Coachz's wifi_bcm_send() do: width/unit/vcd from the cmd-db "bcm_db"
 *      aux data; x = avg*width/(buswidth*channels)*1000/unit,
 *      y = peak*width/buswidth*1000/unit; mask BCMs vote x=0, y=mask; ordered
 *      by VCD with the commit bit on the last command of each VCD; data =
 *      BCM_TCS_CMD(commit, valid, x, y).
 *   2. the IPA core clock, RPMH_IPA_CLK (clk-rpmh.c DEFINE_CLK_RPMH_BCM(ipa,
 *      "IP0")), as one BCM command on resource "IP0":
 *        data = BCM_TCS_CMD(1, 1, 0, state), state = rate / (unit * 1000),
 *      with ipa_data-v5.5.c's core_clock_rate = 120 MHz.
 *
 * The caller supplies a command-db copy (qcom_cmd_db_find parses it) and a
 * send callback that writes the commands through the apps RSC active TCS and
 * waits for its done status.  No hardware is touched here; the host tests use
 * a synthetic cmd-db and a recording sender.
 */
#ifndef NX729J_IPA_POWER_H
#define NX729J_IPA_POWER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NX729J_IPA_POWER_CORE_CLOCK_HZ 120000000ull
#define NX729J_IPA_POWER_MAX_BCMS 8u
#define NX729J_IPA_POWER_MAX_BATCH 4u   /* QcomRpmh qcom_rpmh_active_request limit per TCS request */

/* One BCM as bcm-voter.c describes it: bandwidth BCM (mask == 0) or mask BCM (mask != 0). */
typedef struct {
    const char *name;
    uint32_t buswidth, channels, mask;
    uint64_t avg, peak;      /* kBps (1000 bytes/second), ipa_data-v5.5.c units */
} Nx729jIpaPowerBcm;

/* SM8550 IPA paths, from mainline drivers/interconnect/qcom/sm8550.c:
 *   memory path nodes: qxm_ipa, qns_a2noc_snoc, qnm_aggre2_noc (SN3),
 *     qns_gemnoc_sf (SN0), qnm_snoc_sf (SH1, mask 1), qns_llcc (SH0),
 *     llcc_mc, ebi (MC0 and ACV, mask 8)
 *   config path nodes: chm_apps (SH1, mask 1), qns_gem_noc_cnoc,
 *     qnm_gemnoc_cnoc/qss_cfg/qsm_cfg/qhs_ipa (CN0, mask 1)
 * SH1 and CN0 are shared by both paths and voted once.  Buswidth/channels are
 * those of the path node in each BCM's node list. */
static const Nx729jIpaPowerBcm kNx729jIpaPowerBcms[] = {
    /* name, buswidth, channels, mask, avg, peak */
    {"SN3", 16, 1, 0, 600000, 1900000},
    {"SN0", 16, 1, 0, 600000, 1900000},
    {"SH1", 16, 1, 1, 0, 0},
    {"SH0", 16, 4, 0, 600000, 1900000},
    {"MC0", 4, 4, 0, 600000, 1900000},
    {"ACV", 4, 4, 8, 0, 0},
    {"CN0", 4, 1, 1, 0, 0},
};

typedef struct {
    void *context;
    /* Apply one active-only TCS batch (1..NX729J_IPA_POWER_MAX_BATCH commands)
     * to the apps RSC and wait for completion.  Returns 0 on success. */
    int (*send)(void *context, const uint32_t *addresses, const uint32_t *values, unsigned count);
    /* Optional diagnostics: BCM name, address, x, y, commit. */
    void (*trace)(void *context, const char *name, uint32_t address, uint64_t x, uint64_t y, uint32_t data);
} Nx729jIpaPowerOps;

typedef struct {
    uint32_t bcm_count, batches, batches_sent, bcm_skipped;
    uint32_t bcm_address[NX729J_IPA_POWER_MAX_BCMS];
    uint32_t bcm_data[NX729J_IPA_POWER_MAX_BCMS];
    uint32_t clock_address, clock_unit, clock_state, clock_data, clock_sent;
    int last_error;
} Nx729jIpaPower;

enum {
    NxIpaPowerOk = 0,
    NxIpaPowerErrArgument = -1,
    NxIpaPowerErrBcm = -2,
    NxIpaPowerErrClock = -3,
    NxIpaPowerErrSend = -4,
};

/* Votes the SM8550 IPA BCM paths and then enables RPMH_IPA_CLK at 120 MHz.  Returns 0 when the
 * clock vote was sent and no send callback failed (a missing optional BCM is counted, not fatal). */
int nx729j_ipa_power_enable(Nx729jIpaPower *power, const uint8_t *cmd_db, size_t cmd_db_bytes,
                            const Nx729jIpaPowerOps *ops);

#ifdef __cplusplus
}
#endif
#endif /* NX729J_IPA_POWER_H */
