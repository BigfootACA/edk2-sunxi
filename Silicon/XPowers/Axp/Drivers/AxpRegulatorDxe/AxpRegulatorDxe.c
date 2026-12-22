/** @file
  X-Powers AXP PMIC regulators as device tree regulator providers.

  For every enabled PMIC node with a known compatible, waits for the I2C
  bus of its parent node, then installs one FDT_REGULATOR_PROTOCOL per
  child of its "regulators" node that has a phandle (i.e. is referenced
  by a "*-supply" property somewhere). Enabling a regulator enables its
  own input ("<name>-supply", e.g. "swin-supply") first.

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
#include <Library/UefiBootServicesTableLib.h>

#include "AxpRegulators.h"

typedef struct {
  FDT_I2C_BUS_PROTOCOL    *Bus;
  UINT16                  Address;
  CONST AXP_CHIP          *Chip;
} AXP_PMIC;

typedef struct {
  FDT_REGULATOR_PROTOCOL    Regulator;
  AXP_PMIC                  *Pmic;
  CONST AXP_REGULATOR       *Desc;
  UINT32                    InputPhandle;      // 0: none
} AXP_INSTANCE;

#define INSTANCE_FROM_REGULATOR(a)  BASE_CR (a, AXP_INSTANCE, Regulator)

typedef struct {
  CONST VOID        *Fdt;
  CHAR8             Path[128];          // PMIC node
  CHAR8             BusPath[128];
  CONST AXP_CHIP    *Chip;
  EFI_EVENT         Event;
  VOID              *Registration;
  BOOLEAN           Done;
} AXP_WAITER;

STATIC
EFI_STATUS
AxpRead (
  IN  AXP_PMIC  *Pmic,
  IN  UINT8     Reg,
  OUT UINT8     *Value
  )
{
  return Pmic->Bus->Transfer (Pmic->Bus, Pmic->Address, &Reg, 1, Value, 1);
}

STATIC
EFI_STATUS
AxpWrite (
  IN AXP_PMIC  *Pmic,
  IN UINT8     Reg,
  IN UINT8     Value
  )
{
  UINT8  Buffer[2];

  Buffer[0] = Reg;
  Buffer[1] = Value;
  return Pmic->Bus->Transfer (Pmic->Bus, Pmic->Address, Buffer, 2, NULL, 0);
}

STATIC
EFI_STATUS
AxpUpdate (
  IN AXP_PMIC  *Pmic,
  IN UINT8     Reg,
  IN UINT8     Mask,
  IN UINT8     Value
  )
{
  EFI_STATUS  Status;
  UINT8       Old;

  Status = AxpRead (Pmic, Reg, &Old);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if ((Old & Mask) == (Value & Mask)) {
    return EFI_SUCCESS;
  }

  return AxpWrite (Pmic, Reg, (UINT8)((Old & ~Mask) | (Value & Mask)));
}

STATIC
EFI_STATUS
EFIAPI
AxpEnable (
  IN FDT_REGULATOR_PROTOCOL  *This,
  IN BOOLEAN                 Enable
  )
{
  AXP_INSTANCE            *Instance;
  FDT_REGULATOR_PROTOCOL  *Input;
  EFI_STATUS              Status;

  Instance = INSTANCE_FROM_REGULATOR (This);
  if (Enable && (Instance->InputPhandle != 0)) {
    Input = FdtDeviceFindProvider (FdtHelperGetHobFdt (), &gFdtRegulatorProtocolGuid, Instance->InputPhandle);
    if (Input == NULL) {
      return EFI_NOT_READY;
    }

    Status = Input->Enable (Input, TRUE);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  return AxpUpdate (
           Instance->Pmic,
           Instance->Desc->EnableReg,
           Instance->Desc->EnableMask,
           Enable ? Instance->Desc->EnableMask : 0
           );
}

STATIC
EFI_STATUS
EFIAPI
AxpGetVoltage (
  IN  FDT_REGULATOR_PROTOCOL  *This,
  OUT UINT32                  *MicroVolts
  )
{
  AXP_INSTANCE  *Instance;
  EFI_STATUS    Status;
  UINT8         Sel;
  UINTN         Index;

  Instance = INSTANCE_FROM_REGULATOR (This);
  if (Instance->Desc->VoltageReg == 0) {
    return EFI_UNSUPPORTED;
  }

  Status = AxpRead (Instance->Pmic, Instance->Desc->VoltageReg, &Sel);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Sel &= Instance->Desc->VoltageMask;
  for (Index = 0; Index < Instance->Desc->RangeCount; Index++) {
    if ((Sel >= Instance->Desc->Ranges[Index].MinSel) && (Sel <= Instance->Desc->Ranges[Index].MaxSel)) {
      *MicroVolts = Instance->Desc->Ranges[Index].MinMicroVolts +
                    (Sel - Instance->Desc->Ranges[Index].MinSel) * Instance->Desc->Ranges[Index].StepMicroVolts;
      return EFI_SUCCESS;
    }
  }

  return EFI_DEVICE_ERROR;
}

STATIC
EFI_STATUS
EFIAPI
AxpSetVoltage (
  IN FDT_REGULATOR_PROTOCOL  *This,
  IN UINT32                  MicroVolts
  )
{
  AXP_INSTANCE     *Instance;
  CONST AXP_RANGE  *Range;
  UINTN            Index;
  UINT32           Max;
  UINT32           Sel;

  Instance = INSTANCE_FROM_REGULATOR (This);
  if (Instance->Desc->VoltageReg == 0) {
    return EFI_UNSUPPORTED;
  }

  for (Index = 0; Index < Instance->Desc->RangeCount; Index++) {
    Range = &Instance->Desc->Ranges[Index];
    Max   = Range->MinMicroVolts + (Range->MaxSel - Range->MinSel) * Range->StepMicroVolts;
    if ((MicroVolts >= Range->MinMicroVolts) && (MicroVolts <= Max) &&
        ((MicroVolts - Range->MinMicroVolts) % Range->StepMicroVolts == 0))
    {
      Sel = Range->MinSel + (MicroVolts - Range->MinMicroVolts) / Range->StepMicroVolts;
      return AxpUpdate (Instance->Pmic, Instance->Desc->VoltageReg, Instance->Desc->VoltageMask, (UINT8)Sel);
    }
  }

  return EFI_UNSUPPORTED;
}

/**
  Phandle of the regulator's own input ("<anything>-supply"), or 0.
**/
STATIC
UINT32
InputSupply (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  INT32               Offset;
  CONST FDT_PROPERTY  *Prop;
  CONST CHAR8         *Name;
  INT32               Len;
  UINTN               NameLen;

  for (Offset = FdtFirstPropertyOffset (Fdt, Node); Offset >= 0; Offset = FdtNextPropertyOffset (Fdt, Offset)) {
    Prop = FdtGetPropertyByOffset (Fdt, Offset, &Len);
    if ((Prop == NULL) || (Len != sizeof (UINT32))) {
      continue;
    }

    Name    = FdtGetString (Fdt, Fdt32ToCpu (Prop->NameOffset), NULL);
    NameLen = (Name != NULL) ? AsciiStrLen (Name) : 0;
    if ((NameLen > 7) && (AsciiStrCmp (Name + NameLen - 7, "-supply") == 0)) {
      return Fdt32ToCpu (*(CONST UINT32 *)Prop->Data);
    }
  }

  return 0;
}

STATIC
VOID
AxpRegister (
  IN CONST VOID            *Fdt,
  IN INT32                 PmicNode,
  IN CONST AXP_CHIP        *Chip,
  IN FDT_I2C_BUS_PROTOCOL  *Bus
  )
{
  AXP_PMIC      *Pmic;
  AXP_INSTANCE  *Instance;
  UINT32        Address;
  INT32         Regulators;
  INT32         Node;
  CONST CHAR8   *Name;
  UINT32        Phandle;
  UINTN         Index;
  UINTN         Count;
  UINT8         ChipId;
  EFI_HANDLE    Handle;
  EFI_STATUS    Status;
  EFI_TPL       OldTpl;

  if (EFI_ERROR (FdtHelperGetU32 (Fdt, PmicNode, "reg", &Address))) {
    return;
  }

  Pmic = AllocateZeroPool (sizeof (*Pmic));
  if (Pmic == NULL) {
    return;
  }

  Pmic->Bus     = Bus;
  Pmic->Address = (UINT16)Address;
  Pmic->Chip    = Chip;

  Status = AxpRead (Pmic, 0x0E, &ChipId);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: %a @ 0x%x on %a: not responding: %r\n", __func__, Chip->Compatible, Address, Bus->Path, Status));
    FreePool (Pmic);
    return;
  }

  //
  // Install the whole set at TPL_CALLBACK: drivers waiting for providers
  // (FdtDeviceWhenReady) re-check their references on every regulator
  // protocol install; raised, the notifications queue up and each waiter
  // runs once, after the last install, instead of once per regulator.
  //
  OldTpl     = gBS->RaiseTPL (TPL_CALLBACK);
  Regulators = FdtSubnodeOffset (Fdt, PmicNode, "regulators");
  Count      = 0;
  for (Node = (Regulators >= 0) ? FdtFirstSubnode (Fdt, Regulators) : -1;
       Node >= 0;
       Node = FdtNextSubnode (Fdt, Node))
  {
    Phandle = FdtDeviceGetPhandle (Fdt, Node);
    Name    = FdtGetName ((VOID *)Fdt, Node, NULL);
    if (Name == NULL) {
      continue;
    }

    for (Index = 0; Index < Chip->RegulatorCount; Index++) {
      if (AsciiStrCmp (Chip->Regulators[Index].Name, Name) == 0) {
        break;
      }
    }

    if (Index == Chip->RegulatorCount) {
      DEBUG ((DEBUG_WARN, "%a: %a: unknown regulator \"%a\"\n", __func__, Chip->Compatible, Name));
      continue;
    }

    Instance = AllocateZeroPool (sizeof (*Instance));
    if (Instance == NULL) {
      break;
    }

    Instance->Pmic                       = Pmic;
    Instance->Desc                       = &Chip->Regulators[Index];
    Instance->InputPhandle               = InputSupply (Fdt, Node);
    Instance->Regulator.Header.Revision  = FDT_PROVIDER_REVISION;
    Instance->Regulator.Header.Phandle   = Phandle;
    Instance->Regulator.Enable           = AxpEnable;
    Instance->Regulator.SetVoltage       = AxpSetVoltage;
    Instance->Regulator.GetVoltage       = AxpGetVoltage;

    //
    // Only referenced regulators (with a phandle) become providers; the others
    // are still switched on below when the DT says so.
    //
    if (Phandle != 0) {
      Handle = NULL;
      Status = gBS->InstallMultipleProtocolInterfaces (&Handle, &gFdtRegulatorProtocolGuid, &Instance->Regulator, NULL);
      if (!EFI_ERROR (Status)) {
        Count++;
      }
    }

    //
    // Like the Linux regulator core: "regulator-always-on" / "-boot-on"
    // supplies are switched on. A normal boot gets them from BOOT0 / U-Boot
    // (sys_config), the FEL path does not (e.g. eldo1 0.9 V and cldo3 1.8 V,
    // which has no phandle: the SerDes combo PHY PLL does not lock without
    // them).
    //
    if ((FdtGetProp (Fdt, Node, "regulator-always-on", NULL) != NULL) ||
        (FdtGetProp (Fdt, Node, "regulator-boot-on", NULL) != NULL))
    {
      AxpEnable (&Instance->Regulator, TRUE);
    }

    DEBUG_CODE_BEGIN ();
    UINT8   En;
    UINT32  Uv;
    En = 0;
    Uv = 0;
    AxpRead (Pmic, Instance->Desc->EnableReg, &En);
    AxpGetVoltage (&Instance->Regulator, &Uv);
    DEBUG ((DEBUG_INFO, "  %-7a %a %u uV\n", Name,
      ((En & Instance->Desc->EnableMask) != 0) ? "on " : "off", Uv));
    DEBUG_CODE_END ();
  }

  gBS->RestoreTPL (OldTpl);

  DEBUG ((DEBUG_INFO, "%a: %a @ 0x%x on %a (id 0x%02x): %u regulators\n",
    __func__, Chip->Compatible, Address, Bus->Path, ChipId, Count));
}

STATIC
FDT_I2C_BUS_PROTOCOL *
FindBus (
  IN CONST CHAR8  *BusPath
  )
{
  EFI_HANDLE            *Handles;
  UINTN                 Count;
  UINTN                 Index;
  FDT_I2C_BUS_PROTOCOL  *Bus;
  FDT_I2C_BUS_PROTOCOL  *Found;

  Found = NULL;
  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gFdtI2cBusProtocolGuid, NULL, &Count, &Handles))) {
    return NULL;
  }

  for (Index = 0; Index < Count && Found == NULL; Index++) {
    if (!EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gFdtI2cBusProtocolGuid, (VOID **)&Bus)) &&
        (AsciiStrCmp (Bus->Path, BusPath) == 0))
    {
      Found = Bus;
    }
  }

  FreePool (Handles);
  return Found;
}

STATIC
VOID
EFIAPI
BusNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  AXP_WAITER            *Waiter;
  FDT_I2C_BUS_PROTOCOL  *Bus;
  INT32                 Node;

  Waiter = Context;
  if (Waiter->Done) {
    return;
  }

  Bus = FindBus (Waiter->BusPath);
  if (Bus == NULL) {
    return;
  }

  Waiter->Done = TRUE;
  gBS->CloseEvent (Waiter->Event);
  Node = FdtPathOffset (Waiter->Fdt, Waiter->Path);
  if (Node >= 0) {
    AxpRegister (Waiter->Fdt, Node, Waiter->Chip, Bus);
  }
}

EFI_STATUS
EFIAPI
AxpRegulatorDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  VOID        *Fdt;
  UINTN       Chip;
  INT32       Node;
  AXP_WAITER  *Waiter;
  EFI_STATUS  Status;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    return EFI_NOT_FOUND;
  }

  for (Chip = 0; Chip < ARRAY_SIZE (mAxpChips); Chip++) {
    for (Node = FdtNodeOffsetByCompatible (Fdt, -1, mAxpChips[Chip].Compatible);
         Node >= 0;
         Node = FdtNodeOffsetByCompatible (Fdt, Node, mAxpChips[Chip].Compatible))
    {
      if (!FdtHelperIsAvailable (Fdt, Node)) {
        continue;
      }

      Waiter = AllocateZeroPool (sizeof (*Waiter));
      if (Waiter == NULL) {
        return EFI_OUT_OF_RESOURCES;
      }

      Waiter->Fdt  = Fdt;
      Waiter->Chip = &mAxpChips[Chip];
      if ((FdtGetPath (Fdt, Node, Waiter->Path, sizeof (Waiter->Path)) != 0) ||
          (FdtGetPath (Fdt, FdtParentOffset (Fdt, Node), Waiter->BusPath, sizeof (Waiter->BusPath)) != 0))
      {
        FreePool (Waiter);
        continue;
      }

      Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, BusNotify, Waiter, &Waiter->Event);
      if (!EFI_ERROR (Status)) {
        Status = gBS->RegisterProtocolNotify (&gFdtI2cBusProtocolGuid, Waiter->Event, &Waiter->Registration);
      }

      if (EFI_ERROR (Status)) {
        return Status;
      }

      BusNotify (Waiter->Event, Waiter);      // the bus may already be there
    }
  }

  return EFI_SUCCESS;
}
