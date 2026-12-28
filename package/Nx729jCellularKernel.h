/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Board glue declarations shared by AdspProbe.cpp and Nx729jCellularKernel.cpp.
 *
 * The SM8550 ADSP probe already owns the single GIC handlers for the shared
 * IPCC (SPI 229) and RSC (SPI 5) interrupt lines.  The cellular path must not
 * install duplicate handlers; instead it registers these callbacks and lets
 * the existing AdspProbe drain loop notify it.  Nothing is registered unless
 * the board boots with sheng-cellular=1.
 */
#ifndef NX729J_CELLULAR_KERNEL_H
#define NX729J_CELLULAR_KERNEL_H

#include <stdint.h>
#include "Nx729jCellular.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void (*ipcc)(void *context, uint32_t client, uint32_t signal);
    void (*rsc)(void *context);
    void *context;
} ShengSharedIrqOps;

/* Installs the cellular callbacks used by AdspProbe's existing IPCC/RSC
 * handlers.  Returns 0 when registered, -EINVAL for an incomplete callback
 * table.  The hook only runs when the ADSP thread has attached the shared
 * interrupt lines. */
int sheng_adsp_shared_irq_register(const ShengSharedIrqOps *ops);
/* Non-zero once AdspProbe has attached the shared IPCC and RSC handlers. */
int sheng_adsp_shared_irq_ready(void);

/* Resolved SM8550 mpss / mpss_dtb PAS IDs and firmware names.  The NX729J
 * vendor devicetree's qcom,kalama-modem-pas node has no qcom,pas-id; Linux
 * mainline's equivalent qcom,sm8550-mpss-pas match data (qcom_q6v5_pas.c
 * sm8550_mpss_resource) gives pas_id 4 for modem.mdt and dtb_pas_id 0x26 for
 * modem_dtb.mdt.  The vendor modem_a image pieces are modem and modem_dtb.
 * Boot arguments sheng-cellular-mpss-pas and sheng-cellular-dtb-pas still
 * override them for on-device qualification. */
#define NX729J_CELLULAR_CANDIDATE_MPSS_PAS_ID NX729J_CELLULAR_MPSS_PAS_ID
#define NX729J_CELLULAR_CANDIDATE_DTB_PAS_ID  NX729J_CELLULAR_DTB_PAS_ID

/* Starts the board cellular thread when sheng-cellular=1; otherwise no-op. */
void nx729j_cellular_probe(void);

#ifdef __cplusplus
}
#endif
#endif
