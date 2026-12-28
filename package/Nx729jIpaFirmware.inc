/* SPDX-License-Identifier: BSD-2-Clause */
/* Implementation included by Nx729jIpaModem.c (the board build compiles that
 * file already; keeping the implementation here avoids a build-script edit).
 * Portable C11: host tests compile Nx729jIpaModem.c with synthetic MDT/DMA/SCM
 * fixtures. */

#include "Nx729jIpaFirmware.h"
#include "QcomScm.h"

#include <string.h>

static uint8_t *fw_u8(const volatile uint8_t *p)
{
    union { const volatile uint8_t *v; uint8_t *p; } u;
    u.v = p;
    return u.p;
}

static int fw_scm_call(Nx729jIpaFirmware *fw, uint32_t command, uint32_t argument_info,
                       uint64_t a, uint64_t b, uint64_t c)
{
    uint64_t x0 = ~0ull, x1 = ~0ull;
    fw->scm_calls++;
    const int rc = fw->ops.scm(fw->ops.context, QCOM_SCM_SVC_PIL, command, argument_info, a, b, c, &x0, &x1);
    fw->scm_last_x0 = x0;
    fw->scm_last_x1 = x1;
    if (rc || x0 || x1) return -1;
    return 0;
}

static int fw_fail(Nx729jIpaFirmware *fw, int error)
{
    fw->last_error = error;
    fw->stage = NxIpaFwStageFailed;
    if (fw->ops.trace) fw->ops.trace(fw->ops.context, NxIpaFwStageFailed, error);
    return error;
}

void nx729j_ipa_firmware_config_defaults(Nx729jIpaFirmwareConfig *config)
{
    if (!config) return;
    config->pas_id = NX729J_IPA_FWS_PAS_ID;
    config->region_base = NX729J_CELLULAR_IPA_FWS_REGION_BASE;
    config->region_bytes = NX729J_CELLULAR_IPA_FWS_REGION_SIZE;
}

int nx729j_ipa_firmware_validate(const Nx729jIpaFirmwareImage *image, const Nx729jIpaFirmwareConfig *config,
                                 QcomMdtImage *out_image, uint64_t *out_span, uint32_t *out_segments)
{
    Nx729jIpaFirmwareConfig defaults;
    QcomMdtImage local;
    if (!image || !image->read || !image->size) return NxIpaFwErrArgument;
    if (!config) {
        nx729j_ipa_firmware_config_defaults(&defaults);
        config = &defaults;
    }
    const uint32_t pas = config->pas_id ? config->pas_id : NX729J_IPA_FWS_PAS_ID;
    const uint64_t base = config->region_base ? config->region_base : NX729J_CELLULAR_IPA_FWS_REGION_BASE;
    const uint64_t bytes = config->region_bytes ? config->region_bytes : NX729J_CELLULAR_IPA_FWS_REGION_SIZE;
    if (!pas || !base || !bytes || base + bytes < base) return NxIpaFwErrConfig;
    const int rc = qcom_mdt_parse(&local, image->size, image->read, image->context);
    if (rc) return NxIpaFwErrMdt;
    const uint64_t span = qcom_mdt_span(&local);
    const uint64_t meta = qcom_mdt_metadata_size(&local);
    if (!meta || meta > UINT32_MAX) return NxIpaFwErrLayout;
    if (local.relocatable && (!span || span > bytes)) return NxIpaFwErrLayout;
    uint32_t segments = 0;
    for (unsigned i = 0; i < local.count; ++i) {
        if (!local.segment[i].load) continue;
        uint64_t at = 0;
        if (qcom_mdt_place(&local, i, base, bytes, &at)) return NxIpaFwErrLayout;
        ++segments;
    }
    if (!segments) return NxIpaFwErrLayout;
    if (out_image) *out_image = local;
    if (out_span) *out_span = span;
    if (out_segments) *out_segments = segments;
    return NxIpaFwOk;
}

static int fw_load_segments(Nx729jIpaFirmware *fw, const Nx729jIpaFirmwareImage *image,
                            volatile uint8_t *mapped, uint64_t base, uint64_t bytes)
{
    uint8_t buffer[4096];
    uint64_t total = 0;
    for (unsigned i = 0; i < fw->image.count; ++i) {
        const QcomMdtSegment *segment = &fw->image.segment[i];
        if (!segment->load) continue;
        uint64_t at = 0;
        if (qcom_mdt_place(&fw->image, i, base, bytes, &at)) return NxIpaFwErrLayout;
        if (at > bytes || segment->memory_size > bytes - at) return NxIpaFwErrLayout;
        for (uint64_t done = 0; done < segment->file_size;) {
            const uint64_t left = segment->file_size - done;
            const uint32_t n = (uint32_t)(left > sizeof buffer ? sizeof buffer : left);
            if (image->read(image->context, segment->file_offset + done, buffer, n)) return NxIpaFwErrLoad;
            uint8_t *dst = fw_u8(mapped + at + done);
            memcpy(dst, buffer, n);
            done += n;
        }
        for (uint64_t done = segment->file_size; done < segment->memory_size; ++done)
            fw_u8(mapped + at + done)[0] = 0;
        if (fw->ops.cache_clean && segment->memory_size) {
            fw->ops.cache_clean(fw->ops.context, fw_u8(mapped + at), (uint32_t)segment->memory_size);
            fw->clean_calls++;
        }
        total += segment->memory_size;
    }
    fw->written = total;
    return NxIpaFwOk;
}

int nx729j_ipa_firmware_load(Nx729jIpaFirmware *fw, const Nx729jIpaFirmwareConfig *config,
                             const Nx729jIpaFirmwareOps *ops, const Nx729jIpaFirmwareImage *image)
{
    Nx729jIpaFirmwareConfig defaults;
    if (!fw || !ops || !image) return NxIpaFwErrArgument;
    if (!ops->map_region || !ops->unmap_region || !ops->dma_alloc || !ops->dma_free || !ops->scm)
        return NxIpaFwErrArgument;
    memset(fw, 0, sizeof *fw);
    if (!config) {
        nx729j_ipa_firmware_config_defaults(&defaults);
        config = &defaults;
    }
    fw->config = *config;
    if (!fw->config.pas_id) fw->config.pas_id = NX729J_IPA_FWS_PAS_ID;
    if (!fw->config.region_base) fw->config.region_base = NX729J_CELLULAR_IPA_FWS_REGION_BASE;
    if (!fw->config.region_bytes) fw->config.region_bytes = NX729J_CELLULAR_IPA_FWS_REGION_SIZE;
    fw->ops = *ops;
    fw->stage = NxIpaFwStageIdle;
    if (fw->config.pas_id == 0 || !fw->config.region_base || !fw->config.region_bytes ||
        fw->config.region_base + fw->config.region_bytes < fw->config.region_base)
        return fw_fail(fw, NxIpaFwErrConfig);

    int rc = nx729j_ipa_firmware_validate(image, &fw->config, &fw->image, &fw->span, &fw->segments);
    if (rc) return fw_fail(fw, rc);
    fw->stage = NxIpaFwStageValidated;

    const uint64_t meta64 = qcom_mdt_metadata_size(&fw->image);
    if (!meta64 || meta64 > UINT32_MAX) return fw_fail(fw, NxIpaFwErrLayout);
    const uint32_t meta_size = (uint32_t)meta64;
    uint64_t meta_phys = 0;
    uint8_t *meta_va = NULL;
    if (fw->ops.dma_alloc(fw->ops.context, meta_size, &meta_phys, &meta_va) || !meta_phys || !meta_va)
        return fw_fail(fw, NxIpaFwErrDma);
    fw->dma_allocs++;
    if (qcom_mdt_metadata(&fw->image, image->read, image->context, meta_va, meta_size)) {
        fw->ops.dma_free(fw->ops.context, meta_phys, meta_va, meta_size);
        fw->dma_frees++;
        return fw_fail(fw, NxIpaFwErrMdt);
    }
    if (fw->ops.cache_clean) {
        fw->ops.cache_clean(fw->ops.context, meta_va, meta_size);
        fw->clean_calls++;
    }
    fw->stage = NxIpaFwStageMetadata;

    fw->scm_init_calls++;
    if (fw_scm_call(fw, QCOM_SCM_PAS_INIT_IMAGE, qcom_scm_args(2, QCOM_SCM_VAL, QCOM_SCM_RW, 0),
                    fw->config.pas_id, meta_phys, 0)) {
        fw->ops.dma_free(fw->ops.context, meta_phys, meta_va, meta_size);
        fw->dma_frees++;
        return fw_fail(fw, NxIpaFwErrScmInit);
    }

    volatile uint8_t *mapped = NULL;
    if (fw->ops.map_region(fw->ops.context, fw->config.region_base, fw->config.region_bytes, &mapped) || !mapped) {
        fw->ops.dma_free(fw->ops.context, meta_phys, meta_va, meta_size);
        fw->dma_frees++;
        return fw_fail(fw, NxIpaFwErrMap);
    }
    fw->map_calls++;
    fw->stage = NxIpaFwStageMapped;

    if (fw->image.relocatable) {
        fw->scm_mem_setup_calls++;
        if (fw_scm_call(fw, QCOM_SCM_PAS_MEM_SETUP, qcom_scm_args(3, 0, 0, 0),
                        fw->config.pas_id, fw->config.region_base, fw->span)) {
            fw->ops.unmap_region(fw->ops.context, fw->config.region_base, fw->config.region_bytes);
            fw->unmap_calls++;
            fw->ops.dma_free(fw->ops.context, meta_phys, meta_va, meta_size);
            fw->dma_frees++;
            return fw_fail(fw, NxIpaFwErrScmMemSetup);
        }
    }

    rc = fw_load_segments(fw, image, mapped, fw->config.region_base, fw->config.region_bytes);
    if (rc) {
        fw->ops.unmap_region(fw->ops.context, fw->config.region_base, fw->config.region_bytes);
        fw->unmap_calls++;
        fw->ops.dma_free(fw->ops.context, meta_phys, meta_va, meta_size);
        fw->dma_frees++;
        return fw_fail(fw, rc);
    }
    fw->stage = NxIpaFwStageLoaded;

    fw->scm_auth_calls++;
    if (fw_scm_call(fw, QCOM_SCM_PAS_AUTH_AND_RESET, qcom_scm_args(1, 0, 0, 0),
                    fw->config.pas_id, 0, 0)) {
        fw->ops.unmap_region(fw->ops.context, fw->config.region_base, fw->config.region_bytes);
        fw->unmap_calls++;
        fw->ops.dma_free(fw->ops.context, meta_phys, meta_va, meta_size);
        fw->dma_frees++;
        return fw_fail(fw, NxIpaFwErrScmAuth);
    }
    fw->ops.unmap_region(fw->ops.context, fw->config.region_base, fw->config.region_bytes);
    fw->unmap_calls++;
    fw->ops.dma_free(fw->ops.context, meta_phys, meta_va, meta_size);
    fw->dma_frees++;
    fw->loaded = 1;
    fw->stage = NxIpaFwStageStarted;
    if (fw->ops.trace) fw->ops.trace(fw->ops.context, NxIpaFwStageStarted, 0);
    return NxIpaFwOk;
}

int nx729j_ipa_firmware_shutdown(Nx729jIpaFirmware *fw)
{
    if (!fw) return NxIpaFwErrArgument;
    if (!fw->loaded) return NxIpaFwOk;
    fw->scm_shutdown_calls++;
    if (fw_scm_call(fw, QCOM_SCM_PAS_SHUTDOWN, qcom_scm_args(1, 0, 0, 0), fw->config.pas_id, 0, 0))
        return fw->last_error = NxIpaFwErrScmShutdown;
    fw->loaded = 0;
    fw->stage = NxIpaFwStageIdle;
    return NxIpaFwOk;
}

const char *nx729j_ipa_firmware_error_name(int error)
{
    switch (error) {
    case NxIpaFwOk: return "ok";
    case NxIpaFwErrArgument: return "argument";
    case NxIpaFwErrConfig: return "config";
    case NxIpaFwErrMap: return "map";
    case NxIpaFwErrMdt: return "mdt";
    case NxIpaFwErrLayout: return "layout";
    case NxIpaFwErrDma: return "dma";
    case NxIpaFwErrScmInit: return "scm-init-image";
    case NxIpaFwErrScmMemSetup: return "scm-mem-setup";
    case NxIpaFwErrScmAuth: return "scm-auth-and-reset";
    case NxIpaFwErrLoad: return "load";
    case NxIpaFwErrScmShutdown: return "scm-shutdown";
    default: return "unknown";
    }
}
