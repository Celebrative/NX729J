/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * NX729J SM8550 IPA v5.5 firmware (ipa_fws) PAS load/authentication.
 *
 * Standalone, host-testable foundation shared by the board kernel glue and
 * host fixtures.  It follows the vendor dataipa ipa_firmware_load() and Linux
 * qcom_mdt_load() sequence using the existing QcomMdt parser and QcomScm
 * encoders:
 *   parse MDT -> allocate metadata DMA -> clean -> PAS_INIT_IMAGE(pas)
 *   -> map firmware region (Normal copyback) -> optional PAS_MEM_SETUP(span)
 *   -> copy loadable segments + zero BSS tails + clean -> PAS_AUTH_AND_RESET
 *   -> free metadata / unmap.
 * The board facts are in Nx729jIpaProto.h/Nx729jCellular.h: ipa_fws PAS ID
 * 0x0f; the vendor DTS memory-regions = <0x2dc> selects ipa_gsi_region at
 * 0x9b090000/0xa000 (the separate ipa_fw_region at 0x9b080000/0x10000 is the
 * mainline load target and remains available as a boot-argument override).
 *
 * Hardware behavior is UNQUALIFIED until a real modem/IPA boot is performed.
 * No firmware bytes are embedded or generated here.
 */
#ifndef NX729J_IPA_FIRMWARE_H
#define NX729J_IPA_FIRMWARE_H

#include <stddef.h>
#include <stdint.h>

#include "QcomMdt.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    NxIpaFwOk = 0,
    NxIpaFwErrArgument = -300,
    NxIpaFwErrConfig = -301,
    NxIpaFwErrMap = -302,
    NxIpaFwErrMdt = -303,
    NxIpaFwErrLayout = -304,
    NxIpaFwErrDma = -305,
    NxIpaFwErrScmInit = -306,
    NxIpaFwErrScmMemSetup = -307,
    NxIpaFwErrScmAuth = -308,
    NxIpaFwErrLoad = -309,
    NxIpaFwErrScmShutdown = -310
};

typedef struct {
    QcomMdtRead read;
    void *context;
    uint64_t size;
} Nx729jIpaFirmwareImage;

typedef struct {
    uint32_t pas_id;          /* 0 uses NX729J_IPA_FWS_PAS_ID (0x0f) */
    uint64_t region_base;     /* 0 uses vendor DTS ipa_gsi_region base 0x9b090000 */
    uint64_t region_bytes;    /* 0 uses vendor DTS ipa_gsi_region size 0xa000 */
} Nx729jIpaFirmwareConfig;

typedef struct {
    void *context;
    /* Map the reserved firmware carveout; board glue uses Normal copyback + clean. */
    int (*map_region)(void *ctx, uint64_t base, uint64_t size, volatile uint8_t **mapped);
    void (*unmap_region)(void *ctx, uint64_t base, uint64_t size);
    int (*dma_alloc)(void *ctx, uint32_t size, uint64_t *physical, uint8_t **virtual_address);
    void (*dma_free)(void *ctx, uint64_t physical, uint8_t *virtual_address, uint32_t size);
    void (*cache_clean)(void *ctx, const void *address, uint32_t size);
    /* Same signature as Nx729jCellularOps.scm: returns 0 when the SMC ran; x0/x1 carry the SCM result. */
    int (*scm)(void *ctx, uint32_t service, uint32_t command, uint32_t argument_info,
               uint64_t a, uint64_t b, uint64_t c, uint64_t *x0, uint64_t *x1);
    void (*trace)(void *ctx, int stage, int error);
} Nx729jIpaFirmwareOps;

enum Nx729jIpaFirmwareStage {
    NxIpaFwStageIdle = 0,
    NxIpaFwStageValidated,
    NxIpaFwStageMetadata,
    NxIpaFwStageMapped,
    NxIpaFwStageLoaded,
    NxIpaFwStageStarted,
    NxIpaFwStageFailed = -1
};

typedef struct {
    Nx729jIpaFirmwareConfig config;
    Nx729jIpaFirmwareOps ops;
    QcomMdtImage image;
    uint64_t span;
    uint64_t written;
    uint32_t segments;
    int stage;
    int loaded;
    int last_error;
    uint32_t map_calls, unmap_calls, dma_allocs, dma_frees, clean_calls;
    uint32_t scm_calls, scm_init_calls, scm_mem_setup_calls, scm_auth_calls, scm_shutdown_calls;
    uint64_t scm_last_x0, scm_last_x1;
} Nx729jIpaFirmware;

void nx729j_ipa_firmware_config_defaults(Nx729jIpaFirmwareConfig *config);
/* Parse/validate a firmware image against the region without touching hardware. */
int nx729j_ipa_firmware_validate(const Nx729jIpaFirmwareImage *image, const Nx729jIpaFirmwareConfig *config,
                                 QcomMdtImage *out_image, uint64_t *out_span, uint32_t *out_segments);
/* Map, load, authenticate/reset the IPA firmware.  Returns 0 or a negative NxIpaFwErr*. */
int nx729j_ipa_firmware_load(Nx729jIpaFirmware *fw, const Nx729jIpaFirmwareConfig *config,
                             const Nx729jIpaFirmwareOps *ops, const Nx729jIpaFirmwareImage *image);
int nx729j_ipa_firmware_shutdown(Nx729jIpaFirmware *fw);
const char *nx729j_ipa_firmware_error_name(int error);

#ifdef __cplusplus
}
#endif
#endif /* NX729J_IPA_FIRMWARE_H */
