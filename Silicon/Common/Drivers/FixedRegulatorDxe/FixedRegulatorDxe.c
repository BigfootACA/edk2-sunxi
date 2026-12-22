/** @file
  "regulator-fixed": fixed-voltage supplies switched by a GPIO (or always
  on), as device tree regulator providers.

  One FDT_REGULATOR_PROTOCOL per enabled node with a phandle. The enable
  GPIO ("gpio" / "gpios") is looked up when first switched, so the GPIO
  provider may come later. Polarity follows "enable-active-high" (the
  binding ignores the GPIO cell flags for this; absent = active low).
  "vin-supply" is enabled first; "regulator-always-on" / "regulator-boot-on"
  nodes are switched on at install.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtDeviceLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>

typedef struct {
  FDT_REGULATOR_PROTOCOL    Regulator;
  CONST VOID                *Fdt;
  CHAR8                     Path[128];
  CHAR8                     Name[32];
  UINT32                    MicroVolts;
  UINT32                    InputPhandle;     // "vin-supply", 0: none
  UINT32                    EnableDelayUs;
  BOOLEAN                   HasGpio;
  BOOLEAN                   ActiveHigh;
  BOOLEAN                   On;
} FIXED_REGULATOR;

#define FIXED_FROM_REGULATOR(a)  BASE_CR (a, FIXED_REGULATOR, Regulator)

STATIC CONST CHAR8 *CONST  mCompatibles[] = {
  "regulator-fixed",
  NULL
};

//
// "regulator-always-on" / "-boot-on" supplies whose enable GPIO provider was
// not there yet at install (this driver dispatches before the pin
// controllers): switched on when a GPIO provider appears.
//
#define MAX_PENDING_ON  32

STATIC FIXED_REGULATOR  *mPendingOn[MAX_PENDING_ON];
STATIC UINTN            mPendingOnCount;
STATIC VOID             *mGpioRegistration;

STATIC
EFI_STATUS
EFIAPI
FixedEnable (
  IN FDT_REGULATOR_PROTOCOL  *This,
  IN BOOLEAN                 Enable
  )
{
  FIXED_REGULATOR         *Fixed;
  FDT_REGULATOR_PROTOCOL  *Input;
  FDT_DEVICE_GPIO         Gpio;
  INT32                   Node;
  EFI_STATUS              Status;

  Fixed = FIXED_FROM_REGULATOR (This);
  if (Enable && (Fixed->InputPhandle != 0)) {
    Input = FdtDeviceFindProvider (Fixed->Fdt, &gFdtRegulatorProtocolGuid, Fixed->InputPhandle);
    if (Input == NULL) {
      return EFI_NOT_READY;
    }

    Status = Input->Enable (Input, TRUE);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  if (!Fixed->HasGpio) {
    if (!Enable) {
      return EFI_UNSUPPORTED;              // no switch: always on
    }

    Fixed->On = TRUE;
    return EFI_SUCCESS;
  }

  Node   = FdtPathOffset (Fixed->Fdt, Fixed->Path);
  Status = (Node >= 0) ? FdtDeviceGetGpio (Fixed->Fdt, Node, NULL, 0, &Gpio) : EFI_NOT_FOUND;
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = Gpio.Provider->SetDirection (
                            Gpio.Provider,
                            Gpio.Cells,
                            Gpio.CellCount,
                            FdtGpioOutput,
                            Enable == Fixed->ActiveHigh
                            );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (Enable && !Fixed->On && (Fixed->EnableDelayUs != 0)) {
    MicroSecondDelay (Fixed->EnableDelayUs);
  }

  Fixed->On = Enable;
  DEBUG ((DEBUG_INFO, "FixedRegulator: %a %a\n", Fixed->Name, Enable ? "on" : "off"));
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
FixedSetVoltage (
  IN FDT_REGULATOR_PROTOCOL  *This,
  IN UINT32                  MicroVolts
  )
{
  return (MicroVolts == FIXED_FROM_REGULATOR (This)->MicroVolts) ? EFI_SUCCESS : EFI_UNSUPPORTED;
}

STATIC
EFI_STATUS
EFIAPI
FixedGetVoltage (
  IN  FDT_REGULATOR_PROTOCOL  *This,
  OUT UINT32                  *MicroVolts
  )
{
  *MicroVolts = FIXED_FROM_REGULATOR (This)->MicroVolts;
  return EFI_SUCCESS;
}

STATIC
VOID
EFIAPI
FixedGpioNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  UINTN       Index;
  UINTN       Kept;
  EFI_STATUS  Status;

  Kept = 0;
  for (Index = 0; Index < mPendingOnCount; Index++) {
    Status = FixedEnable (&mPendingOn[Index]->Regulator, TRUE);
    if (EFI_ERROR (Status)) {
      mPendingOn[Kept++] = mPendingOn[Index];   // its provider is not this one: wait for the next
    }
  }

  mPendingOnCount = Kept;
  if (mPendingOnCount == 0) {
    gBS->CloseEvent (Event);
  }
}

//
// Switch an always-on / boot-on supply on now, or once its GPIO provider is
// installed.
//
STATIC
VOID
FixedTurnOnAtBoot (
  IN FIXED_REGULATOR  *Fixed
  )
{
  EFI_STATUS  Status;

  Status = FixedEnable (&Fixed->Regulator, TRUE);
  if (!EFI_ERROR (Status)) {
    return;
  }

  if (mPendingOnCount == MAX_PENDING_ON) {
    DEBUG ((DEBUG_ERROR, "FixedRegulator: %a: cannot switch on: %r\n", Fixed->Name, Status));
    return;
  }

  mPendingOn[mPendingOnCount++] = Fixed;
  if (mGpioRegistration == NULL) {
    EfiCreateProtocolNotifyEvent (&gFdtGpioProtocolGuid, TPL_CALLBACK, FixedGpioNotify, NULL, &mGpioRegistration);
  }
}

EFI_STATUS
EFIAPI
FixedRegulatorDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  VOID             *Fdt;
  INT32            Node;
  UINT32           Phandle;
  UINT32           Value;
  CONST VOID       *Prop;
  CONST CHAR8      *Name;
  FIXED_REGULATOR  *Fixed;
  EFI_HANDLE       Handle;
  EFI_STATUS       Status;
  EFI_TPL          OldTpl;
  BOOLEAN          AtBoot;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    return EFI_NOT_FOUND;
  }

  //
  // Installed as one batch (see AxpRegulatorDxe): drivers waiting for
  // providers re-check once, not once per regulator.
  //
  OldTpl = gBS->RaiseTPL (TPL_CALLBACK);
  for (Node = FdtHelperFindCompatible (Fdt, -1, mCompatibles, NULL);
       Node >= 0;
       Node = FdtHelperFindCompatible (Fdt, Node, mCompatibles, NULL))
  {
    //
    // Like the Linux regulator core, an always-on / boot-on supply is switched
    // on even when nothing references it (no phandle, such as a module power
    // or chip enable). Only referenced nodes get a provider.
    //
    AtBoot = (FdtGetProp (Fdt, Node, "regulator-always-on", NULL) != NULL) ||
             (FdtGetProp (Fdt, Node, "regulator-boot-on", NULL) != NULL);
    Phandle = FdtDeviceGetPhandle (Fdt, Node);
    if (((Phandle == 0) && !AtBoot) || !FdtHelperIsAvailable (Fdt, Node)) {
      continue;
    }

    Fixed = AllocateZeroPool (sizeof (*Fixed));
    if (Fixed == NULL) {
      break;
    }

    Fixed->Fdt = Fdt;
    FdtGetPath (Fdt, Node, Fixed->Path, sizeof (Fixed->Path));
    Name = FdtGetProp (Fdt, Node, "regulator-name", NULL);
    AsciiStrCpyS (Fixed->Name, sizeof (Fixed->Name), (Name != NULL) ? Name : FdtGetName (Fdt, Node, NULL));
    Fixed->MicroVolts = !EFI_ERROR (FdtHelperGetU32 (Fdt, Node, "regulator-min-microvolt", &Value)) ? Value : 0;
    Fixed->ActiveHigh = FdtGetProp (Fdt, Node, "enable-active-high", NULL) != NULL;
    Fixed->HasGpio    = (FdtGetProp (Fdt, Node, "gpio", NULL) != NULL) || (FdtGetProp (Fdt, Node, "gpios", NULL) != NULL);
    if (!EFI_ERROR (FdtHelperGetU32 (Fdt, Node, "startup-delay-us", &Value)) ||
        !EFI_ERROR (FdtHelperGetU32 (Fdt, Node, "regulator-enable-ramp-delay", &Value)))
    {
      Fixed->EnableDelayUs = Value;
    }

    Prop = FdtGetProp (Fdt, Node, "vin-supply", NULL);
    if (Prop != NULL) {
      Fixed->InputPhandle = Fdt32ToCpu (*(CONST UINT32 *)Prop);
    }

    Fixed->Regulator.Header.Revision = FDT_PROVIDER_REVISION;
    Fixed->Regulator.Header.Phandle  = Phandle;
    Fixed->Regulator.Enable          = FixedEnable;
    Fixed->Regulator.SetVoltage      = FixedSetVoltage;
    Fixed->Regulator.GetVoltage      = FixedGetVoltage;

    if (Phandle != 0) {
      Handle = NULL;
      Status = gBS->InstallMultipleProtocolInterfaces (&Handle, &gFdtRegulatorProtocolGuid, &Fixed->Regulator, NULL);
      if (EFI_ERROR (Status)) {
        FreePool (Fixed);
        continue;
      }
    }

    if (AtBoot) {
      FixedTurnOnAtBoot (Fixed);
    }

    DEBUG ((DEBUG_INFO, "FixedRegulator: %a (%a, %u uV, %a)\n", Fixed->Name, Fixed->Path, Fixed->MicroVolts,
      Fixed->HasGpio ? (Fixed->ActiveHigh ? "GPIO active high" : "GPIO active low") : "always on"));
  }

  gBS->RestoreTPL (OldTpl);
  return EFI_SUCCESS;
}
