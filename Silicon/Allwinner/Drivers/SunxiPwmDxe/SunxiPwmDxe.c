/** @file
  Allwinner PWM: start every "pwm-fan" at its highest cooling level before
  the OS takes over. Windows' sunxi_pwm_fan only adjusts a fan already
  running, and nothing else cools the SoC until it loads.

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

#define PWM_SOURCE_HZ        24000000ULL
#define PWM_CHANNELS         10
#define PWM_PCCR(Pair)       (0x20 + (Pair) * 4)
#define PWM_PCCR_SRC_MASK    (3U << 7)
#define PWM_PCCR_DIV_MASK    0xFU
#define PWM_PCGR             0x40
#define PWM_PER              0x80
#define PWM_PCR(Ch)          (0x100 + (Ch) * 0x40)
#define PWM_PPR(Ch)          (0x104 + (Ch) * 0x40)
#define PWM_PCR_PRESCALE     0xFFU
#define PWM_PCR_ACT_HIGH     BIT8
#define PWM_PCR_PULSE_MODE   BIT9
#define PWM_PCR_PERIOD_BUSY  BIT11
#define PWM_POLARITY_INVERTED  BIT0

STATIC CONST CHAR8 *CONST  mFanCompatible[] = { "pwm-fan", NULL };
STATIC CONST CHAR8 *CONST  mPwmCompatible[] = {
  "allwinner,sunxi-pwm-v203",
  "allwinner,sunxi-pwm-v204",
  NULL
};

#define PWM_PATH_MAX         160

typedef struct {
  CHAR8     FanPath[PWM_PATH_MAX];
  CHAR8     ControllerPath[PWM_PATH_MAX];
  CHAR8     ChannelPath[PWM_PATH_MAX];    // the "sunxi-pwms" child carrying the pinctrl
  UINT32    Index;                        // channel number within the controller
  UINT64    PeriodNs;
  BOOLEAN   Inverted;
  UINT32    DutyPermille;
} PWM_FAN;

STATIC
BOOLEAN
IsCompatible (
  IN CONST VOID           *Fdt,
  IN INT32                Node,
  IN CONST CHAR8 *CONST   *List
  )
{
  CONST CHAR8 *Strings, *Entry;
  INT32 Length;
  UINTN Index;

  Strings = FdtGetProp (Fdt, Node, "compatible", &Length);
  if ((Strings == NULL) || (Length <= 0)) return FALSE;
  for (Entry = Strings; Entry < Strings + Length; Entry += AsciiStrSize (Entry)) {
    for (Index = 0; List[Index] != NULL; Index++) {
      if (AsciiStrCmp (Entry, List[Index]) == 0) return TRUE;
    }
  }
  return FALSE;
}

//
// Divider (2^M, M <= 8), prescale (1..256) and count for PeriodNs at the
// 24 MHz source; FALSE when the period is not representable.
//
STATIC
BOOLEAN
PwmTiming (
  IN  UINT64  PeriodNs,
  OUT UINT32  *DivM,
  OUT UINT32  *Prescale,
  OUT UINT32  *Cycles
  )
{
  UINT64 Ticks = DivU64x32 (MultU64x64 (PWM_SOURCE_HZ, PeriodNs), 1000000000U);
  UINT32 M, K;

  for (M = 0; M <= 8; M++) {
    for (K = 1; K <= 256; K++) {
      UINT64 Count = DivU64x32 (Ticks, (1U << M) * K);
      if ((Count >= 2) && (Count <= 0x10000)) {
        *DivM = M;
        *Prescale = K;
        *Cycles = (UINT32)Count;
        return TRUE;
      }
    }
  }
  return FALSE;
}

STATIC
VOID
PwmFanStart (
  IN PWM_FAN     *Fan,
  IN CONST VOID  *Fdt
  )
{
  UINT64      Base;
  UINT32      DivM, Prescale, Cycles, Active, Pair, Value, Wait;
  INT32       FanNode, ControllerNode, ChannelNode;
  EFI_STATUS  Status;

  FanNode        = FdtPathOffset (Fdt, Fan->FanPath);
  ControllerNode = FdtPathOffset (Fdt, Fan->ControllerPath);
  ChannelNode    = FdtPathOffset (Fdt, Fan->ChannelPath);
  if ((FanNode < 0) || (ControllerNode < 0) || (ChannelNode < 0)) {
    DEBUG ((DEBUG_ERROR, "%a: %a: FDT node vanished\n", __func__, Fan->FanPath));
    return;
  }

  if (EFI_ERROR (FdtHelperGetReg (Fdt, ControllerNode, 0, &Base, NULL)) ||
      !PwmTiming (Fan->PeriodNs, &DivM, &Prescale, &Cycles))
  {
    DEBUG ((DEBUG_ERROR, "%a: %a: controller or period %lu ns unusable\n", __func__,
      FdtGetName ((VOID *)Fdt, FanNode, NULL), Fan->PeriodNs));
    return;
  }

  Status = FdtDeviceEnable (Fdt, FanNode);              // fan-supply
  if (!EFI_ERROR (Status)) Status = FdtDeviceEnable (Fdt, ControllerNode);
  if (!EFI_ERROR (Status)) Status = FdtDeviceSetPinctrlState (Fdt, ChannelNode, "active");
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: %a: power / clock / pinmux: %r\n", __func__, FdtGetName ((VOID *)Fdt, FanNode, NULL), Status));
    return;
  }

  Pair = Fan->Index / 2;
  Value = MmioRead32 (Base + PWM_PCCR (Pair));
  Value &= ~(PWM_PCCR_SRC_MASK | PWM_PCCR_DIV_MASK);
  MmioWrite32 (Base + PWM_PCCR (Pair), Value | DivM);   // 24 MHz / 2^M
  MmioOr32 (Base + PWM_PCGR, 1U << Fan->Index);         // gating pass
  MmioAnd32 (Base + PWM_PCGR, ~(1U << (16 + Fan->Index)));

  Value = MmioRead32 (Base + PWM_PCR (Fan->Index));
  Value &= ~(PWM_PCR_PRESCALE | PWM_PCR_ACT_HIGH | PWM_PCR_PULSE_MODE);
  Value |= (Prescale - 1);
  if (!Fan->Inverted) Value |= PWM_PCR_ACT_HIGH;
  MmioWrite32 (Base + PWM_PCR (Fan->Index), Value);

  Active = (UINT32)DivU64x32 (MultU64x32 (Cycles, Fan->DutyPermille), 1000);
  if (Active > 0xFFFF) Active = 0xFFFF;
  for (Wait = 0; (Wait < 1000) && ((MmioRead32 (Base + PWM_PCR (Fan->Index)) & PWM_PCR_PERIOD_BUSY) != 0); Wait++) {
  }
  MmioWrite32 (Base + PWM_PPR (Fan->Index), ((Cycles - 1) << 16) | Active);
  MmioOr32 (Base + PWM_PER, 1U << Fan->Index);

  DEBUG ((DEBUG_INFO, "%a: %a on %a channel %u: %lu ns, duty %u/1000, 24 MHz / %u / %u, %u counts\n", __func__,
    FdtGetName ((VOID *)Fdt, FanNode, NULL), FdtGetName ((VOID *)Fdt, ControllerNode, NULL), Fan->Index, Fan->PeriodNs,
    Fan->DutyPermille, 1U << DivM, Prescale, Cycles));
}

STATIC
VOID
EFIAPI
PwmChannelReady (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN VOID        *Context
  )
{
  PwmFanStart ((PWM_FAN *)Context, Fdt);
  FreePool (Context);
}

STATIC
VOID
EFIAPI
PwmControllerReady (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN VOID        *Context
  )
{
  PWM_FAN  *Fan = Context;
  INT32    ChannelNode;

  ChannelNode = FdtPathOffset (Fdt, Fan->ChannelPath);
  if (ChannelNode < 0) {
    FreePool (Fan);
    return;
  }

  FdtDeviceWhenReady (Fdt, ChannelNode, PwmChannelReady, Fan);
}

STATIC
VOID
EFIAPI
PwmFanReady (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN VOID        *Context
  )
{
  PWM_FAN  *Fan = Context;
  INT32    ControllerNode;

  ControllerNode = FdtPathOffset (Fdt, Fan->ControllerPath);
  if (ControllerNode < 0) {
    FreePool (Fan);
    return;
  }

  FdtDeviceWhenReady (Fdt, ControllerNode, PwmControllerReady, Fan);
}

//
// Fill Fan from a pwm-fan node: pwms = <&controller channel period flags>,
// the channel's child from the controller's "sunxi-pwms" list, and the
// duty from the highest "cooling-levels" entry (out of 255).
//
STATIC
BOOLEAN
PwmFanParse (
  IN  CONST VOID  *Fdt,
  IN  INT32       Node,
  OUT PWM_FAN     *Fan
  )
{
  CONST UINT32 *Pwms, *Children, *Levels;
  INT32 Length, ChildLength, LevelLength, Index;
  INT32 Controller, Channel;
  UINT32 Highest = 255;

  Pwms = FdtGetProp (Fdt, Node, "pwms", &Length);
  if ((Pwms == NULL) || (Length < (INT32)(3 * sizeof (UINT32)))) return FALSE;
  Controller      = FdtNodeOffsetByPhandle (Fdt, Fdt32ToCpu (Pwms[0]));
  Fan->Index      = Fdt32ToCpu (Pwms[1]);
  Fan->PeriodNs   = Fdt32ToCpu (Pwms[2]);
  Fan->Inverted   = (Length >= (INT32)(4 * sizeof (UINT32))) && ((Fdt32ToCpu (Pwms[3]) & PWM_POLARITY_INVERTED) != 0);
  if ((Controller < 0) || !IsCompatible (Fdt, Controller, mPwmCompatible) ||
      !FdtHelperIsAvailable (Fdt, Controller) || (Fan->Index >= PWM_CHANNELS))
  {
    return FALSE;
  }

  Children = FdtGetProp (Fdt, Controller, "sunxi-pwms", &ChildLength);
  if ((Children == NULL) || ((UINT32)ChildLength < (Fan->Index + 1) * sizeof (UINT32))) return FALSE;
  Channel = FdtNodeOffsetByPhandle (Fdt, Fdt32ToCpu (Children[Fan->Index]));
  if (Channel < 0) return FALSE;

  if ((FdtGetPath ((VOID *)Fdt, Node, Fan->FanPath, sizeof (Fan->FanPath)) != 0) ||
      (FdtGetPath ((VOID *)Fdt, Controller, Fan->ControllerPath, sizeof (Fan->ControllerPath)) != 0) ||
      (FdtGetPath ((VOID *)Fdt, Channel, Fan->ChannelPath, sizeof (Fan->ChannelPath)) != 0))
  {
    return FALSE;
  }

  Levels = FdtGetProp (Fdt, Node, "cooling-levels", &LevelLength);
  if ((Levels != NULL) && (LevelLength >= (INT32)sizeof (UINT32))) {
    Highest = 0;
    for (Index = 0; Index < LevelLength / (INT32)sizeof (UINT32); Index++) {
      Highest = MAX (Highest, Fdt32ToCpu (Levels[Index]));
    }
    if ((Highest == 0) || (Highest > 255)) Highest = 255;
  }
  Fan->DutyPermille = (Highest * 1000 + 254) / 255;
  return TRUE;
}

EFI_STATUS
EFIAPI
SunxiPwmDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  CONST VOID *Fdt;
  PWM_FAN *Fan;
  INT32 Node;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) return EFI_NOT_FOUND;

  for (Node = FdtHelperFindCompatible (Fdt, -1, mFanCompatible, NULL);
       Node >= 0;
       Node = FdtHelperFindCompatible (Fdt, Node, mFanCompatible, NULL))
  {
    Fan = AllocateZeroPool (sizeof (*Fan));
    if (Fan == NULL) return EFI_OUT_OF_RESOURCES;
    if (!PwmFanParse (Fdt, Node, Fan)) {
      DEBUG ((DEBUG_WARN, "%a: %a: pwms not usable; fan left alone\n", __func__, FdtGetName ((VOID *)Fdt, Node, NULL)));
      FreePool (Fan);
      continue;
    }
    FdtDeviceWhenReady (Fdt, Node, PwmFanReady, Fan);
  }
  return EFI_SUCCESS;
}
