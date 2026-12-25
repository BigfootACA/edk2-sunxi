/** @file
  Allwinner pin controller: pinctrl and GPIO provider for the device tree.

  For every pin controller of the SoC (SunxiPinctrlDataLib) present in the
  device tree, installs FDT_PINCTRL_PROTOCOL (applies "pins" / "function" /
  "drive-strength" / "bias-*" of a group node) and FDT_GPIO_PROTOCOL
  ("<&pio bank pin flags>", bank counted from the controller's first bank).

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
#include <Library/TimerLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/SunxiPinctrlDataLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define MUX_GPIO_IN    0x0
#define MUX_GPIO_OUT   0x1
#define PULL_NONE      0x0
#define PULL_UP        0x1
#define PULL_DOWN      0x2

// dt-bindings/gpio/gpio.h
#define GPIO_FLAG_ACTIVE_LOW  0x01
#define GPIO_FLAG_PULL_UP     0x10
#define GPIO_FLAG_PULL_DOWN   0x20

typedef struct {
  FDT_PINCTRL_PROTOCOL        Pinctrl;
  FDT_GPIO_PROTOCOL           Gpio;
  UINTN                       Base;
  CONST VOID                  *Fdt;
  CONST SUNXI_PINCTRL_DESC    *Desc;
} SUNXI_PIO;

#define PIO_FROM_PINCTRL(a)  BASE_CR (a, SUNXI_PIO, Pinctrl)
#define PIO_FROM_GPIO(a)     BASE_CR (a, SUNXI_PIO, Gpio)

STATIC
UINTN
BankBase (
  IN SUNXI_PIO  *Pio,
  IN UINT32     Bank             // counted from Desc->FirstBank
  )
{
  return Pio->Base + Pio->Desc->BankOffset + Bank * Pio->Desc->BankSize;
}

STATIC
VOID
SetField (
  IN UINTN   Reg,
  IN UINT32  Shift,
  IN UINT32  Width,
  IN UINT32  Value
  )
{
  UINT32  Mask;

  Mask = ((1U << Width) - 1) << Shift;
  MmioWrite32 (Reg, (MmioRead32 (Reg) & ~Mask) | ((Value << Shift) & Mask));
}

STATIC
VOID
SetMux (
  IN SUNXI_PIO  *Pio,
  IN UINT32     Bank,
  IN UINT32     Pin,
  IN UINT32     Mux
  )
{
  SetField (BankBase (Pio, Bank) + (Pin / 8) * 4, (Pin % 8) * 4, 4, Mux);
}

STATIC
VOID
SetDrive (
  IN SUNXI_PIO  *Pio,
  IN UINT32     Bank,
  IN UINT32     Pin,
  IN UINT32     Level
  )
{
  SetField (BankBase (Pio, Bank) + Pio->Desc->DriveOffset + (Pin / 8) * 4, (Pin % 8) * 4, 4, Level);
}

STATIC
VOID
SetPull (
  IN SUNXI_PIO  *Pio,
  IN UINT32     Bank,
  IN UINT32     Pin,
  IN UINT32     Pull
  )
{
  SetField (BankBase (Pio, Bank) + Pio->Desc->PullOffset + (Pin / 16) * 4, (Pin % 16) * 2, 2, Pull);
}

/**
  Parse "PF6" into a bank (relative to the controller) and a pin number.
**/
STATIC
EFI_STATUS
ParsePinName (
  IN  SUNXI_PIO    *Pio,
  IN  CONST CHAR8  *Name,
  OUT CHAR8        *BankLetter,
  OUT UINT32       *Bank,
  OUT UINT32       *Pin
  )
{
  if ((Name[0] != 'P') || (Name[1] < Pio->Desc->FirstBank) || (Name[1] > 'Z') ||
      (Name[2] < '0') || (Name[2] > '9'))
  {
    return EFI_INVALID_PARAMETER;
  }

  *BankLetter = Name[1];
  *Bank       = (UINT32)(Name[1] - Pio->Desc->FirstBank);
  *Pin        = (UINT32)AsciiStrDecimalToUintn (&Name[2]);
  return (*Pin < 32) ? EFI_SUCCESS : EFI_INVALID_PARAMETER;
}

STATIC
EFI_STATUS
FindMux (
  IN  SUNXI_PIO    *Pio,
  IN  CHAR8        BankLetter,
  IN  UINT32       Pin,
  IN  CONST CHAR8  *Function,
  OUT UINT32       *Mux
  )
{
  UINTN  Index;

  if (AsciiStrCmp (Function, "gpio_in") == 0) {
    *Mux = MUX_GPIO_IN;
    return EFI_SUCCESS;
  }

  if (AsciiStrCmp (Function, "gpio_out") == 0) {
    *Mux = MUX_GPIO_OUT;
    return EFI_SUCCESS;
  }

  for (Index = 0; Index < Pio->Desc->FunctionCount; Index++) {
    if ((Pio->Desc->Functions[Index].Bank == BankLetter) &&
        (Pio->Desc->Functions[Index].Pin == Pin) &&
        (AsciiStrCmp (Pio->Desc->Functions[Index].Function, Function) == 0))
    {
      *Mux = Pio->Desc->Functions[Index].Mux;
      return EFI_SUCCESS;
    }
  }

  return EFI_NOT_FOUND;
}

/**
  Switch the IO voltage of the bank with an internal 1.8/3.3 V switch.
**/
STATIC
EFI_STATUS
SetPowerSource (
  IN SUNXI_PIO  *Pio,
  IN CHAR8      BankLetter,
  IN UINT32     MilliVolts
  )
{
  UINT32  Want;
  UINT32  Bit;
  UINT32  Before;
  UINTN   Us;

  if ((Pio->Desc->PowerSourceBank == 0) || (BankLetter != Pio->Desc->PowerSourceBank)) {
    return EFI_UNSUPPORTED;
  }

  if ((MilliVolts != 1800) && (MilliVolts != 3300)) {
    return EFI_INVALID_PARAMETER;
  }

  Want = (MilliVolts == 3300) ? 1 : 0;
  if (MmioRead32 (Pio->Base + Pio->Desc->PowerCtrlReg) == Want) {
    return EFI_SUCCESS;
  }

  Bit    = BIT0 << ((BankLetter - 'A') * 2);
  Before = MmioRead32 (Pio->Base + Pio->Desc->PowerValReg) & Bit;
  MmioWrite32 (Pio->Base + Pio->Desc->PowerCtrlReg, Want);
  for (Us = 0; (MmioRead32 (Pio->Base + Pio->Desc->PowerValReg) & Bit) == Before; Us += 10) {
    if (Us >= 10000) {
      DEBUG ((DEBUG_ERROR, "%a: P%c to %u mV: no level change\n", __func__, BankLetter, MilliVolts));
      return EFI_TIMEOUT;
    }

    MicroSecondDelay (10);
  }

  MicroSecondDelay (10);
  DEBUG ((DEBUG_INFO, "%a: P%c IO at %u mV\n", __func__, BankLetter, MilliVolts));
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
PioApplyNode (
  IN FDT_PINCTRL_PROTOCOL  *This,
  IN CONST VOID            *Fdt,
  IN INT32                 Node
  )
{
  SUNXI_PIO     *Pio;
  CONST CHAR8   *Pins;
  INT32         PinsLen;
  CONST CHAR8   *Function;
  INT32         Pos;
  CHAR8         BankLetter;
  UINT32        Bank;
  UINT32        Pin;
  UINT32        Mux;
  UINT32        Drive;
  BOOLEAN       HasDrive;
  INT32         Pull;
  EFI_STATUS    Status;

  if ((Fdt == NULL) || (Node < 0)) {
    return EFI_INVALID_PARAMETER;
  }

  Pio      = PIO_FROM_PINCTRL (This);
  Pins     = FdtGetProp (Fdt, Node, "pins", &PinsLen);
  Function = FdtGetProp (Fdt, Node, "function", NULL);
  if ((Pins == NULL) || (PinsLen <= 0)) {
    return EFI_SUCCESS;              // nothing to configure
  }

  HasDrive = !EFI_ERROR (FdtHelperGetU32 (Fdt, Node, "drive-strength", &Drive));
  Pull     = -1;
  if (FdtGetProp (Fdt, Node, "bias-pull-up", NULL) != NULL) {
    Pull = PULL_UP;
  } else if (FdtGetProp (Fdt, Node, "bias-pull-down", NULL) != NULL) {
    Pull = PULL_DOWN;
  } else if (FdtGetProp (Fdt, Node, "bias-disable", NULL) != NULL) {
    Pull = PULL_NONE;
  }

  for (Pos = 0; Pos < PinsLen; Pos += (INT32)AsciiStrnLenS (&Pins[Pos], PinsLen - Pos) + 1) {
    Status = ParsePinName (Pio, &Pins[Pos], &BankLetter, &Bank, &Pin);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "%a: bad pin name \"%a\"\n", __func__, &Pins[Pos]));
      return Status;
    }

    if (Function != NULL) {
      Status = FindMux (Pio, BankLetter, Pin, Function, &Mux);
      if (EFI_ERROR (Status)) {
        DEBUG ((DEBUG_ERROR, "%a: %a has no function \"%a\"\n", __func__, &Pins[Pos], Function));
        return Status;
      }

      SetMux (Pio, Bank, Pin, Mux);
    }

    if (HasDrive) {
      // vendor binding: drive-strength in mA, level = mA / 10 - 1
      SetDrive (Pio, Bank, Pin, (Drive >= 20) ? MIN (Drive / 10 - 1, 15) : 0);
    }

    if (Pull >= 0) {
      SetPull (Pio, Bank, Pin, (UINT32)Pull);
    }
  }

  //
  // "power-source" (mV) sets the IO voltage of the whole bank: done once,
  // after the pins are configured (BSP: PF only, for SD UHS).
  //
  if (!EFI_ERROR (FdtHelperGetU32 (Fdt, Node, "power-source", &Drive))) {
    Status = SetPowerSource (Pio, BankLetter, Drive);
    if (EFI_ERROR (Status) && (Status != EFI_UNSUPPORTED)) {
      return Status;
    }
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
PioApply (
  IN FDT_PINCTRL_PROTOCOL  *This,
  IN UINT32                GroupPhandle
  )
{
  SUNXI_PIO  *Pio;
  INT32      Node;

  Pio  = PIO_FROM_PINCTRL (This);
  Node = FdtNodeOffsetByPhandle (Pio->Fdt, GroupPhandle);
  if (Node < 0) {
    return EFI_NOT_FOUND;
  }

  return PioApplyNode (This, Pio->Fdt, Node);
}

STATIC
EFI_STATUS
GpioCells (
  IN  CONST UINT32  *Cells,
  IN  UINT32        CellCount,
  OUT UINT32        *Bank,
  OUT UINT32        *Pin,
  OUT UINT32        *Flags
  )
{
  if ((CellCount != 3) || (Cells[1] >= 32)) {
    return EFI_INVALID_PARAMETER;
  }

  *Bank  = Cells[0];
  *Pin   = Cells[1];
  *Flags = Cells[2];
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
PioGpioSet (
  IN FDT_GPIO_PROTOCOL  *This,
  IN CONST UINT32       *Cells,
  IN UINT32             CellCount,
  IN BOOLEAN            Value
  )
{
  SUNXI_PIO   *Pio;
  UINT32      Bank;
  UINT32      Pin;
  UINT32      Flags;
  UINTN       Reg;
  EFI_STATUS  Status;

  Status = GpioCells (Cells, CellCount, &Bank, &Pin, &Flags);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Pio = PIO_FROM_GPIO (This);
  if ((Flags & GPIO_FLAG_ACTIVE_LOW) != 0) {
    Value = !Value;
  }

  Reg = BankBase (Pio, Bank) + Pio->Desc->DataOffset;
  if (Value) {
    MmioOr32 (Reg, 1U << Pin);
  } else {
    MmioAnd32 (Reg, ~(1U << Pin));
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
PioGpioGet (
  IN  FDT_GPIO_PROTOCOL  *This,
  IN  CONST UINT32       *Cells,
  IN  UINT32             CellCount,
  OUT BOOLEAN            *Value
  )
{
  SUNXI_PIO   *Pio;
  UINT32      Bank;
  UINT32      Pin;
  UINT32      Flags;
  EFI_STATUS  Status;

  Status = GpioCells (Cells, CellCount, &Bank, &Pin, &Flags);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Pio    = PIO_FROM_GPIO (This);
  *Value = (MmioRead32 (BankBase (Pio, Bank) + Pio->Desc->DataOffset) & (1U << Pin)) != 0;
  if ((Flags & GPIO_FLAG_ACTIVE_LOW) != 0) {
    *Value = !*Value;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
PioGpioSetDirection (
  IN FDT_GPIO_PROTOCOL   *This,
  IN CONST UINT32        *Cells,
  IN UINT32              CellCount,
  IN FDT_GPIO_DIRECTION  Direction,
  IN BOOLEAN             Value
  )
{
  SUNXI_PIO   *Pio;
  UINT32      Bank;
  UINT32      Pin;
  UINT32      Flags;
  EFI_STATUS  Status;

  Status = GpioCells (Cells, CellCount, &Bank, &Pin, &Flags);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Pio = PIO_FROM_GPIO (This);
  if ((Flags & GPIO_FLAG_PULL_UP) != 0) {
    SetPull (Pio, Bank, Pin, PULL_UP);
  } else if ((Flags & GPIO_FLAG_PULL_DOWN) != 0) {
    SetPull (Pio, Bank, Pin, PULL_DOWN);
  }

  if (Direction == FdtGpioOutput) {
    PioGpioSet (This, Cells, CellCount, Value);
    SetMux (Pio, Bank, Pin, MUX_GPIO_OUT);
  } else {
    SetMux (Pio, Bank, Pin, MUX_GPIO_IN);
  }

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
SunxiPinctrlDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  VOID                      *Fdt;
  CONST SUNXI_PINCTRL_DESC  *Desc;
  UINTN                     Count;
  UINTN                     Index;
  INT32                     Node;
  UINT64                    Base;
  UINT32                    Phandle;
  SUNXI_PIO                 *Pio;
  EFI_HANDLE                Handle;
  EFI_STATUS                Status;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    return EFI_NOT_FOUND;
  }

  Desc = SunxiPinctrlGetDescriptors (&Count);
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

    Pio = AllocateZeroPool (sizeof (*Pio));
    if (Pio == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }

    Pio->Base                     = (UINTN)Base;
    Pio->Fdt                      = Fdt;
    Pio->Desc                     = &Desc[Index];
    Pio->Pinctrl.Header.Revision  = FDT_PROVIDER_REVISION;
    Pio->Pinctrl.Header.Phandle   = Phandle;
    Pio->Pinctrl.Apply            = PioApply;
    Pio->Pinctrl.ApplyNode        = PioApplyNode;
    Pio->Gpio.Header.Revision     = FDT_PROVIDER_REVISION;
    Pio->Gpio.Header.Phandle      = Phandle;
    Pio->Gpio.SetDirection        = PioGpioSetDirection;
    Pio->Gpio.Get                 = PioGpioGet;
    Pio->Gpio.Set                 = PioGpioSet;

    Handle = NULL;
    Status = gBS->InstallMultipleProtocolInterfaces (
                    &Handle,
                    &gFdtPinctrlProtocolGuid,
                    &Pio->Pinctrl,
                    &gFdtGpioProtocolGuid,
                    &Pio->Gpio,
                    NULL
                    );
    if (EFI_ERROR (Status)) {
      FreePool (Pio);
      return Status;
    }

    DEBUG ((DEBUG_INFO, "%a: %a @ 0x%lx (phandle 0x%x, banks from P%c)\n",
      __func__, Desc[Index].Compatible, Base, Phandle, Desc[Index].FirstBank));
  }

  return EFI_SUCCESS;
}
