/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Standalone translation unit for the NX729J ipa_fws PAS loader.  The implementation
 * lives in Nx729jIpaFirmware.inc so host fixtures and the old combined modem object
 * could include it directly; the upstream QcomSdx70Baseband migration no longer
 * compiles Nx729jIpaModem.c, so this file gives the board build the same symbols. */
#include "Nx729jCellular.h"
#include "Nx729jIpaProto.h"
#include "Nx729jIpaFirmware.inc"
