/** @file
  Allwinner TWI (I2C) host, legacy byte engine, polled. Produces
  FDT_I2C_BUS_PROTOCOL for every enabled "allwinner,sunxi-twi-v101" node.

  Register layout: A733 UM 18.x TWI and the vendor BSP (drivers/twi/
  twi-sunxi.c): INT_FLAG is cleared by writing 1 with M_STA/M_STP clear.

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
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>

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

#define TIMEOUT_US  10000

STATIC CONST CHAR8 *CONST  mCompatibles[] = {
  "allwinner,sunxi-twi-v101",
  NULL
};

typedef struct {
  FDT_I2C_BUS_PROTOCOL    Bus;
  UINTN                   Base;
  CHAR8                   Path[128];
} SUNXI_TWI;

#define TWI_FROM_BUS(a)  BASE_CR (a, SUNXI_TWI, Bus)

STATIC
EFI_STATUS
WaitFlag (
  IN  SUNXI_TWI  *Twi,
  IN  UINT32     Expected,
  OUT UINT32     *Stat OPTIONAL
  )
{
  UINTN   Us;
  UINT32  Value;

  for (Us = 0; Us < TIMEOUT_US; Us++) {
    if ((MmioRead32 (Twi->Base + TWI_CNTR) & CNTR_INT_FLAG) != 0) {
      Value = MmioRead32 (Twi->Base + TWI_STAT) & 0xFF;
      if (Stat != NULL) {
        *Stat = Value;
      }

      return (Value == Expected) ? EFI_SUCCESS : EFI_DEVICE_ERROR;
    }

    MicroSecondDelay (1);
  }

  return EFI_TIMEOUT;
}

/**
  Continue the engine: clear INT_FLAG, optionally with START/STOP/ACK.
**/
STATIC
VOID
Kick (
  IN SUNXI_TWI  *Twi,
  IN UINT32     Bits
  )
{
  MmioWrite32 (Twi->Base + TWI_CNTR, CNTR_BUS_EN | CNTR_INT_FLAG | Bits);
}

STATIC
VOID
Stop (
  IN SUNXI_TWI  *Twi
  )
{
  UINTN  Us;

  Kick (Twi, CNTR_M_STP);
  for (Us = 0; Us < TIMEOUT_US; Us++) {
    if (((MmioRead32 (Twi->Base + TWI_CNTR) & CNTR_M_STP) == 0) &&
        ((MmioRead32 (Twi->Base + TWI_STAT) & 0xFF) == STAT_IDLE))
    {
      return;
    }

    MicroSecondDelay (1);
  }

  DEBUG ((DEBUG_ERROR, "SunxiTwi: STOP timeout, soft reset\n"));
  MmioWrite32 (Twi->Base + TWI_SRST, 1);
}

STATIC
EFI_STATUS
EFIAPI
TwiTransfer (
  IN  FDT_I2C_BUS_PROTOCOL  *This,
  IN  UINT16                Address,
  IN  CONST UINT8           *WriteBuffer OPTIONAL,
  IN  UINTN                 WriteLength,
  OUT UINT8                 *ReadBuffer OPTIONAL,
  IN  UINTN                 ReadLength
  )
{
  SUNXI_TWI   *Twi;
  EFI_STATUS  Status;
  UINT32      Stat;
  UINTN       Index;

  Twi  = TWI_FROM_BUS (This);
  Stat = 0;
  if ((Address > 0x7F) || ((WriteLength == 0) && (ReadLength == 0))) {
    return EFI_INVALID_PARAMETER;
  }

  MmioWrite32 (Twi->Base + TWI_EFR, 0);
  Kick (Twi, CNTR_M_STA);
  Status = WaitFlag (Twi, STAT_START, &Stat);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  if (WriteLength > 0) {
    MmioWrite32 (Twi->Base + TWI_DATA, (UINT32)Address << 1);
    Kick (Twi, 0);
    Status = WaitFlag (Twi, STAT_AW_ACK, &Stat);
    for (Index = 0; !EFI_ERROR (Status) && Index < WriteLength; Index++) {
      MmioWrite32 (Twi->Base + TWI_DATA, WriteBuffer[Index]);
      Kick (Twi, 0);
      Status = WaitFlag (Twi, STAT_TXD_ACK, &Stat);
    }

    if (EFI_ERROR (Status) || (ReadLength == 0)) {
      goto Done;
    }

    Kick (Twi, CNTR_M_STA);
    Status = WaitFlag (Twi, STAT_RESTART, &Stat);
    if (EFI_ERROR (Status)) {
      goto Done;
    }
  }

  MmioWrite32 (Twi->Base + TWI_DATA, ((UINT32)Address << 1) | 1);
  Kick (Twi, 0);
  Status = WaitFlag (Twi, STAT_AR_ACK, &Stat);
  for (Index = 0; !EFI_ERROR (Status) && Index < ReadLength; Index++) {
    if (Index + 1 < ReadLength) {
      Kick (Twi, CNTR_A_ACK);
      Status = WaitFlag (Twi, STAT_RXD_ACK, &Stat);
    } else {
      Kick (Twi, 0);
      Status = WaitFlag (Twi, STAT_RXD_NAK, &Stat);
    }

    if (!EFI_ERROR (Status)) {
      ReadBuffer[Index] = (UINT8)MmioRead32 (Twi->Base + TWI_DATA);
    }
  }

Done:
  Stop (Twi);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: %a addr 0x%x: %r (stat 0x%x)\n", __func__, Twi->Path, Address, Status, Stat));
  }

  return Status;
}

STATIC
VOID
EFIAPI
TwiReady (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN VOID        *Context
  )
{
  SUNXI_TWI   *Twi;
  UINT64      Base;
  EFI_HANDLE  Handle;
  EFI_STATUS  Status;
  BOOLEAN     Fresh;

  if (EFI_ERROR (FdtHelperGetReg (Fdt, Node, 0, &Base, NULL))) {
    return;
  }

  Status = FdtDeviceEnable (Fdt, Node);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: enable failed: %r\n", __func__, Status));
    return;
  }

  Twi = AllocateZeroPool (sizeof (*Twi));
  if (Twi == NULL) {
    return;
  }

  Twi->Base                 = (UINTN)Base;
  Twi->Bus.Header.Revision  = FDT_PROVIDER_REVISION;
  Twi->Bus.Header.Phandle   = FdtDeviceGetPhandle (Fdt, Node);
  Twi->Bus.Path             = Twi->Path;
  Twi->Bus.Transfer         = TwiTransfer;
  FdtGetPath ((VOID *)Fdt, Node, Twi->Path, sizeof (Twi->Path));

  //
  // BOOT0/FES1 leave the bus enabled with the clock divider set for the
  // PMIC; keep their CCR. Only enable the bus if it is not, and set the
  // divider then: after a reset it may be 0x80, which is 24 MHz / 10.
  //
  Fresh = (MmioRead32 (Twi->Base + TWI_CNTR) & CNTR_BUS_EN) == 0;
  if (Fresh) {
    MmioWrite32 (Twi->Base + TWI_SRST, 1);
    MicroSecondDelay (10);
    MmioWrite32 (Twi->Base + TWI_CNTR, CNTR_BUS_EN);
  }

  if (Fresh || (MmioRead32 (Twi->Base + TWI_CCR) == 0)) {
    UINT64  InputHz = 24000000;
    UINT32  TargetHz = 100000;
    UINT32  BestCcr = (5 << 3) | 0;
    UINT64  BestRate = 0;

    (void)FdtDeviceGetClockRate (Fdt, Node, NULL, &InputHz);
    if (InputHz == 0) {
      InputHz = 24000000;
    }

    (void)FdtHelperGetU32 (Fdt, Node, "clock-frequency", &TargetHz);
    if (TargetHz == 0) {
      TargetHz = 100000;
    }

    for (UINT32 n = 0; n < 8; n++) {
      for (UINT32 m = 0; m < 16; m++) {
        UINT64  Rate = InputHz / (10ULL * (m + 1) * (1ULL << n));
        if ((Rate <= TargetHz) && (Rate > BestRate)) {
          BestRate = Rate;
          BestCcr  = (m << 3) | n;
        }
      }
    }

    MmioWrite32 (Twi->Base + TWI_CCR, BestCcr);
  }

  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (&Handle, &gFdtI2cBusProtocolGuid, &Twi->Bus, NULL);
  DEBUG ((DEBUG_INFO, "%a: %a @ 0x%lx (CCR 0x%x): %r\n", __func__, Twi->Path, Base,
    MmioRead32 (Twi->Base + TWI_CCR), Status));
}

#define MAX_TWI_NODES  16

STATIC CHAR8  mScheduledPaths[MAX_TWI_NODES][128];
STATIC UINTN  mScheduledCount;
STATIC VOID   *mOverlaysReadyReg;

STATIC
BOOLEAN
IsPathScheduled (
  IN CONST CHAR8  *Path
  )
{
  UINTN  Idx;

  for (Idx = 0; Idx < mScheduledCount; Idx++) {
    if (AsciiStrCmp (mScheduledPaths[Idx], Path) == 0) {
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
VOID
ScanTwiNodes (
  IN CONST VOID  *Fdt
  )
{
  INT32  Node;
  CHAR8  Path[128];

  for (Node = FdtHelperFindCompatible (Fdt, -1, mCompatibles, NULL);
       Node >= 0;
       Node = FdtHelperFindCompatible (Fdt, Node, mCompatibles, NULL))
  {
    if (FdtGetPath ((VOID *)Fdt, Node, Path, sizeof (Path)) != 0) {
      continue;
    }

    if (IsPathScheduled (Path)) {
      continue;
    }

    if (mScheduledCount < MAX_TWI_NODES) {
      AsciiStrCpyS (mScheduledPaths[mScheduledCount], sizeof (mScheduledPaths[0]), Path);
      mScheduledCount++;
    }

    FdtDeviceWhenReady (Fdt, Node, TwiReady, NULL);
  }
}

STATIC
VOID
EFIAPI
OnOverlaysReady (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  VOID  *Fdt;
  VOID  *Dummy;

  if (EFI_ERROR (gBS->LocateProtocol (&gFdtOverlaysReadyProtocolGuid, NULL, &Dummy))) {
    return;
  }

  if (Event != NULL) {
    gBS->CloseEvent (Event);
  }

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt != NULL) {
    ScanTwiNodes (Fdt);
  }
}

EFI_STATUS
EFIAPI
SunxiTwiDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  VOID        *Fdt;
  VOID        *Dummy;
  EFI_EVENT   Event;
  EFI_STATUS  Status;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    return EFI_NOT_FOUND;
  }

  ScanTwiNodes (Fdt);

  if (EFI_ERROR (gBS->LocateProtocol (&gFdtOverlaysReadyProtocolGuid, NULL, &Dummy))) {
    Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OnOverlaysReady, NULL, &Event);
    if (!EFI_ERROR (Status)) {
      Status = gBS->RegisterProtocolNotify (&gFdtOverlaysReadyProtocolGuid, Event, &mOverlaysReadyReg);
      if (EFI_ERROR (Status)) {
        gBS->CloseEvent (Event);
      }
    }
  }

  return EFI_SUCCESS;
}
