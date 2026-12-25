/** @file
  PlatformPeiLib for Allwinner SoCs (runs inside PeilessSec).

  - publishes the firmware volume,
  - copies the firmware device tree out of the FD, fixes up /memory with the
    DRAM size BOOT0 detected and publishes it through gFdtHobGuid,
  - turns /memreserve/ and /reserved-memory into reserved allocations,
  - publishes the boot medium / DRAM / entry registers in a BootInfo HOB.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <PiPei.h>
#include <Guid/FdtHob.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/HobLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/SunxiBootInfoLib.h>

#define FDT_PADDING  SIZE_256KB

//
// Filled in by SunxiPlatformLib's ArmPlatformPeiBootAction.
//
extern UINT64  mSunxiEntryArgs[4];

STATIC
VOID
ReserveRange (
  IN UINT64       Base,
  IN UINT64       Size,
  IN CONST CHAR8  *What
  )
{
  UINT64  End;

  if (Size == 0) {
    return;
  }

  End  = ALIGN_VALUE (Base + Size, EFI_PAGE_SIZE);
  Base = Base & ~(UINT64)EFI_PAGE_MASK;
  DEBUG ((DEBUG_INFO, "Reserved 0x%lx-0x%lx (%a)\n", Base, End - 1, What));
  BuildMemoryAllocationHob (Base, End - Base, EfiReservedMemoryType);
}

STATIC
VOID
ReserveFromFdt (
  IN CONST VOID  *Fdt
  )
{
  INTN    Index;
  INTN    Count;
  UINT64  Base;
  UINT64  Size;
  INT32   Parent;
  INT32   Node;
  UINTN   RegIndex;

  Count = FdtGetNumberOfReserveMapEntries (Fdt);
  for (Index = 0; Index < Count; Index++) {
    if (FdtGetReserveMapEntry (Fdt, Index, &Base, &Size) == 0) {
      ReserveRange (Base, Size, "/memreserve/");
    }
  }

  Parent = FdtPathOffset (Fdt, "/reserved-memory");
  if (Parent < 0) {
    return;
  }

  for (Node = FdtFirstSubnode (Fdt, Parent); Node >= 0; Node = FdtNextSubnode (Fdt, Node)) {
    if (!FdtHelperIsAvailable (Fdt, Node)) {
      continue;
    }

    for (RegIndex = 0; !EFI_ERROR (FdtHelperGetReg (Fdt, Node, RegIndex, &Base, &Size)); RegIndex++) {
      ReserveRange (Base, Size, FdtGetName ((VOID *)Fdt, Node, NULL));
    }
  }
}

STATIC
VOID
PutCells (
  IN OUT UINT32  **Cursor,
  IN     UINT64  Value,
  IN     INT32   Cells
  )
{
  if (Cells == 2) {
    *(*Cursor)++ = CpuToFdt32 ((UINT32)RShiftU64 (Value, 32));
  }

  *(*Cursor)++ = CpuToFdt32 ((UINT32)Value);
}

STATIC
EFI_STATUS
FixupMemoryNode (
  IN VOID    *Fdt,
  IN UINT64  DramBase,
  IN UINT64  DramSize
  )
{
  INT32        Node;
  INT32        Depth;
  CONST CHAR8  *Type;
  INT32        Ac;
  INT32        Sc;
  UINT32       Reg[4];
  UINT32       *Cursor;

  Ac = FdtAddressCells (Fdt, 0);
  Sc = FdtSizeCells (Fdt, 0);
  if ((Ac < 1) || (Ac > 2) || (Sc < 1) || (Sc > 2) ||
      ((Sc == 1) && (DramSize > MAX_UINT32)))
  {
    return EFI_UNSUPPORTED;
  }

  Depth = 0;
  for (Node = FdtNextNode (Fdt, 0, &Depth); Node >= 0; Node = FdtNextNode (Fdt, Node, &Depth)) {
    Type = FdtGetProp (Fdt, Node, "device_type", NULL);
    if ((Depth == 1) && (Type != NULL) && (AsciiStrCmp (Type, "memory") == 0)) {
      break;
    }
  }

  if (Node < 0) {
    Node = FdtAddSubnode (Fdt, 0, "memory");
    if (Node < 0) {
      return EFI_OUT_OF_RESOURCES;
    }

    FdtSetProp (Fdt, Node, "device_type", "memory", sizeof ("memory"));
  }

  Cursor = Reg;
  PutCells (&Cursor, DramBase, Ac);
  PutCells (&Cursor, DramSize, Sc);
  if (FdtSetProp (Fdt, Node, "reg", Reg, (UINT32)((UINTN)Cursor - (UINTN)Reg)) != 0) {
    return EFI_DEVICE_ERROR;
  }

  return EFI_SUCCESS;
}

// Both the SCP at ExitBootServices and PEP0 need the same BOOT0 result.
// The SCP looks up /dram/dram_para00 .. dram_para31 individually.
STATIC
VOID
PublishDramParameters (VOID *Fdt)
{
  CONST SUNXI_BOOT_HEAD *Head = SunxiGetBootHead ();
  INT32 Node = FdtPathOffset (Fdt, "/dram");
  CHAR8 Name[] = "dram_para00";

  if ((Head == NULL) || (Node < 0) || !Head->BootData.DramPara[0]) return;
  for (UINT32 I = 0; I < ARRAY_SIZE (Head->BootData.DramPara); ++I) {
    UINT32 Value = CpuToFdt32 (Head->BootData.DramPara[I]);
    Name[9] = (CHAR8)('0' + I / 10);
    Name[10] = (CHAR8)('0' + I % 10);
    if (FdtSetProp (Fdt, Node, Name, &Value, sizeof (Value)) != 0) {
      DEBUG ((DEBUG_ERROR, "DRAM handoff failed at %a\n", Name));
      return;
    }
  }
}

STATIC
VOID
PublishFdt (
  IN UINT64  DramBase,
  IN UINT64  DramSize
  )
{
  VOID        *Fdt;
  VOID        *Copy;
  UINTN       Pages;
  UINT64      *HobData;
  EFI_STATUS  Status;

  Fdt = SunxiGetFirmwareFdt ();
  if (Fdt == NULL) {
    DEBUG ((DEBUG_ERROR, "%a: no firmware device tree in the FD\n", __func__));
    return;
  }

  Pages = EFI_SIZE_TO_PAGES (FdtTotalSize (Fdt) + FDT_PADDING);
  Copy  = AllocatePages (Pages);
  ASSERT (Copy != NULL);
  if ((Copy == NULL) || (FdtOpenInto (Fdt, Copy, (INT32)EFI_PAGES_TO_SIZE (Pages)) != 0)) {
    return;
  }

  Status = FixupMemoryNode (Copy, DramBase, DramSize);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: /memory fixup failed: %r\n", __func__, Status));
  }

  PublishDramParameters (Copy);
  ReserveFromFdt (Copy);

  HobData = BuildGuidHob (&gFdtHobGuid, sizeof (*HobData));
  ASSERT (HobData != NULL);
  if (HobData != NULL) {
    *HobData = (UINT64)(UINTN)Copy;
  }
}

/**
  A loader may leave the SoC watchdog running so that a hang during
  bring-up resets the board (FEL --keep-watchdog). Restart its count here
  so DXE has a full period to load SunxiWatchdogDxe, which takes over.
**/
STATIC
VOID
FeedWatchdog (
  VOID
  )
{
  CONST CHAR8 *CONST  Compat[] = { "allwinner,wdt-v103", NULL };
  VOID                *Fdt;
  INT32               Node;
  UINT64              Base;

  Fdt = SunxiGetFirmwareFdt ();
  if (Fdt == NULL) {
    return;
  }

  Node = FdtHelperFindCompatible (Fdt, -1, Compat, NULL);
  if ((Node < 0) || EFI_ERROR (FdtHelperGetReg (Fdt, Node, 0, &Base, NULL))) {
    return;
  }

  if ((MmioRead32 ((UINTN)Base + 0x14) & BIT0) != 0) {       // WDT_MODE enable
    MmioWrite32 ((UINTN)Base + 0x0C, (0xA57U << 1) | 1);      // WDT_CTRL restart
    DEBUG ((DEBUG_INFO, "Sunxi: watchdog left running by the loader; restarted\n"));
  }
}

EFI_STATUS
EFIAPI
PlatformPeim (
  VOID
  )
{
  SUNXI_BOOT_INFO  Info;
  SUNXI_BOOT_HEAD  *Head;

  FeedWatchdog ();
  BuildFvHob (PcdGet64 (PcdFvBaseAddress), PcdGet32 (PcdFvSize));

  ZeroMem (&Info, sizeof (Info));
  SunxiGetDramRange (&Info.DramBase, &Info.DramSize);
  Info.BootMedia = SunxiGetBootMedia ();
  Head           = SunxiGetBootHead ();
  if (Head != NULL) {
    Info.StorageType = (UINT32)Head->BootData.StorageType;
    Info.WorkMode    = (UINT32)Head->BootData.WorkMode;
  }

  CopyMem (Info.EntryArgs, mSunxiEntryArgs, sizeof (Info.EntryArgs));
  BuildGuidDataHob (&gSunxiBootInfoHobGuid, &Info, sizeof (Info));

  DEBUG ((
    DEBUG_INFO,
    "Sunxi: booted from %a (storage_type %u, work_mode 0x%x), DRAM %lu MiB @ 0x%lx\n",
    SunxiBootMediaName (Info.BootMedia),
    Info.StorageType,
    Info.WorkMode,
    Info.DramSize >> 20,
    Info.DramBase
    ));

  PublishFdt (Info.DramBase, Info.DramSize);
  return EFI_SUCCESS;
}
