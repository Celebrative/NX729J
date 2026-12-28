// SPDX-License-Identifier: BSD-2-Clause-Patent
// NX729J Chinese ABL/UEFI retains the UFS stream on its firmware context bank.
// Retire that board handoff after payload loading; XNU uses upstream ShengUfs.
#include <Uefi.h>
#include <Guid/EventGroup.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define UFS_BASE  0x01D84000U
#define SMMU_BASE 0x15000000U
#define UFS_STREAM 0x60U
STATIC EFI_EVENT mExit;

STATIC VOID EFIAPI Nx729jUfsExit(IN EFI_EVENT Event, IN VOID *Context)
{
  UINT32 Count, Index, Match = MAX_UINT32, Smr, Mask;
  BOOLEAN ControllerOn;
  (VOID)Event; (VOID)Context;
  // Firmware shutdown may already have disabled the HCI. The stale SMMU
  // stream is independent of HCE and still needs retirement in that case.
  ControllerOn = (MmioRead32(UFS_BASE + 0x34) & 1U) != 0;
  // The same outstanding-request checks used by upstream ShengUfs adoption.
  if (ControllerOn && (MmioRead32(UFS_BASE + 0x58) != 0 || MmioRead32(UFS_BASE + 0x78) != 0)) {
    DEBUG((DEBUG_WARN, "NX729J UFS handoff: outstanding firmware request\n"));
    return;
  }
  Count = MmioRead32(SMMU_BASE + 0x20) & 255U;
  if (Count > 128U) Count = 128U;
  for (Index = 0; Index < Count; ++Index) {
    Smr = MmioRead32(SMMU_BASE + 0x800 + 4U * Index);
    if ((Smr & BIT31) == 0) continue;
    Mask = (Smr >> 16) & 0x7FFFU;
    if (((Smr ^ UFS_STREAM) & 0xFFFFU & ~Mask) != 0) continue;
    // Leave ambiguous/broad mappings untouched. Only retire one exact UFS SID.
    if (Mask != 0 || Match != MAX_UINT32) {
      DEBUG((DEBUG_WARN, "NX729J UFS handoff: ambiguous stream mapping\n"));
      return;
    }
    Match = Index;
  }
  if (Match == MAX_UINT32) return;
  if (ControllerOn) {
    MmioWrite32(UFS_BASE + 0x60, 0); // UTRLRSR: stop the idle firmware request list.
    MmioWrite32(UFS_BASE + 0x80, 0); // UTMRLRSR: stop the idle task-management list.
    MemoryFence();
    if (MmioRead32(UFS_BASE + 0x58) != 0 || MmioRead32(UFS_BASE + 0x78) != 0 ||
        MmioRead32(UFS_BASE + 0x60) != 0 || MmioRead32(UFS_BASE + 0x80) != 0) return;
  }
  // Keep every context bank and other stream intact; only invalidate this SID.
  MmioWrite32(SMMU_BASE + 0x800 + 4U * Match, 0);
  MemoryFence();
  DEBUG((DEBUG_ERROR, "NX729J UFS handoff: HCE=%u slot %u SMR=%x\n", ControllerOn, Match,
    MmioRead32(SMMU_BASE + 0x800 + 4U * Match)));
}

EFI_STATUS EFIAPI Nx729jUfsHandoffDxeEntry(IN EFI_HANDLE Image, IN EFI_SYSTEM_TABLE *SystemTable)
{
  (VOID)Image; (VOID)SystemTable;
  // UFSDxe uses TPL_CALLBACK. Register before it (INF BEFORE dependency):
  // DXE signals this group in reverse registration order, so its final cache
  // flush and device-mode change complete before we retire the board stream.
  return gBS->CreateEventEx(EVT_NOTIFY_SIGNAL, TPL_CALLBACK, Nx729jUfsExit, NULL,
    &gEfiEventExitBootServicesGuid, &mExit);
}
