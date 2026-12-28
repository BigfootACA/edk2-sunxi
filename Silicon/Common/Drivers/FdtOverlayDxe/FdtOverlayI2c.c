/** @file
  Lightweight I2C probe helper for FdtOverlayDxe.

  Uses an existing FDT_I2C_BUS_PROTOCOL when the target bus is already active,
  or temporarily enables a disabled Allwinner TWI (allwinner,sunxi-twi-v101)
  controller for hardware probing before any overlay is applied.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtDeviceLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "FdtOverlayProbe.h"

#define TWI_DATA   0x08
#define TWI_CNTR   0x0C
#define TWI_STAT   0x10
#define TWI_CCR    0x14
#define TWI_SRST   0x18
#define TWI_EFR    0x1C

#define CNTR_A_ACK     BIT2
#define CNTR_INT_FLAG  BIT3
#define CNTR_M_STP     BIT4
#define CNTR_M_STA     BIT5
#define CNTR_BUS_EN    BIT6

#define STAT_START       0x08
#define STAT_RESTART     0x10
#define STAT_AW_ACK      0x18
#define STAT_TXD_ACK     0x28
#define STAT_AR_ACK      0x40
#define STAT_RXD_ACK     0x50
#define STAT_RXD_NAK     0x58
#define STAT_IDLE        0xF8

#define TWI_TIMEOUT_US   10000

STATIC
FDT_I2C_BUS_PROTOCOL *
FindExistingI2cBus (
  IN CONST VOID  *BaseFdt,
  IN INT32       BusNode
  )
{
  EFI_HANDLE            *Handles;
  UINTN                 Count;
  UINTN                 Index;
  CHAR8                 TargetPath[128];
  FDT_I2C_BUS_PROTOCOL  *Bus;
  FDT_I2C_BUS_PROTOCOL  *Found;

  if (FdtGetPath ((VOID *)BaseFdt, BusNode, TargetPath, sizeof (TargetPath)) != 0) {
    return NULL;
  }

  Handles = NULL;
  Count   = 0;
  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gFdtI2cBusProtocolGuid, NULL, &Count, &Handles))) {
    return NULL;
  }

  Found = NULL;
  for (Index = 0; Index < Count; Index++) {
    Bus = NULL;
    if (!EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gFdtI2cBusProtocolGuid, (VOID **)&Bus)) &&
        (Bus != NULL) && (Bus->Path != NULL) && (AsciiStrCmp (Bus->Path, TargetPath) == 0))
    {
      Found = Bus;
      break;
    }
  }

  FreePool (Handles);
  return Found;
}

STATIC
VOID
TwiReset (
  IN UINTN   Base,
  IN UINT32  Ccr
  )
{
  UINT32  Step;

  MmioWrite32 (Base + TWI_SRST, 1);
  for (Step = 0; Step < 100 && (MmioRead32 (Base + TWI_SRST) & 1U) != 0; Step++) {
    MicroSecondDelay (10);
  }

  MicroSecondDelay (20);
  MmioWrite32 (Base + TWI_CCR, (Ccr != 0) ? Ccr : 0x59U);
  MmioWrite32 (Base + TWI_EFR, 0);
  MmioWrite32 (Base + TWI_CNTR, CNTR_BUS_EN);
  MicroSecondDelay (20);
}

STATIC
EFI_STATUS
TwiWaitFlag (
  IN  UINTN   Base,
  IN  UINT32  Expected
  )
{
  UINTN   Us;
  UINT32  Stat;

  for (Us = 0; Us < TWI_TIMEOUT_US; Us++) {
    if ((MmioRead32 (Base + TWI_CNTR) & CNTR_INT_FLAG) != 0) {
      Stat = MmioRead32 (Base + TWI_STAT) & 0xFFU;
      return (Stat == Expected) ? EFI_SUCCESS : EFI_DEVICE_ERROR;
    }

    MicroSecondDelay (1);
  }

  return EFI_TIMEOUT;
}

STATIC
VOID
TwiKick (
  IN UINTN   Base,
  IN UINT32  Bits
  )
{
  MmioWrite32 (Base + TWI_CNTR, CNTR_BUS_EN | CNTR_INT_FLAG | Bits);
}

STATIC
VOID
TwiStop (
  IN UINTN   Base,
  IN UINT32  Ccr
  )
{
  UINTN  Us;

  TwiKick (Base, CNTR_M_STP);
  for (Us = 0; Us < TWI_TIMEOUT_US; Us++) {
    if (((MmioRead32 (Base + TWI_CNTR) & CNTR_M_STP) == 0) &&
        ((MmioRead32 (Base + TWI_STAT) & 0xFFU) == STAT_IDLE))
    {
      return;
    }

    MicroSecondDelay (1);
  }

  TwiReset (Base, Ccr);
}

STATIC
EFI_STATUS
TwiDirectTransfer (
  IN  OVERLAY_PROBE_I2C  *Ctx,
  IN  UINT16             Address,
  IN  CONST UINT8        *WriteBuffer OPTIONAL,
  IN  UINTN              WriteLength,
  OUT UINT8              *ReadBuffer OPTIONAL,
  IN  UINTN              ReadLength
  )
{
  UINTN       Base;
  EFI_STATUS  Status;
  UINTN       Index;

  Base = Ctx->TwiBase;
  if ((Address > 0x7F) ||
      ((WriteLength == 0) && (ReadLength == 0)) ||
      ((WriteLength > 0) && (WriteBuffer == NULL)) ||
      ((ReadLength > 0) && (ReadBuffer == NULL)))
  {
    return EFI_INVALID_PARAMETER;
  }

  MmioWrite32 (Base + TWI_EFR, 0);
  TwiKick (Base, CNTR_M_STA);
  Status = TwiWaitFlag (Base, STAT_START);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  if (WriteLength > 0) {
    MmioWrite32 (Base + TWI_DATA, (UINT32)Address << 1);
    TwiKick (Base, 0);
    Status = TwiWaitFlag (Base, STAT_AW_ACK);
    for (Index = 0; !EFI_ERROR (Status) && Index < WriteLength; Index++) {
      MmioWrite32 (Base + TWI_DATA, WriteBuffer[Index]);
      TwiKick (Base, 0);
      Status = TwiWaitFlag (Base, STAT_TXD_ACK);
    }

    if (EFI_ERROR (Status) || (ReadLength == 0)) {
      goto Done;
    }

    TwiKick (Base, CNTR_M_STA);
    Status = TwiWaitFlag (Base, STAT_RESTART);
    if (EFI_ERROR (Status)) {
      goto Done;
    }
  }

  MmioWrite32 (Base + TWI_DATA, ((UINT32)Address << 1) | 1U);
  TwiKick (Base, 0);
  Status = TwiWaitFlag (Base, STAT_AR_ACK);
  for (Index = 0; !EFI_ERROR (Status) && Index < ReadLength; Index++) {
    if (Index + 1 < ReadLength) {
      TwiKick (Base, CNTR_A_ACK);
      Status = TwiWaitFlag (Base, STAT_RXD_ACK);
    } else {
      TwiKick (Base, 0);
      Status = TwiWaitFlag (Base, STAT_RXD_NAK);
    }

    if (!EFI_ERROR (Status)) {
      ReadBuffer[Index] = (UINT8)MmioRead32 (Base + TWI_DATA);
    }
  }

Done:
  TwiStop (Base, Ctx->TwiCcr);
  if (Status == EFI_TIMEOUT) {
    TwiReset (Base, Ctx->TwiCcr);
  }

  return Status;
}

EFI_STATUS
OverlayProbeI2cOpen (
  IN  CONST VOID         *BaseFdt,
  IN  CONST VOID         *Dtbo,
  IN  INT32              ProbeNode,
  OUT OVERLAY_PROBE_I2C  *Ctx
  )
{
  CONST CHAR8             *BusSym;
  CONST CHAR8             *SupplySym;
  CONST CHAR8             *PioSym;
  INT32                   BusNode;
  INT32                   PioNode;
  INT32                   PinctrlNode;
  INT32                   SupplyNode;
  UINT32                  Phandle;
  UINT64                  RegBase;
  UINT64                  InputHz;
  UINT32                  TargetHz;
  FDT_REGULATOR_PROTOCOL  *Supply;
  BOOLEAN                 PinctrlApplied;
  BOOLEAN                 ClocksEnabled;
  EFI_STATUS              Status;

  ZeroMem (Ctx, sizeof (*Ctx));
  Ctx->BaseFdt      = BaseFdt;
  Ctx->Dtbo         = Dtbo;
  Ctx->BusNode      = -1;
  Ctx->PinctrlSleep = -1;
  PinctrlApplied    = FALSE;
  ClocksEnabled     = FALSE;

  BusSym = OverlayGetPropString (Dtbo, ProbeNode, "i2c-bus");
  if (BusSym == NULL) {
    return EFI_NOT_FOUND;
  }

  BusNode = OverlayResolveSymbol (BaseFdt, BusSym);
  if (BusNode < 0) {
    DEBUG ((DEBUG_WARN, "FdtOverlay: i2c-bus symbol \"%a\" not found\n", BusSym));
    return EFI_NOT_FOUND;
  }

  Ctx->BusNode = BusNode;
  Ctx->Bus     = FindExistingI2cBus (BaseFdt, BusNode);
  if (Ctx->Bus != NULL) {
    return EFI_SUCCESS;
  }

  //
  // Bus is not yet registered (disabled in base DTB): temporarily enable an
  // Allwinner TWI controller for probing.
  //
  {
    CONST CHAR8  *Compat;
    INT32        CompatLen = 0;

    Compat = FdtGetProp (BaseFdt, BusNode, "compatible", &CompatLen);
    if ((Compat == NULL) || (CompatLen <= 0) || (FdtStringListContains (Compat, CompatLen, "allwinner,sunxi-twi-v101") != 1)) {
      DEBUG ((DEBUG_WARN, "FdtOverlay: bus \"%a\" has no protocol and is not sunxi-twi-v101\n", BusSym));
      return EFI_UNSUPPORTED;
    }
  }

  if (EFI_ERROR (FdtHelperGetReg (BaseFdt, BusNode, 0, &RegBase, NULL))) {
    return EFI_NOT_FOUND;
  }

  SupplySym = OverlayGetPropString (Dtbo, ProbeNode, "i2c-supply");
  if (SupplySym != NULL) {
    SupplyNode = OverlayResolveSymbol (BaseFdt, SupplySym);
    Phandle    = (SupplyNode >= 0) ? FdtDeviceGetPhandle (BaseFdt, SupplyNode) : 0;
    Supply     = (Phandle != 0) ? FdtDeviceFindProvider (BaseFdt, &gFdtRegulatorProtocolGuid, Phandle) : NULL;
    if (Supply != NULL) {
      Status = Supply->Enable (Supply, TRUE);
      if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_WARN, "FdtOverlay: i2c-supply \"%a\" enable failed: %r\n", SupplySym, Status));
      }
    } else {
      DEBUG ((DEBUG_WARN, "FdtOverlay: i2c-supply \"%a\" not ready\n", SupplySym));
    }
  }

  PinctrlNode       = FdtSubnodeOffset (Dtbo, ProbeNode, "i2c-pinctrl");
  Ctx->PinctrlSleep = FdtSubnodeOffset (Dtbo, ProbeNode, "i2c-pinctrl-sleep");
  if (PinctrlNode >= 0) {
    PioSym       = OverlayGetPropString (Dtbo, ProbeNode, "pio-symbol");
    PioNode      = OverlayResolveSymbol (BaseFdt, (PioSym != NULL) ? PioSym : "pio");
    Phandle      = (PioNode >= 0) ? FdtDeviceGetPhandle (BaseFdt, PioNode) : 0;
    Ctx->Pinctrl = (Phandle != 0) ? FdtDeviceFindProvider (BaseFdt, &gFdtPinctrlProtocolGuid, Phandle) : NULL;
    if ((Ctx->Pinctrl != NULL) && (Ctx->Pinctrl->ApplyNode != NULL)) {
      Status = Ctx->Pinctrl->ApplyNode (Ctx->Pinctrl, Dtbo, PinctrlNode);
      if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_WARN, "FdtOverlay: i2c-pinctrl apply failed: %r\n", Status));
      } else {
        PinctrlApplied = TRUE;
      }
    }
  }

  Status = FdtDeviceEnableClocks (BaseFdt, BusNode, TRUE);
  if (!EFI_ERROR (Status)) {
    ClocksEnabled = TRUE;
    Status        = FdtDeviceSetResets (BaseFdt, BusNode, FALSE);
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "FdtOverlay: failed to enable clocks/resets for \"%a\": %r\n", BusSym, Status));
    if (ClocksEnabled) {
      (VOID)FdtDeviceEnableClocks (BaseFdt, BusNode, FALSE);
    }

    if (PinctrlApplied && (Ctx->Pinctrl != NULL) && (Ctx->Pinctrl->ApplyNode != NULL) && (Ctx->PinctrlSleep >= 0)) {
      (VOID)Ctx->Pinctrl->ApplyNode (Ctx->Pinctrl, Dtbo, Ctx->PinctrlSleep);
    }

    return Status;
  }

  InputHz = 24000000;
  (VOID)FdtDeviceGetClockRate (BaseFdt, BusNode, NULL, &InputHz);
  if (InputHz == 0) {
    InputHz = 24000000;
  }

  TargetHz = 100000;
  (VOID)FdtHelperGetU32 (Dtbo, ProbeNode, "i2c-clock-hz", &TargetHz);
  if (TargetHz == 0) {
    TargetHz = 100000;
  }

  Ctx->TwiBase   = (UINTN)RegBase;
  Ctx->TwiCcr    = OverlayCalcTwiCcr (InputHz, TargetHz);
  Ctx->Temporary = TRUE;
  TwiReset (Ctx->TwiBase, Ctx->TwiCcr);
  return EFI_SUCCESS;
}

EFI_STATUS
OverlayProbeI2cTransfer (
  IN  OVERLAY_PROBE_I2C  *Ctx,
  IN  UINT16             Address,
  IN  CONST UINT8        *WriteBuffer OPTIONAL,
  IN  UINTN              WriteLength,
  OUT UINT8              *ReadBuffer OPTIONAL,
  IN  UINTN              ReadLength
  )
{
  if (Ctx->Bus != NULL) {
    return Ctx->Bus->Transfer (Ctx->Bus, Address, WriteBuffer, WriteLength, ReadBuffer, ReadLength);
  }

  if (!Ctx->Temporary) {
    return EFI_NOT_READY;
  }

  return TwiDirectTransfer (Ctx, Address, WriteBuffer, WriteLength, ReadBuffer, ReadLength);
}

VOID
OverlayProbeI2cClose (
  IN OUT OVERLAY_PROBE_I2C  *Ctx,
  IN     BOOLEAN            KeepClocks
  )
{
  if (!Ctx->Temporary) {
    return;
  }

  //
  // Clear BUS_EN so SunxiTwiDxe treats the controller as fresh when it brings
  // up newly overlaid TWI nodes with their exact DT clock-frequency.
  //
  MmioWrite32 (Ctx->TwiBase + TWI_CNTR, 0);

  if (!KeepClocks) {
    (VOID)FdtDeviceSetResets (Ctx->BaseFdt, Ctx->BusNode, TRUE);
    (VOID)FdtDeviceEnableClocks (Ctx->BaseFdt, Ctx->BusNode, FALSE);
    if ((Ctx->Pinctrl != NULL) && (Ctx->Pinctrl->ApplyNode != NULL) && (Ctx->PinctrlSleep >= 0)) {
      (VOID)Ctx->Pinctrl->ApplyNode (Ctx->Pinctrl, Ctx->Dtbo, Ctx->PinctrlSleep);
    }
  }

  Ctx->Temporary = FALSE;
}
