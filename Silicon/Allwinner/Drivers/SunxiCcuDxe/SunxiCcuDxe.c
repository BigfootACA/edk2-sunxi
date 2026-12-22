/** @file
  Allwinner CCU: clock and reset provider for the device tree.

  For every CCU descriptor of the SoC (SunxiCcuDataLib) whose compatible is
  present and enabled in the device tree, installs FDT_CLOCK_PROTOCOL and
  FDT_RESET_PROTOCOL tagged with the node's phandle. Specifiers are a single
  cell: the dt-bindings clock/reset ID.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtDeviceLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/SunxiCcuDataLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define OSC24M_HZ  24000000ULL
#define OSC32K_HZ  32768ULL
#define MAX_DEPTH  8

typedef struct {
  FDT_CLOCK_PROTOCOL      Clock;
  FDT_RESET_PROTOCOL      Reset;
  UINTN                   Base;
  CONST SUNXI_CCU_DESC    *Desc;
} SUNXI_CCU;

#define CCU_FROM_CLOCK(a)  BASE_CR (a, SUNXI_CCU, Clock)
#define CCU_FROM_RESET(a)  BASE_CR (a, SUNXI_CCU, Reset)

STATIC
CONST SUNXI_CLK *
FindClock (
  IN SUNXI_CCU  *Ccu,
  IN UINT32     Id
  )
{
  UINTN  Index;

  for (Index = 0; Index < Ccu->Desc->ClockCount; Index++) {
    if (Ccu->Desc->Clocks[Index].Id == Id) {
      return &Ccu->Desc->Clocks[Index];
    }
  }

  return NULL;
}

STATIC
UINT32
Field (
  IN UINT32  Value,
  IN UINT8   Shift,
  IN UINT8   Width
  )
{
  return (Width == 0) ? 0 : (Value >> Shift) & ((1U << Width) - 1);
}

STATIC
UINT64
ClockRate (
  IN SUNXI_CCU  *Ccu,
  IN UINT32     Id,
  IN UINTN      Depth
  )
{
  CONST SUNXI_CLK  *Clk;
  UINT32           Reg;
  UINT32           Mux;
  UINT64           Rate;

  switch (Id) {
    case SUNXI_CLK_OSC24M:
      return OSC24M_HZ;
    case SUNXI_CLK_OSC32K:
      return OSC32K_HZ;
    case SUNXI_CLK_IOSC:
    case SUNXI_CLK_NONE:
      return 0;
  }

  Clk = FindClock (Ccu, Id);
  if ((Clk == NULL) || (Depth > MAX_DEPTH)) {
    return 0;
  }

  switch (Clk->Type) {
    case SunxiClkFixed:
      return Clk->Rate;

    case SunxiClkGate:
      return ClockRate (Ccu, Clk->Parent, Depth + 1);

    case SunxiClkPllOut:
      Reg = MmioRead32 (Ccu->Base + Clk->Reg);
      if ((Reg & Clk->Gate) == 0) {
        return 0;
      }

      Rate = MultU64x32 (OSC24M_HZ, Field (Reg, Clk->NShift, Clk->NWidth) + 1);
      Rate = DivU64x32 (Rate, Field (Reg, Clk->MuxShift, Clk->MuxWidth) + 1);
      Rate = DivU64x32 (Rate, Field (Reg, Clk->MShift, Clk->MWidth) + 1);
      return DivU64x32 (Rate, (UINT32)Clk->Rate);

    case SunxiClkMod:
      Reg = MmioRead32 (Ccu->Base + Clk->Reg);
      Mux = Field (Reg, Clk->MuxShift, Clk->MuxWidth);
      if (Mux >= Clk->ParentCount) {
        return 0;
      }

      Rate = ClockRate (Ccu, Clk->Parents[Mux], Depth + 1);
      Rate = DivU64x32 (Rate, Field (Reg, Clk->MShift, Clk->MWidth) + 1);
      Rate = DivU64x32 (Rate, Field (Reg, Clk->NShift, Clk->NWidth) + 1);
      return Rate;
  }

  return 0;
}

STATIC
EFI_STATUS
LookupClock (
  IN  FDT_CLOCK_PROTOCOL  *This,
  IN  CONST UINT32        *Cells,
  IN  UINT32              CellCount,
  OUT SUNXI_CCU           **Ccu,
  OUT CONST SUNXI_CLK     **Clk
  )
{
  if (CellCount != 1) {
    return EFI_INVALID_PARAMETER;
  }

  *Ccu = CCU_FROM_CLOCK (This);
  *Clk = FindClock (*Ccu, Cells[0]);
  if (*Clk == NULL) {
    DEBUG ((DEBUG_ERROR, "%a: %a: clock %u not in the table\n", __func__, (*Ccu)->Desc->Compatible, Cells[0]));
    return EFI_UNSUPPORTED;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
CcuClockEnable (
  IN FDT_CLOCK_PROTOCOL  *This,
  IN CONST UINT32        *Cells,
  IN UINT32              CellCount,
  IN BOOLEAN             Enable
  )
{
  SUNXI_CCU        *Ccu;
  CONST SUNXI_CLK  *Clk;
  EFI_STATUS       Status;
  UINT32           Reg;

  Status = LookupClock (This, Cells, CellCount, &Ccu, &Clk);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (Clk->Type == SunxiClkPllOut) {
    //
    // PLLs belong to the firmware that set them up; never toggled here.
    // Device nodes list them as candidate parents ("pll_periph"); one that
    // is off reports 0 Hz and is simply never chosen by SetRate.
    //
    if (Enable && (ClockRate (Ccu, Clk->Id, 0) == 0)) {
      DEBUG ((DEBUG_VERBOSE, "%a: %a: PLL output %u is off\n", __func__, Ccu->Desc->Compatible, Clk->Id));
    }

    return EFI_SUCCESS;
  }

  if ((Clk->Type == SunxiClkFixed) || (Clk->Gate == 0)) {
    return EFI_SUCCESS;
  }

  if ((Clk->Flags & SUNXI_CLK_F_GATE_INVERTED) != 0) {
    Enable = !Enable;
  }

  if (Clk->KeyReg != 0) {
    MmioWrite32 (Ccu->Base + Clk->KeyReg, (MmioRead32 (Ccu->Base + Clk->KeyReg) & ~0xFFFFU) | (Clk->Key & 0xFFFF));
    Reg = MmioRead32 (Ccu->Base + Clk->Reg);
  } else {
    Reg = MmioRead32 (Ccu->Base + Clk->Reg) | Clk->Key;
  }

  Reg = Enable ? (Reg | Clk->Gate) : (Reg & ~Clk->Gate);

  MmioWrite32 (Ccu->Base + Clk->Reg, Reg);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
CcuClockGetRate (
  IN  FDT_CLOCK_PROTOCOL  *This,
  IN  CONST UINT32        *Cells,
  IN  UINT32              CellCount,
  OUT UINT64              *Rate
  )
{
  SUNXI_CCU        *Ccu;
  CONST SUNXI_CLK  *Clk;
  EFI_STATUS       Status;

  Status = LookupClock (This, Cells, CellCount, &Ccu, &Clk);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  *Rate = ClockRate (Ccu, Clk->Id, 0);
  return (*Rate != 0) ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

STATIC
EFI_STATUS
EFIAPI
CcuClockSetRate (
  IN FDT_CLOCK_PROTOCOL  *This,
  IN CONST UINT32        *Cells,
  IN UINT32              CellCount,
  IN UINT64              Rate
  )
{
  SUNXI_CCU        *Ccu;
  CONST SUNXI_CLK  *Clk;
  EFI_STATUS       Status;
  UINT32           Parent;
  UINT32           M;
  UINT32           N;
  UINT32           MaxM;
  UINT32           MaxN;
  UINT64           ParentRate;
  UINT64           Candidate;
  UINT64           Best;
  UINT32           BestParent;
  UINT32           BestM;
  UINT32           BestN;
  UINT32           Reg;
  UINT32           Mask;

  Status = LookupClock (This, Cells, CellCount, &Ccu, &Clk);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (Clk->Type != SunxiClkMod) {
    return (ClockRate (Ccu, Clk->Id, 0) == Rate) ? EFI_SUCCESS : EFI_UNSUPPORTED;
  }

  //
  // Highest rate not above the request, over every parent and divider.
  //
  MaxM       = (Clk->MWidth != 0) ? (1U << Clk->MWidth) : 1;
  MaxN       = (Clk->NWidth != 0) ? (1U << Clk->NWidth) : 1;
  Best       = 0;
  BestParent = 0;
  BestM      = 1;
  BestN      = 1;
  for (Parent = 0; Parent < Clk->ParentCount; Parent++) {
    ParentRate = ClockRate (Ccu, Clk->Parents[Parent], 1);
    if (ParentRate == 0) {
      continue;
    }

    for (N = 1; N <= MaxN; N++) {
      for (M = 1; M <= MaxM; M++) {
        Candidate = DivU64x32 (DivU64x32 (ParentRate, N), M);
        if ((Candidate <= Rate) && (Candidate > Best)) {
          Best       = Candidate;
          BestParent = Parent;
          BestM      = M;
          BestN      = N;
        }
      }
    }
  }

  if (Best == 0) {
    return EFI_UNSUPPORTED;
  }

  Mask = (((1U << Clk->MuxWidth) - 1) << Clk->MuxShift);
  Reg  = (BestParent << Clk->MuxShift);
  if (Clk->MWidth != 0) {
    Mask |= ((1U << Clk->MWidth) - 1) << Clk->MShift;
    Reg  |= (BestM - 1) << Clk->MShift;
  }

  if (Clk->NWidth != 0) {
    Mask |= ((1U << Clk->NWidth) - 1) << Clk->NShift;
    Reg  |= (BestN - 1) << Clk->NShift;
  }

  MmioWrite32 (Ccu->Base + Clk->Reg, (MmioRead32 (Ccu->Base + Clk->Reg) & ~Mask) | Reg | Clk->Key);
  DEBUG ((DEBUG_VERBOSE, "%a: clock %u: %lu Hz (asked %lu)\n", __func__, Clk->Id, Best, Rate));
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
CcuResetSet (
  IN FDT_RESET_PROTOCOL  *This,
  IN CONST UINT32        *Cells,
  IN UINT32              CellCount,
  IN BOOLEAN             Assert
  )
{
  SUNXI_CCU  *Ccu;
  UINTN      Index;

  if (CellCount != 1) {
    return EFI_INVALID_PARAMETER;
  }

  Ccu = CCU_FROM_RESET (This);
  for (Index = 0; Index < Ccu->Desc->ResetCount; Index++) {
    if (Ccu->Desc->Resets[Index].Id == Cells[0]) {
      if (Assert) {
        MmioAnd32 (Ccu->Base + Ccu->Desc->Resets[Index].Reg, ~Ccu->Desc->Resets[Index].Mask);
      } else {
        MmioOr32 (Ccu->Base + Ccu->Desc->Resets[Index].Reg, Ccu->Desc->Resets[Index].Mask);
      }

      return EFI_SUCCESS;
    }
  }

  DEBUG ((DEBUG_ERROR, "%a: %a: reset %u not in the table\n", __func__, Ccu->Desc->Compatible, Cells[0]));
  return EFI_UNSUPPORTED;
}

EFI_STATUS
EFIAPI
SunxiCcuDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  VOID                  *Fdt;
  CONST SUNXI_CCU_DESC  *Desc;
  UINTN                 Count;
  UINTN                 Index;
  INT32                 Node;
  UINT64                Base;
  UINT32                Phandle;
  SUNXI_CCU             *Ccu;
  EFI_HANDLE            Handle;
  EFI_STATUS            Status;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    return EFI_NOT_FOUND;
  }

  Desc = SunxiCcuGetDescriptors (&Count);
  for (Index = 0; Index < Count; Index++) {
    Node = FdtNodeOffsetByCompatible (Fdt, -1, Desc[Index].Compatible);
    if ((Node < 0) || !FdtHelperIsAvailable (Fdt, Node)) {
      continue;
    }

    Phandle = FdtDeviceGetPhandle (Fdt, Node);
    if ((Phandle == 0) || EFI_ERROR (FdtHelperGetReg (Fdt, Node, 0, &Base, NULL))) {
      DEBUG ((DEBUG_ERROR, "%a: %a: no phandle or reg\n", __func__, Desc[Index].Compatible));
      continue;
    }

    Ccu = AllocateZeroPool (sizeof (*Ccu));
    if (Ccu == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }

    Ccu->Base                   = (UINTN)Base;
    Ccu->Desc                   = &Desc[Index];
    Ccu->Clock.Header.Revision  = FDT_PROVIDER_REVISION;
    Ccu->Clock.Header.Phandle   = Phandle;
    Ccu->Clock.Enable           = CcuClockEnable;
    Ccu->Clock.GetRate          = CcuClockGetRate;
    Ccu->Clock.SetRate          = CcuClockSetRate;
    Ccu->Reset.Header.Revision  = FDT_PROVIDER_REVISION;
    Ccu->Reset.Header.Phandle   = Phandle;
    Ccu->Reset.Set              = CcuResetSet;

    Handle = NULL;
    Status = gBS->InstallMultipleProtocolInterfaces (
                    &Handle,
                    &gFdtClockProtocolGuid,
                    &Ccu->Clock,
                    &gFdtResetProtocolGuid,
                    &Ccu->Reset,
                    NULL
                    );
    if (EFI_ERROR (Status)) {
      FreePool (Ccu);
      return Status;
    }

    DEBUG ((DEBUG_INFO, "%a: %a @ 0x%lx (phandle 0x%x, %u clocks, %u resets)\n",
      __func__, Desc[Index].Compatible, Base, Phandle, Desc[Index].ClockCount, Desc[Index].ResetCount));
    DEBUG_CODE_BEGIN ();
    UINTN  Clk;
    for (Clk = 0; Clk < Desc[Index].ClockCount; Clk++) {
      if (Desc[Index].Clocks[Clk].Type == SunxiClkPllOut) {
        DEBUG ((DEBUG_INFO, "  clock %u (PLL @ 0x%x): %lu Hz\n", Desc[Index].Clocks[Clk].Id,
          Desc[Index].Clocks[Clk].Reg, ClockRate (Ccu, Desc[Index].Clocks[Clk].Id, 0)));
      }
    }

    DEBUG_CODE_END ();
  }

  return EFI_SUCCESS;
}
