/** @file
  TCPCI Type-C port controllers on an FDT I2C bus. No USB PD: DRP toggling,
  and the partner's CC termination decides the role (Rd: source / host,
  Rp: sink / device). Polled; published as TYPEC_PORT_PROTOCOL keyed by
  the graph endpoint phandle. Chip specifics are in mChips.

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
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/TypeCPort.h>

//
// TCPCI registers (TCPCI rev 2.0, 4.4).
//
#define TCPC_VENDOR_ID          0x00
#define TCPC_PRODUCT_ID         0x02
#define TCPC_ALERT              0x10
#define TCPC_ALERT_MASK         0x12
#define TCPC_POWER_STATUS_MASK  0x14
#define TCPC_FAULT_STATUS_MASK  0x15
#define TCPC_ROLE_CTRL          0x1A
#define   ROLE_CTRL_DRP           BIT6
#define   ROLE_CTRL_RP_DEF        (0U << 4)
#define   ROLE_CTRL_CC_RP         1
#define   ROLE_CTRL_CC_RD         2
#define   ROLE_CTRL_CC_OPEN       3
#define   ROLE_CTRL_CC(Cc1, Cc2)  ((Cc1) | ((Cc2) << 2))
#define TCPC_CC_STATUS          0x1D
#define   CC_STATUS_LOOKING       BIT5      // DRP toggling still running
#define   CC_STATUS_RESULT_RD     BIT4      // 1: we present Rd, 0: we present Rp
#define   CC_STATUS_CC1(s)        ((s) & 3)
#define   CC_STATUS_CC2(s)        (((s) >> 2) & 3)
#define     CC_OPEN               0         // either side
#define     CC_SRC_RA             1         // we present Rp
#define     CC_SRC_RD             2
#define     CC_SNK_RP_DEF         1         // we present Rd: 1..3 = Rp levels
#define TCPC_POWER_STATUS       0x1E
#define   POWER_STATUS_VBUS_PRES  BIT2
#define   POWER_STATUS_UNINIT     BIT6
#define TCPC_FAULT_STATUS       0x1F
#define TCPC_COMMAND            0x23
#define   CMD_ENABLE_VBUS_DETECT  0x33
#define   CMD_LOOK4CONNECTION     0x99

#define POLL_PERIOD       EFI_TIMER_PERIOD_MILLISECONDS (50)
#define DEBOUNCE_POLLS    3                 // tCCDebounce 100..200 ms
#define DETACH_POLLS      2

typedef struct _TCPC TCPC;

typedef struct {
  CONST CHAR8    *Compatible;
  UINT16         VendorId;
  UINT16         ProductId;
  EFI_STATUS     (*Init)(TCPC *Tcpc);
} TCPC_CHIP;

typedef enum {
  StateToggling,
  StateAttachWait,
  StateAttached
} TCPC_STATE;

struct _TCPC {
  TYPEC_PORT_PROTOCOL     Port;
  CONST VOID              *Fdt;
  CHAR8                   Path[128];
  CHAR8                   BusPath[128];
  CONST TCPC_CHIP         *Chip;
  FDT_I2C_BUS_PROTOCOL    *Bus;
  UINT16                  Address;
  UINT32                  VbusPhandle;      // "vbus-supply", 0: none
  BOOLEAN                 VbusOn;
  EFI_EVENT               BusEvent;
  VOID                    *BusRegistration;
  EFI_EVENT               PollEvent;
  EFI_EVENT               ExitEvent;
  TCPC_STATE              State;
  TYPEC_PORT_STATE        Published;
  TYPEC_DATA_ROLE         PendingRole;
  TYPEC_ORIENTATION       PendingOrientation;
  UINTN                   Count;
};

#define TCPC_FROM_PORT(a)  BASE_CR (a, TCPC, Port)

STATIC
EFI_STATUS
Read8 (
  IN  TCPC   *Tcpc,
  IN  UINT8  Reg,
  OUT UINT8  *Value
  )
{
  return Tcpc->Bus->Transfer (Tcpc->Bus, Tcpc->Address, &Reg, 1, Value, 1);
}

STATIC
EFI_STATUS
Read16 (
  IN  TCPC    *Tcpc,
  IN  UINT8   Reg,
  OUT UINT16  *Value
  )
{
  UINT8       Buffer[2];
  EFI_STATUS  Status;

  Status = Tcpc->Bus->Transfer (Tcpc->Bus, Tcpc->Address, &Reg, 1, Buffer, 2);
  *Value = (UINT16)(Buffer[0] | (Buffer[1] << 8));      // little endian
  return Status;
}

STATIC
EFI_STATUS
Write8 (
  IN TCPC   *Tcpc,
  IN UINT8  Reg,
  IN UINT8  Value
  )
{
  UINT8  Buffer[2];

  Buffer[0] = Reg;
  Buffer[1] = Value;
  return Tcpc->Bus->Transfer (Tcpc->Bus, Tcpc->Address, Buffer, 2, NULL, 0);
}

STATIC
EFI_STATUS
Write16 (
  IN TCPC    *Tcpc,
  IN UINT8   Reg,
  IN UINT16  Value
  )
{
  UINT8  Buffer[3];

  Buffer[0] = Reg;
  Buffer[1] = (UINT8)Value;
  Buffer[2] = (UINT8)(Value >> 8);
  return Tcpc->Bus->Transfer (Tcpc->Bus, Tcpc->Address, Buffer, 3, NULL, 0);
}

//
// Etek ET7304 (RT1711H compatible).
//
#define ET7304_RTCTRL8   0x9B
#define ET7304_RTCTRL13  0xA0
#define ET7304_RTCTRL14  0xA1
#define ET7304_RTCTRL15  0xA2
#define ET7304_RTCTRL16  0xA3

STATIC
EFI_STATUS
Et7304Init (
  IN TCPC  *Tcpc
  )
{
  EFI_STATUS  Status;

  Status = Write8 (Tcpc, ET7304_RTCTRL13, 0x01);      // software reset
  MicroSecondDelay (2000);
  // Clock 320 kHz, shipping off, auto idle, idle timeout (2 * 2 + 1) * 6.4 ms
  Status |= Write8 (Tcpc, ET7304_RTCTRL8, (1 << 5) | (1 << 3) | 2);
  Status |= Write8 (Tcpc, ET7304_RTCTRL14, 0x0F);      // tTCPCfilter 26.7 us * 15
  Status |= Write8 (Tcpc, ET7304_RTCTRL15, 0x04);      // tDRP 51.2 + 6.4 * 4 ms
  Status |= Write16 (Tcpc, ET7304_RTCTRL16, 330);      // dcSRC.DRP 33 %
  return EFI_ERROR (Status) ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}

STATIC CONST TCPC_CHIP  mChips[] = {
  { "etek,et7304", 0x6DCF, 0x1711, Et7304Init },
};

STATIC CONST CHAR8 *CONST  mRoleNames[]   = { "none", "host", "device" };
STATIC CONST CHAR8 *CONST  mOrientNames[] = { "-", "normal", "reverse" };

STATIC
VOID
SetVbus (
  IN TCPC     *Tcpc,
  IN BOOLEAN  On
  )
{
  FDT_REGULATOR_PROTOCOL  *Vbus;
  EFI_STATUS              Status;

  if ((Tcpc->VbusOn == On) || (Tcpc->VbusPhandle == 0)) {
    return;
  }

  Vbus = FdtDeviceFindProvider (Tcpc->Fdt, &gFdtRegulatorProtocolGuid, Tcpc->VbusPhandle);
  Status = (Vbus != NULL) ? Vbus->Enable (Vbus, On) : EFI_NOT_READY;
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: %a: VBUS %a: %r\n", __func__, Tcpc->Path, On ? "on" : "off", Status));
    return;
  }

  Tcpc->VbusOn = On;
}

/**
  Back to unattached: VBUS off, DRP toggling (initial termination Rd: the
  connector prefers the sink role, "try-power-role").
**/
STATIC
VOID
StartToggling (
  IN TCPC  *Tcpc
  )
{
  SetVbus (Tcpc, FALSE);
  Write8 (Tcpc, TCPC_ROLE_CTRL, ROLE_CTRL_DRP | ROLE_CTRL_RP_DEF | ROLE_CTRL_CC (ROLE_CTRL_CC_RD, ROLE_CTRL_CC_RD));
  MicroSecondDelay (1000);
  Write8 (Tcpc, TCPC_COMMAND, CMD_LOOK4CONNECTION);
  Tcpc->State = StateToggling;
  Tcpc->Count = 0;
}

STATIC
VOID
Publish (
  IN TCPC               *Tcpc,
  IN TYPEC_DATA_ROLE    Role,
  IN TYPEC_ORIENTATION  Orientation
  )
{
  if ((Tcpc->Published.Role == Role) && (Tcpc->Published.Orientation == Orientation)) {
    return;
  }

  Tcpc->Published.Role        = Role;
  Tcpc->Published.Orientation = Orientation;
  Tcpc->Published.Generation++;
  DEBUG ((DEBUG_INFO, "Tcpci: %a: %a, orientation %a\n", Tcpc->Path, mRoleNames[Role], mOrientNames[Orientation]));
}

/**
  Decode a CC status into the role the partner gives us.
**/
STATIC
TYPEC_DATA_ROLE
DecodeCc (
  IN  UINT8              CcStatus,
  OUT TYPEC_ORIENTATION  *Orientation
  )
{
  UINT8  Cc1;
  UINT8  Cc2;

  Cc1          = CC_STATUS_CC1 (CcStatus);
  Cc2          = CC_STATUS_CC2 (CcStatus);
  *Orientation = TypeCOrientationNone;
  if ((CcStatus & CC_STATUS_RESULT_RD) != 0) {
    // We present Rd: the partner is a source if it shows Rp on one line.
    if ((Cc1 != CC_OPEN) != (Cc2 != CC_OPEN)) {
      *Orientation = (Cc1 != CC_OPEN) ? TypeCOrientationNormal : TypeCOrientationReverse;
      return TypeCRoleDevice;
    }

    return TypeCRoleNone;
  }

  // We present Rp: a sink shows Rd on exactly one line (Ra = cable VCONN).
  if ((Cc1 == CC_SRC_RD) != (Cc2 == CC_SRC_RD)) {
    *Orientation = (Cc1 == CC_SRC_RD) ? TypeCOrientationNormal : TypeCOrientationReverse;
    return TypeCRoleHost;
  }

  return TypeCRoleNone;
}

STATIC
VOID
EFIAPI
PollPort (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  TCPC               *Tcpc;
  UINT8              CcStatus;
  UINT8              Power;
  UINT8              Cc;
  TYPEC_DATA_ROLE    Role;
  TYPEC_ORIENTATION  Orientation;
  BOOLEAN            Gone;

  Tcpc = Context;
  if (EFI_ERROR (Read8 (Tcpc, TCPC_CC_STATUS, &CcStatus))) {
    return;
  }

  switch (Tcpc->State) {
    case StateToggling:
    case StateAttachWait:
      if ((CcStatus & CC_STATUS_LOOKING) != 0) {
        Tcpc->State = StateToggling;
        return;
      }

      Role = DecodeCc (CcStatus, &Orientation);
      if (Role == TypeCRoleNone) {
        StartToggling (Tcpc);
        return;
      }

      if ((Tcpc->State != StateAttachWait) || (Role != Tcpc->PendingRole) || (Orientation != Tcpc->PendingOrientation)) {
        Tcpc->State              = StateAttachWait;
        Tcpc->PendingRole        = Role;
        Tcpc->PendingOrientation = Orientation;
        Tcpc->Count              = 0;
        return;
      }

      if (++Tcpc->Count < DEBOUNCE_POLLS) {
        return;
      }

      //
      // Attached: stop toggling, keep the termination that matched, and
      // as source power the partner.
      //
      if (Role == TypeCRoleHost) {
        Write8 (Tcpc, TCPC_ROLE_CTRL, ROLE_CTRL_RP_DEF | ROLE_CTRL_CC (ROLE_CTRL_CC_RP, ROLE_CTRL_CC_RP));
        SetVbus (Tcpc, TRUE);
      } else {
        Write8 (Tcpc, TCPC_ROLE_CTRL, ROLE_CTRL_CC (ROLE_CTRL_CC_RD, ROLE_CTRL_CC_RD));
      }

      Tcpc->State = StateAttached;
      Tcpc->Count = 0;
      Publish (Tcpc, Role, Orientation);
      return;

    case StateAttached:
      //
      // Source: the sink's Rd went away from the active line. Sink: VBUS
      // gone (or the source's Rp).
      //
      Cc = (Tcpc->Published.Orientation == TypeCOrientationNormal) ? CC_STATUS_CC1 (CcStatus) : CC_STATUS_CC2 (CcStatus);
      if (Tcpc->Published.Role == TypeCRoleHost) {
        Gone = Cc != CC_SRC_RD;
      } else {
        Gone = (Cc == CC_OPEN) ||
               (!EFI_ERROR (Read8 (Tcpc, TCPC_POWER_STATUS, &Power)) && ((Power & POWER_STATUS_VBUS_PRES) == 0));
      }

      if (!Gone) {
        Tcpc->Count = 0;
        return;
      }

      if (++Tcpc->Count < DETACH_POLLS) {
        return;
      }

      Publish (Tcpc, TypeCRoleNone, TypeCOrientationNone);
      StartToggling (Tcpc);
      return;
  }
}

STATIC
EFI_STATUS
EFIAPI
TcpcGetState (
  IN  TYPEC_PORT_PROTOCOL  *This,
  OUT TYPEC_PORT_STATE     *State
  )
{
  *State = TCPC_FROM_PORT (This)->Published;
  return EFI_SUCCESS;
}

/**
  Phandle of the first endpoint of ports/port@0 (or of a bare "port"),
  which the USB controller's graph endpoint points at.
**/
STATIC
UINT32
EndpointPhandle (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  INT32   Ports;
  INT32   Port;
  INT32   Endpoint;
  UINT32  Phandle;

  Ports = FdtSubnodeOffset (Fdt, Node, "ports");
  Port  = (Ports >= 0) ? FdtFirstSubnode (Fdt, Ports) : FdtSubnodeOffset (Fdt, Node, "port");
  for (Endpoint = (Port >= 0) ? FdtFirstSubnode (Fdt, Port) : -1; Endpoint >= 0; Endpoint = FdtNextSubnode (Fdt, Endpoint)) {
    Phandle = FdtDeviceGetPhandle (Fdt, Endpoint);
    if (Phandle != 0) {
      return Phandle;
    }
  }

  return 0;
}

//
// ExitBootServices: stop polling and hand the OS a TCPC with the TCPCI reset
// masks. Boot time runs polled (all masks 0); the OS driver (sunxi_usb_typec)
// does not software-reset the chip (the boot supply may be an active sink),
// so masks left at 0 keep ALERT deasserted and UcmTcpciCx never sees e.g. the
// transmit result of a Hard Reset, times out and fails the device.
//
STATIC
VOID
EFIAPI
TcpcExitBootServices (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  TCPC  *Tcpc;

  Tcpc = Context;
  if (Tcpc->PollEvent != NULL) {
    gBS->SetTimer (Tcpc->PollEvent, TimerCancel, 0);
  }

  Write16 (Tcpc, TCPC_ALERT_MASK, 0x7FFF);
  Write8 (Tcpc, TCPC_POWER_STATUS_MASK, 0xFF);
  Write8 (Tcpc, TCPC_FAULT_STATUS_MASK, 0xFF);
  Write16 (Tcpc, TCPC_ALERT, 0xFFFF);
}

STATIC
VOID
TcpcStart (
  IN TCPC  *Tcpc
  )
{
  INT32       Node;
  UINT32      Address;
  UINT16      Vid;
  UINT16      Pid;
  UINT8       Power;
  UINTN       Wait;
  CONST VOID  *Prop;
  EFI_HANDLE  Handle;
  EFI_STATUS  Status;

  Node = FdtPathOffset (Tcpc->Fdt, Tcpc->Path);
  if ((Node < 0) || EFI_ERROR (FdtHelperGetU32 (Tcpc->Fdt, Node, "reg", &Address))) {
    return;
  }

  Tcpc->Address = (UINT16)Address;
  if (EFI_ERROR (Read16 (Tcpc, TCPC_VENDOR_ID, &Vid)) || EFI_ERROR (Read16 (Tcpc, TCPC_PRODUCT_ID, &Pid))) {
    DEBUG ((DEBUG_ERROR, "%a: %a @ 0x%x: not responding\n", __func__, Tcpc->Path, Address));
    return;
  }

  if ((Vid != Tcpc->Chip->VendorId) || (Pid != Tcpc->Chip->ProductId)) {
    DEBUG ((DEBUG_ERROR, "%a: %a: unexpected VID:PID %04x:%04x\n", __func__, Tcpc->Path, Vid, Pid));
    return;
  }

  if ((Tcpc->Chip->Init != NULL) && EFI_ERROR (Tcpc->Chip->Init (Tcpc))) {
    DEBUG ((DEBUG_ERROR, "%a: %a: chip init failed\n", __func__, Tcpc->Path));
    return;
  }

  // Wait for the TCPC to finish its own initialisation (POWER_STATUS.6).
  for (Wait = 0; Wait < 100; Wait++) {
    if (!EFI_ERROR (Read8 (Tcpc, TCPC_POWER_STATUS, &Power)) && ((Power & POWER_STATUS_UNINIT) == 0)) {
      break;
    }

    MicroSecondDelay (1000);
  }

  Write16 (Tcpc, TCPC_ALERT_MASK, 0);                  // polled
  Write8 (Tcpc, TCPC_POWER_STATUS_MASK, 0);
  Write8 (Tcpc, TCPC_FAULT_STATUS_MASK, 0);
  Write16 (Tcpc, TCPC_ALERT, 0xFFFF);
  Write8 (Tcpc, TCPC_COMMAND, CMD_ENABLE_VBUS_DETECT);

  Prop = FdtGetProp (Tcpc->Fdt, Node, "vbus-supply", NULL);
  if (Prop != NULL) {
    Tcpc->VbusPhandle = Fdt32ToCpu (*(CONST UINT32 *)Prop);
  }

  //
  // A previous stage may have left VBUS on: make sure it is off before
  // looking for a partner.
  //
  Tcpc->VbusOn = TRUE;
  StartToggling (Tcpc);
  Tcpc->VbusOn = FALSE;                        // even if the supply was not there yet

  Tcpc->Port.Header.Revision = FDT_PROVIDER_REVISION;
  Tcpc->Port.Header.Phandle  = EndpointPhandle (Tcpc->Fdt, Node);
  Tcpc->Port.GetState        = TcpcGetState;
  Handle                     = NULL;
  Status                     = gBS->InstallMultipleProtocolInterfaces (&Handle, &gTypeCPortProtocolGuid, &Tcpc->Port, NULL);
  if (!EFI_ERROR (Status)) {
    Status = gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, PollPort, Tcpc, &Tcpc->PollEvent);
  }

  if (!EFI_ERROR (Status)) {
    Status = gBS->SetTimer (Tcpc->PollEvent, TimerPeriodic, POLL_PERIOD);
  }

  if (!EFI_ERROR (Status)) {
    Status = gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, TcpcExitBootServices, Tcpc,
                                 &gEfiEventExitBootServicesGuid, &Tcpc->ExitEvent);
  }

  DEBUG ((DEBUG_INFO, "Tcpci: %a @ 0x%x (%a %04x:%04x), endpoint phandle 0x%x: %r\n", Tcpc->Path, Address,
    Tcpc->Chip->Compatible, Vid, Pid, Tcpc->Port.Header.Phandle, Status));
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
  TCPC  *Tcpc;

  Tcpc = Context;
  if (Tcpc->Bus != NULL) {
    return;
  }

  Tcpc->Bus = FindBus (Tcpc->BusPath);
  if (Tcpc->Bus == NULL) {
    return;
  }

  gBS->CloseEvent (Tcpc->BusEvent);
  TcpcStart (Tcpc);
}

EFI_STATUS
EFIAPI
TcpciDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  VOID        *Fdt;
  UINTN       Chip;
  INT32       Node;
  TCPC        *Tcpc;
  EFI_STATUS  Status;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    return EFI_NOT_FOUND;
  }

  for (Chip = 0; Chip < ARRAY_SIZE (mChips); Chip++) {
    for (Node = FdtNodeOffsetByCompatible (Fdt, -1, mChips[Chip].Compatible);
         Node >= 0;
         Node = FdtNodeOffsetByCompatible (Fdt, Node, mChips[Chip].Compatible))
    {
      if (!FdtHelperIsAvailable (Fdt, Node)) {
        continue;
      }

      Tcpc = AllocateZeroPool (sizeof (*Tcpc));
      if (Tcpc == NULL) {
        return EFI_OUT_OF_RESOURCES;
      }

      Tcpc->Fdt  = Fdt;
      Tcpc->Chip = &mChips[Chip];
      if ((FdtGetPath (Fdt, Node, Tcpc->Path, sizeof (Tcpc->Path)) != 0) ||
          (FdtGetPath (Fdt, FdtParentOffset (Fdt, Node), Tcpc->BusPath, sizeof (Tcpc->BusPath)) != 0))
      {
        FreePool (Tcpc);
        continue;
      }

      Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, BusNotify, Tcpc, &Tcpc->BusEvent);
      if (!EFI_ERROR (Status)) {
        Status = gBS->RegisterProtocolNotify (&gFdtI2cBusProtocolGuid, Tcpc->BusEvent, &Tcpc->BusRegistration);
      }

      if (EFI_ERROR (Status)) {
        return Status;
      }

      BusNotify (Tcpc->BusEvent, Tcpc);        // the bus may already be there
    }
  }

  return EFI_SUCCESS;
}
