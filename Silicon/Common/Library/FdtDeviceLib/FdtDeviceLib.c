/** @file
  Consumer side of the device tree provider protocols.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtDeviceLib.h>
#include <Library/FdtLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>

//
// One reference of a "phandle + specifier cells" list.
//
typedef struct {
  UINT32    Phandle;
  INT32     Target;                        // node the phandle points to
  UINT32    Cells[FDT_DEVICE_MAX_CELLS];
  UINT32    CellCount;
} FDT_REF;

typedef struct {
  CONST CHAR8       *Property;
  CONST CHAR8       *CellsName;            // NULL: no specifier cells
  CONST EFI_GUID    *Guid;
} FDT_REF_KIND;

STATIC CONST FDT_REF_KIND  mRefKinds[] = {
  { "clocks",          "#clock-cells",        &gFdtClockProtocolGuid       },
  { "assigned-clocks", "#clock-cells",        &gFdtClockProtocolGuid       },
  { "resets",          "#reset-cells",        &gFdtResetProtocolGuid       },
  { "power-domains",   "#power-domain-cells", &gFdtPowerDomainProtocolGuid },
  { "phys",            "#phy-cells",          &gFdtPhyProtocolGuid         },
};

STATIC CONST EFI_GUID *CONST  mProviderGuids[] = {
  &gFdtClockProtocolGuid,
  &gFdtResetProtocolGuid,
  &gFdtRegulatorProtocolGuid,
  &gFdtPinctrlProtocolGuid,
  &gFdtGpioProtocolGuid,
  &gFdtPowerDomainProtocolGuid,
  &gFdtPhyProtocolGuid,
};

#define PROVIDER_KINDS  ARRAY_SIZE (mProviderGuids)

UINT32
EFIAPI
FdtDeviceGetPhandle (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  CONST UINT32  *Prop;
  INT32         Len;

  Prop = FdtGetProp (Fdt, Node, "phandle", &Len);
  if ((Prop == NULL) || (Len != sizeof (UINT32))) {
    Prop = FdtGetProp (Fdt, Node, "linux,phandle", &Len);
  }

  if ((Prop == NULL) || (Len != sizeof (UINT32))) {
    return 0;
  }

  return Fdt32ToCpu (*Prop);
}

INT32
EFIAPI
FdtDeviceStringIndex (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *ListName,
  IN CONST CHAR8  *Name
  )
{
  CONST CHAR8  *List;
  INT32        Len;
  INT32        Pos;
  INT32        Index;

  List = FdtGetProp (Fdt, Node, ListName, &Len);
  if (List == NULL) {
    return -1;
  }

  for (Pos = 0, Index = 0; Pos < Len; Index++) {
    if (AsciiStrCmp (&List[Pos], Name) == 0) {
      return Index;
    }

    Pos += (INT32)AsciiStrnLenS (&List[Pos], Len - Pos) + 1;
  }

  return -1;
}

STATIC
BOOLEAN
IsFixedClock (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  CONST CHAR8  *Compat;
  INT32        Len;

  Compat = FdtGetProp (Fdt, Node, "compatible", &Len);
  return (Compat != NULL) && (Len > 0) &&
         (FdtStringListContains (Compat, Len, "fixed-clock") == 1);
}

//
// phandle -> node offset. libfdt's FdtNodeOffsetByPhandle() walks the whole
// tree; readiness checks resolve hundreds of phandles every time a provider
// appears, which took seconds per provider. The table is built in one walk
// and an entry is trusted only while the node at that offset still carries
// the phandle (a later FdtSetProp moves offsets: then it is rebuilt).
//
STATIC CONST VOID  *mPhandleFdt;
STATIC UINT32      mPhandleStructSize;
STATIC INT32       *mPhandleOffsets;
STATIC UINT32      mPhandleMax;

STATIC
VOID
BuildPhandleTable (
  IN CONST VOID  *Fdt
  )
{
  INT32   Node;
  UINT32  Phandle;
  UINT32  Max;

  if (mPhandleOffsets != NULL) {
    FreePool (mPhandleOffsets);
    mPhandleOffsets = NULL;
  }

  Max = 0;
  for (Node = 0; Node >= 0; Node = FdtNextNode (Fdt, Node, NULL)) {
    Phandle = FdtDeviceGetPhandle (Fdt, Node);
    if ((Phandle != 0) && (Phandle != MAX_UINT32)) {
      Max = MAX (Max, Phandle);
    }
  }

  mPhandleFdt        = Fdt;
  mPhandleStructSize = Fdt32ToCpu (((CONST FDT_HEADER *)Fdt)->SizeDtStruct);
  mPhandleMax        = 0;
  if ((Max == 0) || (Max > SIZE_64KB)) {
    return;
  }

  mPhandleOffsets = AllocatePool ((Max + 1) * sizeof (INT32));
  if (mPhandleOffsets == NULL) {
    return;
  }

  SetMem32 (mPhandleOffsets, (Max + 1) * sizeof (INT32), (UINT32)-1);
  for (Node = 0; Node >= 0; Node = FdtNextNode (Fdt, Node, NULL)) {
    Phandle = FdtDeviceGetPhandle (Fdt, Node);
    if ((Phandle != 0) && (Phandle <= Max)) {
      mPhandleOffsets[Phandle] = Node;
    }
  }

  mPhandleMax = Max;
}

STATIC
INT32
PhandleOffset (
  IN CONST VOID  *Fdt,
  IN UINT32      Phandle
  )
{
  INT32  Node;
  UINTN  Pass;

  for (Pass = 0; Pass < 2; Pass++) {
    if ((Fdt != mPhandleFdt) || (Fdt32ToCpu (((CONST FDT_HEADER *)Fdt)->SizeDtStruct) != mPhandleStructSize) || (Pass == 1)) {
      BuildPhandleTable (Fdt);
    }

    if ((mPhandleOffsets == NULL) || (Phandle == 0)) {
      break;
    }

    if (Phandle > mPhandleMax) {
      continue;
    }

    Node = mPhandleOffsets[Phandle];
    if ((Node >= 0) && (FdtDeviceGetPhandle (Fdt, Node) == Phandle)) {
      return Node;
    }
  }

  return FdtNodeOffsetByPhandle (Fdt, Phandle);
}

/**
  Fetch entry Index of a phandle list property.
**/
STATIC
EFI_STATUS
GetRef (
  IN  CONST VOID   *Fdt,
  IN  INT32        Node,
  IN  CONST CHAR8  *Property,
  IN  CONST CHAR8  *CellsName OPTIONAL,
  IN  UINTN        Index,
  OUT FDT_REF      *Ref
  )
{
  CONST UINT32  *Prop;
  INT32         Len;
  UINTN         Count;
  UINTN         Pos;
  UINTN         Entry;
  UINT32        Cells;
  CONST UINT32  *CellsProp;
  INT32         CellsLen;
  INT32         Target;
  UINT32        Phandle;
  UINT32        Idx;

  Prop = FdtGetProp (Fdt, Node, Property, &Len);
  if ((Prop == NULL) || (Len <= 0)) {
    return EFI_NOT_FOUND;
  }

  Count = (UINTN)Len / sizeof (UINT32);
  for (Pos = 0, Entry = 0; Pos < Count; Entry++) {
    Phandle = Fdt32ToCpu (Prop[Pos]);
    Target  = PhandleOffset (Fdt, Phandle);
    if (Target < 0) {
      return EFI_NOT_FOUND;
    }

    Cells = 0;
    if (CellsName != NULL) {
      CellsProp = FdtGetProp (Fdt, Target, CellsName, &CellsLen);
      if ((CellsProp != NULL) && (CellsLen == sizeof (UINT32))) {
        Cells = Fdt32ToCpu (*CellsProp);
      }
    }

    if ((Cells > FDT_DEVICE_MAX_CELLS) || (Pos + 1 + Cells > Count)) {
      return EFI_INVALID_PARAMETER;
    }

    if (Entry == Index) {
      Ref->Phandle   = Phandle;
      Ref->Target    = Target;
      Ref->CellCount = Cells;
      for (Idx = 0; Idx < Cells; Idx++) {
        Ref->Cells[Idx] = Fdt32ToCpu (Prop[Pos + 1 + Idx]);
      }

      return EFI_SUCCESS;
    }

    Pos += 1 + Cells;
  }

  return EFI_NOT_FOUND;
}

VOID *
EFIAPI
FdtDeviceFindProvider (
  IN CONST VOID      *Fdt,
  IN CONST EFI_GUID  *Guid,
  IN UINT32          Phandle
  )
{
  EFI_STATUS           Status;
  EFI_HANDLE           *Handles;
  UINTN                HandleCount;
  UINTN                Index;
  FDT_PROVIDER_HEADER  *Header;
  INT32                Node;
  UINT32               NodePhandle;
  VOID                 *Found;

  Status = gBS->LocateHandleBuffer (ByProtocol, (EFI_GUID *)Guid, NULL, &HandleCount, &Handles);
  if (EFI_ERROR (Status)) {
    return NULL;
  }

  Found = NULL;
  for (Node = PhandleOffset (Fdt, Phandle);
       Node >= 0 && Found == NULL;
       Node = FdtParentOffset (Fdt, Node))
  {
    NodePhandle = FdtDeviceGetPhandle (Fdt, Node);
    if (NodePhandle == 0) {
      continue;
    }

    for (Index = 0; Index < HandleCount; Index++) {
      Status = gBS->HandleProtocol (Handles[Index], (EFI_GUID *)Guid, (VOID **)&Header);
      if (!EFI_ERROR (Status) && (Header->Phandle == NodePhandle)) {
        Found = Header;
        break;
      }
    }
  }

  FreePool (Handles);
  return Found;
}

//
// Visit every supply / GPIO style property ("<name>-supply", "<name>-gpios").
//
typedef
BOOLEAN
(*PROPERTY_VISITOR)(
  IN CONST VOID   *Fdt,
  IN CONST CHAR8  *Name,
  IN CONST VOID   *Data,
  IN INT32        Len,
  IN VOID         *Context
  );

STATIC
BOOLEAN
HasSuffix (
  IN CONST CHAR8  *Name,
  IN CONST CHAR8  *Suffix
  )
{
  UINTN  NameLen;
  UINTN  SuffixLen;

  NameLen   = AsciiStrLen (Name);
  SuffixLen = AsciiStrLen (Suffix);
  return (NameLen >= SuffixLen) && (AsciiStrCmp (Name + NameLen - SuffixLen, Suffix) == 0);
}

STATIC
BOOLEAN
ForEachProperty (
  IN CONST VOID        *Fdt,
  IN INT32             Node,
  IN CONST CHAR8       *Suffix,
  IN PROPERTY_VISITOR  Visitor,
  IN VOID              *Context
  )
{
  INT32                  Offset;
  CONST FDT_PROPERTY     *Prop;
  CONST CHAR8            *Name;
  INT32                  Len;

  for (Offset = FdtFirstPropertyOffset (Fdt, Node);
       Offset >= 0;
       Offset = FdtNextPropertyOffset (Fdt, Offset))
  {
    Prop = FdtGetPropertyByOffset (Fdt, Offset, &Len);
    if (Prop == NULL) {
      continue;
    }

    Name = FdtGetString (Fdt, Fdt32ToCpu (Prop->NameOffset), NULL);
    if ((Name == NULL) || !HasSuffix (Name, Suffix)) {
      continue;
    }

    if (!Visitor (Fdt, Name, Prop->Data, Len, Context)) {
      return FALSE;
    }
  }

  return TRUE;
}

STATIC
BOOLEAN
SupplyReady (
  IN CONST VOID   *Fdt,
  IN CONST CHAR8  *Name,
  IN CONST VOID   *Data,
  IN INT32        Len,
  IN VOID         *Context
  )
{
  if (Len != sizeof (UINT32)) {
    return TRUE;
  }

  return FdtDeviceFindProvider (Fdt, &gFdtRegulatorProtocolGuid, Fdt32ToCpu (*(CONST UINT32 *)Data)) != NULL;
}

STATIC
BOOLEAN
GpioReady (
  IN CONST VOID   *Fdt,
  IN CONST CHAR8  *Name,
  IN CONST VOID   *Data,
  IN INT32        Len,
  IN VOID         *Context
  )
{
  if (Len < (INT32)sizeof (UINT32)) {
    return TRUE;   // empty property, e.g. "usb_id_gpio;"
  }

  return FdtDeviceFindProvider (Fdt, &gFdtGpioProtocolGuid, Fdt32ToCpu (*(CONST UINT32 *)Data)) != NULL;
}

/**
  @return TRUE when every provider Node refers to is installed.
**/
STATIC
BOOLEAN
ProvidersReady (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  UINTN    Kind;
  UINTN    Index;
  FDT_REF  Ref;
  INT32    State;
  CHAR8    PinctrlProp[16];

  for (Kind = 0; Kind < ARRAY_SIZE (mRefKinds); Kind++) {
    for (Index = 0; !EFI_ERROR (GetRef (Fdt, Node, mRefKinds[Kind].Property, mRefKinds[Kind].CellsName, Index, &Ref)); Index++) {
      if ((mRefKinds[Kind].Guid == &gFdtClockProtocolGuid) && IsFixedClock (Fdt, Ref.Target)) {
        continue;
      }

      if (FdtDeviceFindProvider (Fdt, mRefKinds[Kind].Guid, Ref.Phandle) == NULL) {
        return FALSE;
      }
    }
  }

  State = FdtDeviceStringIndex (Fdt, Node, "pinctrl-names", "default");
  if (State >= 0) {
    AsciiSPrint (PinctrlProp, sizeof (PinctrlProp), "pinctrl-%d", State);
    for (Index = 0; !EFI_ERROR (GetRef (Fdt, Node, PinctrlProp, NULL, Index, &Ref)); Index++) {
      if (FdtDeviceFindProvider (Fdt, &gFdtPinctrlProtocolGuid, Ref.Phandle) == NULL) {
        return FALSE;
      }
    }
  }

  return ForEachProperty (Fdt, Node, "-supply", SupplyReady, NULL) &&
         ForEachProperty (Fdt, Node, "-gpios", GpioReady, NULL);
}

typedef struct {
  CONST VOID                   *Fdt;
  CHAR8                        *Path;
  FDT_DEVICE_READY_CALLBACK    Callback;
  VOID                         *Context;
  EFI_EVENT                    Events[PROVIDER_KINDS];
  VOID                         *Registrations[PROVIDER_KINDS];
  BOOLEAN                      Done;
} WAITER;

STATIC
VOID
EFIAPI
WaiterNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  WAITER  *Waiter;
  INT32   Node;
  UINTN   Index;

  Waiter = Context;
  if (Waiter->Done) {
    return;
  }

  Node = FdtPathOffset (Waiter->Fdt, Waiter->Path);
  if ((Node < 0) || !ProvidersReady (Waiter->Fdt, Node)) {
    return;
  }

  Waiter->Done = TRUE;
  for (Index = 0; Index < PROVIDER_KINDS; Index++) {
    gBS->CloseEvent (Waiter->Events[Index]);
  }

  Waiter->Callback (Waiter->Fdt, Node, Waiter->Context);
  //
  // The waiter is not freed: CloseEvent() from inside the notify function
  // of the same event is allowed, but other events may still be queued.
  //
}

EFI_STATUS
EFIAPI
FdtDeviceWhenReady (
  IN CONST VOID                 *Fdt,
  IN INT32                      Node,
  IN FDT_DEVICE_READY_CALLBACK  Callback,
  IN VOID                       *Context
  )
{
  WAITER      *Waiter;
  UINTN       Index;
  EFI_STATUS  Status;
  CHAR8       Path[256];

  if (ProvidersReady (Fdt, Node)) {
    Callback (Fdt, Node, Context);
    return EFI_SUCCESS;
  }

  if (FdtGetPath ((VOID *)Fdt, Node, Path, sizeof (Path)) != 0) {
    return EFI_BUFFER_TOO_SMALL;
  }

  Waiter = AllocateZeroPool (sizeof (*Waiter));
  if (Waiter == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Waiter->Fdt      = Fdt;
  Waiter->Path     = AllocateCopyPool (AsciiStrSize (Path), Path);
  Waiter->Callback = Callback;
  Waiter->Context  = Context;
  if (Waiter->Path == NULL) {
    FreePool (Waiter);
    return EFI_OUT_OF_RESOURCES;
  }

  DEBUG ((DEBUG_INFO, "%a: %a waits for its providers\n", __func__, Path));
  for (Index = 0; Index < PROVIDER_KINDS; Index++) {
    Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, WaiterNotify, Waiter, &Waiter->Events[Index]);
    ASSERT_EFI_ERROR (Status);
    Status = gBS->RegisterProtocolNotify (
                    (EFI_GUID *)mProviderGuids[Index],
                    Waiter->Events[Index],
                    &Waiter->Registrations[Index]
                    );
    ASSERT_EFI_ERROR (Status);
  }

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
FdtDeviceSetPinctrlState (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *StateName
  )
{
  INT32                 State;
  CHAR8                 PinctrlProp[16];
  UINTN                 Index;
  FDT_REF               Ref;
  FDT_PINCTRL_PROTOCOL  *Pinctrl;
  EFI_STATUS            Status;

  State = FdtDeviceStringIndex (Fdt, Node, "pinctrl-names", StateName);
  if (State < 0) {
    return EFI_NOT_FOUND;
  }

  AsciiSPrint (PinctrlProp, sizeof (PinctrlProp), "pinctrl-%d", State);
  for (Index = 0; !EFI_ERROR (GetRef (Fdt, Node, PinctrlProp, NULL, Index, &Ref)); Index++) {
    Pinctrl = FdtDeviceFindProvider (Fdt, &gFdtPinctrlProtocolGuid, Ref.Phandle);
    if (Pinctrl == NULL) {
      return EFI_NOT_READY;
    }

    Status = Pinctrl->Apply (Pinctrl, Ref.Phandle);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
FdtDeviceGetSupply (
  IN  CONST VOID              *Fdt,
  IN  INT32                   Node,
  IN  CONST CHAR8             *Supply,
  OUT FDT_REGULATOR_PROTOCOL  **Regulator
  )
{
  CHAR8                   Prop[64];
  FDT_REF                 Ref;
  FDT_REGULATOR_PROTOCOL  *Provider;

  AsciiSPrint (Prop, sizeof (Prop), "%a-supply", Supply);
  if (EFI_ERROR (GetRef (Fdt, Node, Prop, NULL, 0, &Ref))) {
    return EFI_NOT_FOUND;
  }

  Provider = FdtDeviceFindProvider (Fdt, &gFdtRegulatorProtocolGuid, Ref.Phandle);
  if (Provider == NULL) {
    return EFI_NOT_READY;
  }

  *Regulator = Provider;
  return EFI_SUCCESS;
}

STATIC
BOOLEAN
EnableSupply (
  IN CONST VOID   *Fdt,
  IN CONST CHAR8  *Name,
  IN CONST VOID   *Data,
  IN INT32        Len,
  IN VOID         *Context
  )
{
  FDT_REGULATOR_PROTOCOL  *Regulator;
  EFI_STATUS              Status;

  if (Len != sizeof (UINT32)) {
    return TRUE;
  }

  Regulator = FdtDeviceFindProvider (Fdt, &gFdtRegulatorProtocolGuid, Fdt32ToCpu (*(CONST UINT32 *)Data));
  if (Regulator == NULL) {
    *(EFI_STATUS *)Context = EFI_NOT_READY;
    return FALSE;
  }

  Status = Regulator->Enable (Regulator, TRUE);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: %a: %r\n", __func__, Name, Status));
    *(EFI_STATUS *)Context = Status;
    return FALSE;
  }

  return TRUE;
}

#define OP_CLOCK_ENABLE    0
#define OP_CLOCK_SET_RATE  1
#define OP_RESET           2
#define OP_POWER_DOMAIN    3
#define OP_PHY             4
#define OP_PHY_MODE        5

STATIC
EFI_STATUS
ForEachRef (
  IN CONST VOID      *Fdt,
  IN INT32           Node,
  IN CONST CHAR8     *Property,
  IN CONST CHAR8     *CellsName,
  IN CONST EFI_GUID  *Guid,
  IN INTN            OnlyIndex,
  IN UINTN           Op,
  IN BOOLEAN         Flag,
  IN UINT64          Rate
  )
{
  UINTN       Index;
  FDT_REF     Ref;
  VOID        *Provider;
  EFI_STATUS  Status;

  for (Index = 0; !EFI_ERROR (GetRef (Fdt, Node, Property, CellsName, Index, &Ref)); Index++) {
    if ((OnlyIndex >= 0) && ((UINTN)OnlyIndex != Index)) {
      continue;
    }

    if ((Guid == &gFdtClockProtocolGuid) && IsFixedClock (Fdt, Ref.Target)) {
      continue;     // always running; its rate cannot change
    }

    Provider = FdtDeviceFindProvider (Fdt, Guid, Ref.Phandle);
    if (Provider == NULL) {
      DEBUG ((DEBUG_ERROR, "%a: %a[%u]: no provider for phandle 0x%x\n", __func__, Property, Index, Ref.Phandle));
      return EFI_NOT_READY;
    }

    switch (Op) {
      case OP_CLOCK_ENABLE:
        Status = ((FDT_CLOCK_PROTOCOL *)Provider)->Enable (Provider, Ref.Cells, Ref.CellCount, Flag);
        break;
      case OP_CLOCK_SET_RATE:
        Status = ((FDT_CLOCK_PROTOCOL *)Provider)->SetRate (Provider, Ref.Cells, Ref.CellCount, Rate);
        break;
      case OP_RESET:
        Status = ((FDT_RESET_PROTOCOL *)Provider)->Set (Provider, Ref.Cells, Ref.CellCount, Flag);
        break;
      case OP_POWER_DOMAIN:
        Status = ((FDT_POWER_DOMAIN_PROTOCOL *)Provider)->Set (Provider, Ref.Cells, Ref.CellCount, Flag);
        break;
      case OP_PHY:
        Status = ((FDT_PHY_PROTOCOL *)Provider)->Power (Provider, Ref.Phandle, Ref.Cells, Ref.CellCount, Flag);
        break;
      case OP_PHY_MODE:
        Status = (((FDT_PHY_PROTOCOL *)Provider)->SetMode != NULL) ?
                 ((FDT_PHY_PROTOCOL *)Provider)->SetMode (Provider, Ref.Phandle, Ref.Cells, Ref.CellCount, (UINT32)Rate) :
                 EFI_UNSUPPORTED;
        break;
      default:
        Status = EFI_INVALID_PARAMETER;
        break;
    }

    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "%a: %a[%u]: %r\n", __func__, Property, Index, Status));
      return Status;
    }
  }

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
FdtDeviceEnableClocks (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN BOOLEAN     Enable
  )
{
  return ForEachRef (Fdt, Node, "clocks", "#clock-cells", &gFdtClockProtocolGuid, -1, OP_CLOCK_ENABLE, Enable, 0);
}

STATIC
INTN
ClockIndex (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *ClockName OPTIONAL
  )
{
  if (ClockName == NULL) {
    return 0;
  }

  return FdtDeviceStringIndex (Fdt, Node, "clock-names", ClockName);
}

EFI_STATUS
EFIAPI
FdtDeviceGetClockRate (
  IN  CONST VOID   *Fdt,
  IN  INT32        Node,
  IN  CONST CHAR8  *ClockName OPTIONAL,
  OUT UINT64       *Rate
  )
{
  INTN                Index;
  FDT_REF             Ref;
  FDT_CLOCK_PROTOCOL  *Clock;
  CONST UINT32        *Freq;
  INT32               Len;

  Index = ClockIndex (Fdt, Node, ClockName);
  if ((Index < 0) || EFI_ERROR (GetRef (Fdt, Node, "clocks", "#clock-cells", (UINTN)Index, &Ref))) {
    return EFI_NOT_FOUND;
  }

  if (IsFixedClock (Fdt, Ref.Target)) {
    Freq = FdtGetProp (Fdt, Ref.Target, "clock-frequency", &Len);
    if ((Freq == NULL) || (Len != sizeof (UINT32))) {
      return EFI_NOT_FOUND;
    }

    *Rate = Fdt32ToCpu (*Freq);
    return EFI_SUCCESS;
  }

  Clock = FdtDeviceFindProvider (Fdt, &gFdtClockProtocolGuid, Ref.Phandle);
  if (Clock == NULL) {
    return EFI_NOT_READY;
  }

  return Clock->GetRate (Clock, Ref.Cells, Ref.CellCount, Rate);
}

EFI_STATUS
EFIAPI
FdtDeviceSetClockRate (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *ClockName OPTIONAL,
  IN UINT64       Rate
  )
{
  INTN  Index;

  Index = ClockIndex (Fdt, Node, ClockName);
  if (Index < 0) {
    return EFI_NOT_FOUND;
  }

  return ForEachRef (Fdt, Node, "clocks", "#clock-cells", &gFdtClockProtocolGuid, Index, OP_CLOCK_SET_RATE, FALSE, Rate);
}

EFI_STATUS
EFIAPI
FdtDeviceEnableClock (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *ClockName,
  IN BOOLEAN      Enable
  )
{
  INTN  Index;

  Index = FdtDeviceStringIndex (Fdt, Node, "clock-names", ClockName);
  if (Index < 0) {
    return EFI_NOT_FOUND;
  }

  return ForEachRef (Fdt, Node, "clocks", "#clock-cells", &gFdtClockProtocolGuid, Index, OP_CLOCK_ENABLE, Enable, 0);
}

EFI_STATUS
EFIAPI
FdtDeviceSetReset (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *ResetName,
  IN BOOLEAN      Assert
  )
{
  INTN  Index;

  Index = FdtDeviceStringIndex (Fdt, Node, "reset-names", ResetName);
  if (Index < 0) {
    return EFI_NOT_FOUND;
  }

  return ForEachRef (Fdt, Node, "resets", "#reset-cells", &gFdtResetProtocolGuid, Index, OP_RESET, Assert, 0);
}

EFI_STATUS
EFIAPI
FdtDeviceSetResets (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN BOOLEAN     Assert
  )
{
  return ForEachRef (Fdt, Node, "resets", "#reset-cells", &gFdtResetProtocolGuid, -1, OP_RESET, Assert, 0);
}

EFI_STATUS
EFIAPI
FdtDeviceSetPowerDomains (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN BOOLEAN     On
  )
{
  return ForEachRef (Fdt, Node, "power-domains", "#power-domain-cells", &gFdtPowerDomainProtocolGuid, -1, OP_POWER_DOMAIN, On, 0);
}

EFI_STATUS
EFIAPI
FdtDevicePhyPower (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *PhyName OPTIONAL,
  IN BOOLEAN      On
  )
{
  INTN  Index;

  Index = -1;
  if (PhyName != NULL) {
    Index = FdtDeviceStringIndex (Fdt, Node, "phy-names", PhyName);
    if (Index < 0) {
      return EFI_NOT_FOUND;
    }
  }

  return ForEachRef (Fdt, Node, "phys", "#phy-cells", &gFdtPhyProtocolGuid, Index, OP_PHY, On, 0);
}

STATIC
EFI_STATUS
ApplyAssignedClockRates (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  CONST UINT32  *Rates;
  INT32         Len;
  UINTN         Index;
  UINT64        Rate;
  EFI_STATUS    Status;

  Rates = FdtGetProp (Fdt, Node, "assigned-clock-rates", &Len);
  if (Rates == NULL) {
    return EFI_SUCCESS;
  }

  for (Index = 0; Index < (UINTN)Len / sizeof (UINT32); Index++) {
    Rate = Fdt32ToCpu (Rates[Index]);
    if (Rate == 0) {
      continue;
    }

    Status = ForEachRef (Fdt, Node, "assigned-clocks", "#clock-cells", &gFdtClockProtocolGuid, Index, OP_CLOCK_SET_RATE, FALSE, Rate);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
FdtDeviceEnable (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  EFI_STATUS  Status;

  Status = FdtDeviceSetPinctrlState (Fdt, Node, "default");
  if (EFI_ERROR (Status) && (Status != EFI_NOT_FOUND)) {
    return Status;
  }

  Status = EFI_SUCCESS;
  ForEachProperty (Fdt, Node, "-supply", EnableSupply, &Status);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = FdtDeviceSetPowerDomains (Fdt, Node, TRUE);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = ApplyAssignedClockRates (Fdt, Node);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = FdtDeviceEnableClocks (Fdt, Node, TRUE);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return FdtDeviceSetResets (Fdt, Node, FALSE);
}

EFI_STATUS
EFIAPI
FdtDeviceGetGpio (
  IN  CONST VOID       *Fdt,
  IN  INT32            Node,
  IN  CONST CHAR8      *Name,
  IN  UINTN            Index,
  OUT FDT_DEVICE_GPIO  *Gpio
  )
{
  CHAR8    Prop[64];
  FDT_REF  Ref;

  if (Name != NULL) {
    AsciiSPrint (Prop, sizeof (Prop), "%a-gpios", Name);
    if (EFI_ERROR (GetRef (Fdt, Node, Prop, "#gpio-cells", Index, &Ref)) &&
        EFI_ERROR (GetRef (Fdt, Node, Name, "#gpio-cells", Index, &Ref)))      // vendor style: "usb_id_gpio"
    {
      return EFI_NOT_FOUND;
    }
  } else if (EFI_ERROR (GetRef (Fdt, Node, "gpios", "#gpio-cells", Index, &Ref)) &&
             EFI_ERROR (GetRef (Fdt, Node, "gpio", "#gpio-cells", Index, &Ref)))
  {
    return EFI_NOT_FOUND;
  }

  Gpio->Provider = FdtDeviceFindProvider (Fdt, &gFdtGpioProtocolGuid, Ref.Phandle);
  if (Gpio->Provider == NULL) {
    return EFI_NOT_READY;
  }

  CopyMem (Gpio->Cells, Ref.Cells, sizeof (Ref.Cells));
  Gpio->CellCount = Ref.CellCount;
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
FdtDevicePhySetMode (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *PhyName OPTIONAL,
  IN UINT32       Mode
  )
{
  INTN  Index;

  Index = -1;
  if (PhyName != NULL) {
    Index = FdtDeviceStringIndex (Fdt, Node, "phy-names", PhyName);
    if (Index < 0) {
      return EFI_NOT_FOUND;
    }
  }

  return ForEachRef (Fdt, Node, "phys", "#phy-cells", &gFdtPhyProtocolGuid, Index, OP_PHY_MODE, FALSE, Mode);
}
