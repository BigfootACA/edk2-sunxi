/** @file
  \_SB-wide AML (the platform-wide _OSC) and the DSDT helpers every device
  driver uses: _STR from the tree path, _CCA, _DEP, _DSD from the tree's
  properties.

  Ported from the QcomPkg AcpiTablesDxe DT-to-ACPI generator.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "AcpiTablesDxe.h"
#include "Dsdt.h"
#include <Library/PrintLib.h>

#define DSDT_DSD_UUID                "daffd814-6eba-4d8c-8a91-bc9bbf4aa301"
#define DSDT_HIERARCHY_UUID          "dbb8e3e6-5886-4ba6-8795-1319f52a966b"
#define DSDT_CHILD_PREFIX            "CHD"
#define DSDT_CHILD_SHORT             "CH"
#define DSDT_TREE_COMPATIBLE_ID      "PRP0001"
#define DSDT_TREE_OSI_FEATURE        "Module Device"
#define DSDT_TREE_STA_PRESENT        0x0F
#define DSDT_TREE_STA_ABSENT         0x00
#define DSDT_SERIAL_BUS_STA_PRESENT  0x0F
#define SYSTEM_OSC_UUID           "0811b06e-4a27-44f9-8d60-3cbbc22e7b48"
#define SYSTEM_OSC_REVISION       1
#define SYSTEM_OSC_DWORD_CONTROL  1
#define SYSTEM_OSC_PCLPI          BIT7
#define SYSTEM_OSC_GRANT          SYSTEM_OSC_PCLPI

STATIC
VOID
CommonBegin (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context
  )
{
  AmlGenOsc (Scope, SYSTEM_OSC_UUID, SYSTEM_OSC_REVISION, SYSTEM_OSC_DWORD_CONTROL, SYSTEM_OSC_GRANT);
}

VOID
DsdtAddTreePath (
  IN OUT AML_BUFFER  *Device,
  IN     CONST VOID  *Fdt,
  IN     INT32       Node
  )
{
  CHAR8 Path[DSDT_MAX_TREE_PATH];
  if (fdt_get_path (Fdt, Node, Path, sizeof (Path)) != 0) {
    DEBUG ((
      DEBUG_WARN,
      "%a: %a has no path that fits in %u characters\n",
      __func__, fdt_get_name (Fdt, Node, NULL), (UINT32)sizeof (Path)
    ));
    return;
  }
  AmlGenNameUnicode (Device, "_STR", Path);
}

//
// _PLD (revision 2, 20 bytes; bit fields per ACPI 6.5 section 6.1.8) of the
// board's USB-C port: group token 0, position 1. The Type-C connector (UCM)
// and the URS dual-role controller behind it publish the same _PLD: UcmCx and
// UrsCx both read _PLD, and that match is how UcmCx sends the connector's data
// role (URS PortTypeDfp/Ufp hardware events) to the right URS controller.
//
STATIC
VOID
PldSetBits (
  IN OUT UINT8   *Pld,
  IN     UINTN   Bit,
  IN     UINTN   Width,
  IN     UINT32  Value
  )
{
  UINTN Index;

  for (Index = 0; Index < Width; Index++) {
    if ((Value & (1U << Index)) != 0) Pld[(Bit + Index) / 8] |= (UINT8)(1U << ((Bit + Index) % 8));
  }
}

VOID
DsdtAddUsbCPld (
  IN OUT AML_BUFFER  *Device
  )
{
  AML_BUFFER Elements, Value;
  UINT8 Pld[20];

  ZeroMem (Pld, sizeof (Pld));
  PldSetBits (Pld, 0, 7, 2);             // revision
  PldSetBits (Pld, 7, 1, 1);             // ignore color
  PldSetBits (Pld, 64, 1, 1);            // user visible
  PldSetBits (Pld, 67, 3, 6);            // panel: unknown
  PldSetBits (Pld, 74, 4, 7);            // shape: unknown
  PldSetBits (Pld, 79, 8, 0);            // group token
  PldSetBits (Pld, 87, 8, 1);            // group position
  PldSetBits (Pld, 128, 32, MAX_UINT32); // offsets not provided
  AmlBufferInit (&Elements);
  AmlGenBufferValue (&Elements, Pld, sizeof (Pld));
  AmlBufferInit (&Value);
  AmlGenPackage (&Value, 1, &Elements);
  AmlBufferFree (&Elements);
  AmlGenNameBuffer (Device, "_PLD", &Value);
  AmlBufferFree (&Value);
}

//
// TRUE when a usb-role-switch controller's OF graph (port/endpoint
// remote-endpoint) reaches a node with a "usb-c-connector" child: its owner,
// e.g. a Type-C port controller (ports/port@0/endpoint@0 <-> xhci2 port/endpoint@0).
//
BOOLEAN
DsdtRoleSwitchHasUsbC (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  CONST UINT32 *Phandle;
  INT32 Port, Endpoint, Owner, Child, Length, Up;

  fdt_for_each_subnode (Port, Fdt, Node) {
    if (AsciiStrnCmp (fdt_get_name (Fdt, Port, NULL), "port", 4) != 0) continue;
    fdt_for_each_subnode (Endpoint, Fdt, Port) {
      Phandle = fdt_getprop (Fdt, Endpoint, "remote-endpoint", &Length);
      if ((Phandle == NULL) || (Length != sizeof (UINT32))) continue;
      Owner = AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (*Phandle));
      // endpoint -> port[@n] -> (ports ->) owner: look for the connector on the way up
      for (Up = 0; (Up < 3) && (Owner >= 0); Up++) {
        Owner = fdt_parent_offset (Fdt, Owner);
        if (Owner < 0) break;
        fdt_for_each_subnode (Child, Fdt, Owner) {
          if (AcpiDtIsCompatible (Fdt, Child, "usb-c-connector")) return TRUE;
        }
      }
    }
  }
  return FALSE;
}

VOID
DsdtAddCoherency (
  IN OUT AML_BUFFER  *Device,
  IN     CONST VOID  *Fdt,
  IN     INT32       Node
  )
{
  AmlGenNameInteger (Device, "_CCA", AcpiDtIsCoherent (Fdt, Node) ? 1 : 0);
}

VOID
DsdtAddDependencies (
  IN OUT AML_BUFFER          *Device,
  IN     CONST CHAR8 *CONST  *Paths,
  IN     UINTN               Count
  )
{
  AML_BUFFER Elements, Value;
  UINTN Index;
  AmlBufferInit (&Elements);
  for (Index = 0; Index < Count; Index++) AmlGenNameRef (&Elements, Paths[Index]);
  AmlBufferInit (&Value);
  AmlGenPackage (&Value, Count, &Elements);
  AmlGenNameBuffer (Device, "_DEP", &Value);
  AmlBufferFree (&Value);
  AmlBufferFree (&Elements);
}

VOID
DsdtAddDependency (
  IN OUT AML_BUFFER   *Device,
  IN     CONST CHAR8  *Path
  )
{
  DsdtAddDependencies (Device, &Path, 1);
}

//
// A device tree's "compatible" is a list, most specific first, and a driver
// may be bound by any entry in it.  Hand the whole list over, not just the
// name that happens to come first.
//
VOID
DsdtAddDevicePropertiesFull (
  IN OUT AML_BUFFER        *Device,
  IN     CONST VOID        *Fdt,
  IN     INT32             Node,
  IN     CONST AML_BUFFER  *Extra,
  IN     UINTN             ExtraCount,
  IN     CONST AML_BUFFER  *Children,
  IN     UINTN             ChildCount
  )
{
  AML_BUFFER Names, List, Pair, Property, Properties, Elements, Value, Links;
  CONST CHAR8 *Compatible;
  INT32 Length, Used;
  UINTN Count = 0;
  Compatible = AcpiDtCompatible (Fdt, Node, &Length);
  if (!Compatible || (Length <= 0)) return;
  AmlBufferInit (&Names);
  for (Used = 0; Used < Length; Used += (INT32)AsciiStrLen (Compatible + Used) + 1) {
    AmlGenString (&Names, Compatible + Used);
    Count++;
  }
  AmlBufferInit (&List);
  AmlGenPackage (&List, Count, &Names);
  AmlBufferFree (&Names);
  AmlBufferInit (&Pair);
  AmlGenString (&Pair, "compatible");
  AmlBufferAppendBuffer (&Pair, &List);
  AmlBufferFree (&List);
  AmlBufferInit (&Property);
  AmlGenPackage (&Property, 2, &Pair);
  AmlBufferFree (&Pair);
  if (Extra && ExtraCount) AmlBufferAppendBuffer (&Property, Extra);
  AmlBufferInit (&Properties);
  AmlGenPackage (&Properties, 1 + ExtraCount, &Property);
  AmlBufferFree (&Property);
  AmlBufferInit (&Elements);
  AmlGenUuid (&Elements, DSDT_DSD_UUID);
  AmlBufferAppendBuffer (&Elements, &Properties);
  AmlBufferFree (&Properties);
  if (Children && ChildCount) {
    AmlGenUuid (&Elements, DSDT_HIERARCHY_UUID);
    AmlBufferInit (&Links);
    AmlGenPackage (&Links, ChildCount, Children);
    AmlBufferAppendBuffer (&Elements, &Links);
    AmlBufferFree (&Links);
  }
  AmlBufferInit (&Value);
  AmlGenPackage (&Value, (Children && ChildCount) ? 4 : 2, &Elements);
  AmlBufferFree (&Elements);
  AmlGenNameBuffer (Device, "_DSD", &Value);
  AmlBufferFree (&Value);
}

VOID
DsdtAddDevicePropertiesEx (
  IN OUT AML_BUFFER        *Device,
  IN     CONST VOID        *Fdt,
  IN     INT32             Node,
  IN     CONST AML_BUFFER  *Extra,
  IN     UINTN             ExtraCount
  )
{
  DsdtAddDevicePropertiesFull (Device, Fdt, Node, Extra, ExtraCount, NULL, 0);
}

STATIC
UINTN
DsdtChildProperties (
  IN OUT AML_BUFFER  *Members,
  IN     CONST VOID  *Fdt,
  IN     INT32       Node
  )
{
  CONST CHAR8 *Name;
  INT32 Property;
  UINTN Count = 0;
  if (DsdtAddCellsProperty (Members, Fdt, Node, "reg")) Count++;
  fdt_for_each_property_offset (Property, Fdt, Node) {
    if (!fdt_getprop_by_offset (Fdt, Property, &Name, NULL)) continue;
    if (AsciiStrCmp (Name, "reg") == 0) continue;
    if (AsciiStrCmp (Name, "phandle") == 0) continue;
    if (AsciiStrCmp (Name, "linux,phandle") == 0) continue;
    if (DsdtAddTreeProperty (Members, Fdt, Node, Name)) Count++;
  }
  return Count;
}

UINTN
DsdtAddChildNodes (
  IN OUT AML_BUFFER  *Device,
  IN OUT AML_BUFFER  *Links,
  IN     CONST VOID  *Fdt,
  IN     INT32       Node
  )
{
  AML_BUFFER Members, Package, Elements, Value, Pair;
  CHAR8 Name[5];
  INT32 Child;
  UINTN Properties, Count = 0;
  fdt_for_each_subnode (Child, Fdt, Node) {
    if (!AcpiDtIsEnabled (Fdt, Child)) continue;
    if (!DsdtDeviceName (Name, DSDT_CHILD_PREFIX, DSDT_CHILD_SHORT, Count)) break;
    AmlBufferInit (&Members);
    Properties = DsdtChildProperties (&Members, Fdt, Child);
    if (Properties == 0) {
      DEBUG ((
        DEBUG_WARN,
        "%a: %a has nothing that can be carried; not published\n",
        __func__, fdt_get_name (Fdt, Child, NULL)
      ));
      AmlBufferFree (&Members);
      continue;
    }
    AmlBufferInit (&Package);
    AmlGenPackage (&Package, Properties, &Members);
    AmlBufferFree (&Members);
    AmlBufferInit (&Elements);
    AmlGenUuid (&Elements, DSDT_DSD_UUID);
    AmlBufferAppendBuffer (&Elements, &Package);
    AmlBufferFree (&Package);
    AmlBufferInit (&Value);
    AmlGenPackage (&Value, 2, &Elements);
    AmlBufferFree (&Elements);
    AmlGenNameBuffer (Device, Name, &Value);
    AmlBufferFree (&Value);
    AmlBufferInit (&Pair);
    AmlGenString (&Pair, fdt_get_name (Fdt, Child, NULL));
    AmlGenNameRef (&Pair, Name);
    AmlGenPackage (Links, 2, &Pair);
    AmlBufferFree (&Pair);
    Count++;
  }
  return Count;
}

VOID
DsdtAddDeviceProperties (
  IN OUT AML_BUFFER  *Device,
  IN     CONST VOID  *Fdt,
  IN     INT32       Node
  )
{
  AML_BUFFER Extra;
  CONST CHAR8 *Name;
  INT32 Property;
  UINTN Count = 0;
  AmlBufferInit (&Extra);
  if (DsdtAddTreeProperty (&Extra, Fdt, Node, "reg-names")) Count++;
  if (DsdtAddTreeProperty (&Extra, Fdt, Node, "interrupt-names")) Count++;
  fdt_for_each_property_offset (Property, Fdt, Node) {
    if (!fdt_getprop_by_offset (Fdt, Property, &Name, NULL)) continue;
    if (Name[0] != '#') continue;
    if (DsdtAddTreeProperty (&Extra, Fdt, Node, Name)) Count++;
  }
  DsdtAddDevicePropertiesEx (Device, Fdt, Node, &Extra, Count);
  AmlBufferFree (&Extra);
}

BOOLEAN
DsdtAddReferenceProperty (
  IN OUT AML_BUFFER          *Property,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     CONST CHAR8         *DtName,
  IN     CONST CHAR8         *CellsName
  )
{
  AML_BUFFER Members, List, Pair;
  CONST UINT32 *Cells;
  CONST CHAR8 *Path;
  INT32 Length, Cursor, Target;
  UINT64 Args;
  UINTN Count = 0, Index;
  Cells = fdt_getprop (Context->Fdt, Node, DtName, &Length);
  if (!Cells || (Length < (INT32)sizeof (UINT32))) return FALSE;
  Length /= (INT32)sizeof (UINT32);
  AmlBufferInit (&Members);
  for (Cursor = 0; Cursor < Length; ) {
    Target = AcpiDtNodeByPhandle (Context->Fdt, fdt32_to_cpu (Cells[Cursor]));
    Cursor++;
    Args = 0;
    if ((Target >= 0) && CellsName)
      AcpiDtGetInteger (Context->Fdt, Target, CellsName, &Args);
    Path = (Target >= 0) ? AcpiNamespaceLookup (Context->Namespace, Target) : NULL;
    if (!Path) {
      DEBUG ((
        DEBUG_WARN,
        "%a: %a's %a names a device these tables do not publish\n",
        __func__, fdt_get_name (Context->Fdt, Node, NULL), DtName
      ));
      AmlGenInteger (&Members, 0);
      Count++;
      Cursor += (INT32)Args;
      continue;
    }
    AmlGenNameRef (&Members, Path);
    Count++;
    for (Index = 0; (Index < Args) && (Cursor < Length); Index++, Cursor++) {
      AmlGenInteger (&Members, fdt32_to_cpu (Cells[Cursor]));
      Count++;
    }
  }
  if (Count == 0) {
    AmlBufferFree (&Members);
    return FALSE;
  }
  AmlBufferInit (&List);
  AmlGenPackage (&List, Count, &Members);
  AmlBufferFree (&Members);
  AmlBufferInit (&Pair);
  AmlGenString (&Pair, DtName);
  AmlBufferAppendBuffer (&Pair, &List);
  AmlBufferFree (&List);
  AmlGenPackage (Property, 2, &Pair);
  AmlBufferFree (&Pair);
  return TRUE;
}

//
// A property that is a plain list of cells carries no phandle and means the
// same thing in either firmware description, so it can be handed over as it
// stands.  The caller decides which ones are worth carrying.
//
BOOLEAN
DsdtAddCellsProperty (
  IN OUT AML_BUFFER  *Property,
  IN     CONST VOID  *Fdt,
  IN     INT32       Node,
  IN     CONST CHAR8 *DtName
  )
{
  AML_BUFFER Members, Package, Pair;
  CONST UINT32 *Cells;
  INT32 Length, Index;
  UINTN Count;
  Cells = fdt_getprop (Fdt, Node, DtName, &Length);
  if (!Cells || (Length < (INT32)sizeof (UINT32))) return FALSE;
  Count = (UINTN)(Length / sizeof (UINT32));
  AmlBufferInit (&Members);
  for (Index = 0; Index < (INT32)Count; Index++)
    AmlGenInteger (&Members, fdt32_to_cpu (Cells[Index]));
  AmlBufferInit (&Package);
  AmlGenPackage (&Package, Count, &Members);
  AmlBufferFree (&Members);
  AmlBufferInit (&Pair);
  AmlGenString (&Pair, DtName);
  AmlBufferAppendBuffer (&Pair, &Package);
  AmlBufferFree (&Package);
  AmlGenPackage (Property, 2, &Pair);
  AmlBufferFree (&Pair);
  return TRUE;
}

//
// Without the binding only strings, empty (true) properties and '#' cells
// can go into _DSD: any other cell array may be a phandle, meaningless to
// the OS.
//
// Number of strings in a property, 0 if it is not a string list.
//
STATIC
UINTN
DsdtPropertyStringCount (
  IN CONST CHAR8  *Value,
  IN INT32        Length
  )
{
  INT32 Index;
  UINTN Count = 0, Since = 0;
  if (Length < 2) return 0;
  if (Value[Length - 1] != '\0') return 0;
  for (Index = 0; Index < Length; Index++) {
    if (Value[Index] == '\0') {
      if (Since == 0) return 0;         // an empty string in the middle
      Count++;
      Since = 0;
      continue;
    }
    if ((Value[Index] < 0x20) || (Value[Index] > 0x7E)) return 0;
    Since++;
  }
  return Count;
}

BOOLEAN
DsdtAddTreeProperty (
  IN OUT AML_BUFFER   *Property,
  IN     CONST VOID   *Fdt,
  IN     INT32        Node,
  IN     CONST CHAR8  *DtName
  )
{
  AML_BUFFER Pair, Members, List;
  CONST CHAR8 *Value;
  INT32 Length, Used;
  UINTN Strings;
  Value = fdt_getprop (Fdt, Node, DtName, &Length);
  if (!Value || (Length < 0)) return FALSE;
  Strings = DsdtPropertyStringCount (Value, Length);
  AmlBufferInit (&Pair);
  AmlGenString (&Pair, DtName);
  if (Length == 0) {
    AmlGenInteger (&Pair, 1);
  } else if (Strings == 1) {
    AmlGenString (&Pair, Value);
  } else if (Strings > 1) {
    AmlBufferInit (&Members);
    for (Used = 0; Used < Length; Used += (INT32)AsciiStrLen (Value + Used) + 1)
      AmlGenString (&Members, Value + Used);
    AmlBufferInit (&List);
    AmlGenPackage (&List, Strings, &Members);
    AmlBufferFree (&Members);
    AmlBufferAppendBuffer (&Pair, &List);
    AmlBufferFree (&List);
  } else if ((DtName[0] == '#') && (Length == (INT32)sizeof (UINT32))) {
    AmlGenInteger (&Pair, fdt32_to_cpu (*(CONST UINT32 *)Value));
  } else {
    AmlBufferFree (&Pair);
    return FALSE;
  }
  AmlGenPackage (Property, 2, &Pair);
  AmlBufferFree (&Pair);
  return TRUE;
}

//
// A GPIO named in the tree becomes two things: a GpioIo descriptor in _CRS,
// which is how ACPI names a pin, and a _DSD property that gives that
// descriptor the name the driver asks for.  The property's package is
// { <the device itself>, <resource index>, <pin index>, <active low> }.
//
BOOLEAN
DsdtAddGpioProperty (
  IN OUT AML_BUFFER          *Resources,
  IN OUT AML_BUFFER          *Property,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     CONST CHAR8         *DtName,
  IN     CONST CHAR8         *SelfPath,
  IN     UINTN               Index
  )
{
  AML_BUFFER Members, Package, Pair;
  CONST UINT32 *Cells;
  CONST CHAR8 *ControllerPath;
  INT32 Length, Controller;
  UINT32 Pin, Flags;
  Cells = fdt_getprop (Context->Fdt, Node, DtName, &Length);
  if (!Cells || (Length < (INT32)(3 * sizeof (UINT32)))) return FALSE;
  Controller = AcpiDtNodeByPhandle (Context->Fdt, fdt32_to_cpu (Cells[0]));
  ControllerPath = AcpiNamespaceLookup (Context->Namespace, Controller);
  if (!ControllerPath) return FALSE;
  Pin   = fdt32_to_cpu (Cells[1]);
  Flags = fdt32_to_cpu (Cells[2]);
  if (Pin > MAX_UINT16) return FALSE;
  AmlGenRdGpioIo (Resources, (UINT16)Pin, (BOOLEAN)((Flags & 1) != 0), ControllerPath);
  AmlBufferInit (&Members);
  AmlGenNameRef (&Members, SelfPath);
  AmlGenInteger (&Members, Index);
  AmlGenInteger (&Members, 0);
  AmlGenInteger (&Members, (Flags & 1) != 0);
  AmlBufferInit (&Package);
  AmlGenPackage (&Package, 4, &Members);
  AmlBufferFree (&Members);
  AmlBufferInit (&Pair);
  AmlGenString (&Pair, DtName);
  AmlBufferAppendBuffer (&Pair, &Package);
  AmlBufferFree (&Package);
  AmlGenPackage (Property, 2, &Pair);
  AmlBufferFree (&Pair);
  return TRUE;
}

//
// Devices without a vendor _HID are PRP0001 (match on _DSD compatible).
// They all share that _HID, so _UID is numbered here, not per driver.
//
STATIC UINTN  mTreeHardwareIdCount = 0;

VOID
DsdtResetTreeHardwareIds (
  VOID
  )
{
  mTreeHardwareIdCount = 0;
}

VOID
DsdtAddTreeHardwareId (
  IN OUT AML_BUFFER  *Device
  )
{
  AmlGenNameString8 (Device, "_HID", DSDT_TREE_COMPATIBLE_ID);
  AmlGenNameInteger (Device, "_UID", mTreeHardwareIdCount);
  mTreeHardwareIdCount++;
}

VOID
DsdtAddTreeOnlyStatus (
  IN OUT AML_BUFFER  *Device
  )
{
  AML_BUFFER Body, Predicate, Then, Value;
  AmlBufferInit (&Body);
  AmlBufferInit (&Predicate);
  AmlBufferInit (&Then);
  AmlBufferInit (&Value);
  AmlGenNameRef (&Predicate, "\\_OSI");
  AmlGenString (&Predicate, DSDT_TREE_OSI_FEATURE);
  AmlGenInteger (&Value, DSDT_TREE_STA_PRESENT);
  AmlGenReturn (&Then, &Value);
  AmlGenIfElse (&Body, &Predicate, &Then, NULL);
  AmlBufferFree (&Value);
  AmlBufferInit (&Value);
  AmlGenInteger (&Value, DSDT_TREE_STA_ABSENT);
  AmlGenReturn (&Body, &Value);
  AmlGenMethod (Device, "_STA", 0, FALSE, &Body);
  AmlBufferFree (&Value);
  AmlBufferFree (&Then);
  AmlBufferFree (&Predicate);
  AmlBufferFree (&Body);
}

VOID
DsdtAddTreeCompatibleId (
  IN OUT AML_BUFFER  *Device
  )
{
  DsdtAddCompatibleIds (Device, NULL);
}

//
// _CID is a list in preference order, so a device can offer a vendor
// identifier to the operating system that has a driver for it and the
// tree-derived one to the operating system that reads the tree.  Both are
// true of the same device; which one is used is the reader's business.
//
VOID
DsdtAddCompatibleIds (
  IN OUT AML_BUFFER   *Device,
  IN     CONST CHAR8  *First
  )
{
  AML_BUFFER Elements, Value;
  UINTN Count = 1;
  AmlBufferInit (&Elements);
  if (First) {
    AmlGenString (&Elements, First);
    Count++;
  }
  AmlGenString (&Elements, DSDT_TREE_COMPATIBLE_ID);
  AmlBufferInit (&Value);
  AmlGenPackage (&Value, Count, &Elements);
  AmlGenNameBuffer (Device, "_CID", &Value);
  AmlBufferFree (&Value);
  AmlBufferFree (&Elements);
}

STATIC
CONST DSDT_SERIAL_BUS_PART *
DsdtSerialBusPart (
  IN CONST VOID                  *Fdt,
  IN INT32                       Root,
  IN CONST DSDT_SERIAL_BUS_PART  *Parts,
  IN UINTN                       PartCount
  )
{
  UINTN Index;
  if (Root < 0) return NULL;
  for (Index = 0; Index < PartCount; Index++)
    if (AcpiDtCompatibleContains (Fdt, Root, Parts[Index].Part)) return &Parts[Index];
  return NULL;
}

STATIC
VOID
DsdtAddDmaDependencies (
  IN OUT AML_BUFFER          *Device,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node
  )
{
  CONST UINT32 *Dmas;
  CONST CHAR8 **Paths;
  CONST CHAR8 *Path;
  INT32 Length, Provider;
  UINT64 Cells;
  UINTN Position, Count, Index, Words;
  BOOLEAN Valid = TRUE;

  Dmas = fdt_getprop (Context->Fdt, Node, "dmas", &Length);
  if ((Dmas == NULL) || (Length <= 0) || ((Length % sizeof (UINT32)) != 0)) return;
  Words = (UINTN)Length / sizeof (UINT32);
  Paths = AllocateZeroPool (Words * sizeof (*Paths));
  if (Paths == NULL) return;
  Count = 0;
  for (Position = 0; Position < Words;) {
    Provider = AcpiDtNodeByPhandle (Context->Fdt, fdt32_to_cpu (Dmas[Position++]));
    if ((Provider < 0) ||
        EFI_ERROR (AcpiDtGetInteger (Context->Fdt, Provider, "#dma-cells", &Cells)) ||
        (Cells > Words - Position)) { Valid = FALSE; break; }
    Position += (UINTN)Cells;
    Path = AcpiNamespaceLookup (Context->Namespace, Provider);
    if (Path == NULL) continue;
    for (Index = 0; Index < Count; Index++)
      if (AsciiStrCmp (Paths[Index], Path) == 0) break;
    if (Index == Count) Paths[Count++] = Path;
  }
  if (Valid && (Count != 0)) DsdtAddDependencies (Device, Paths, Count);
  FreePool (Paths);
}

STATIC
VOID
DsdtAddSerialBusString (
  IN OUT AML_BUFFER  *Device,
  IN     CONST VOID  *Fdt,
  IN     INT32       Node
  )
{
  CONST UINT32 *Dmas;
  INT32 Length, Provider;
  UINT64 Cells;
  UINTN Block;
  CHAR8 Text[24];

  Dmas = fdt_getprop (Fdt, Node, "dmas", &Length);
  if ((Dmas != NULL) && (Length >= (INT32)(4 * sizeof (UINT32)))) {
    Provider = AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (Dmas[0]));
    if ((Provider >= 0) &&
        !EFI_ERROR (AcpiDtGetInteger (Fdt, Provider, "#dma-cells", &Cells)) &&
        (Cells == 3) &&
        GpiBlockNumber (Fdt, Provider, &Block)) {
      AsciiSPrint (Text, sizeof (Text), "QUP_%u_SE_%u", (UINT32)Block, fdt32_to_cpu (Dmas[2]));
      AmlGenNameUnicode (Device, "_STR", Text);
      return;
    }
  }
  DsdtAddTreePath (Device, Fdt, Node);
}

BOOLEAN
DsdtAddSerialBusController (
  IN OUT AML_BUFFER                  *Scope,
  IN     CONST ACPI_CONTEXT          *Context,
  IN     INT32                       Node,
  IN     UINTN                       Index,
  IN     CONST CHAR8                 *NamePrefix,
  IN     CONST CHAR8                 *NameShort,
  IN     CONST DSDT_SERIAL_BUS_PART  *Parts,
  IN     UINTN                       PartCount
  )
{
  AML_BUFFER Device, Resources;
  CHAR8 Name[5];
  CONST DSDT_SERIAL_BUS_PART *Part = DsdtSerialBusPart (Context->Fdt, fdt_path_offset (Context->Fdt, "/"), Parts, PartCount);
  if (!Part) return FALSE;
  AmlBufferInit (&Resources);
  if (EFI_ERROR (DsdtAddDtResources (&Resources, Context->Fdt, Node))) {
    AmlBufferFree (&Resources);
    return FALSE;
  }
  if (!DsdtDeviceName (Name, NamePrefix, NameShort, Index)) {
    DEBUG ((
      DEBUG_WARN,
      "%a: more than a hundred %a controllers; %a has no name\n",
      __func__, NamePrefix, fdt_get_name (Context->Fdt, Node, NULL)
    ));
    AmlBufferFree (&Resources);
    return FALSE;
  }
  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", Part->Hid);
  AmlGenNameInteger (&Device, "_UID", Index);
  AmlGenNameInteger (&Device, "_STA", DSDT_SERIAL_BUS_STA_PRESENT);
  DsdtAddCoherency (&Device, Context->Fdt, Node);
  DsdtAddCompatibleIds (&Device, Part->Cid);
  DsdtAddDmaDependencies (&Device, Context, Node);
  DsdtAddDeviceProperties (&Device, Context->Fdt, Node);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddSerialBusString (&Device, Context->Fdt, Node);
  AmlGenDevice (Scope, Name, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, Name);
  AmlBufferFree (&Device);
  AmlBufferFree (&Resources);
  return TRUE;
}

VOID
DsdtReportSerialBus (
  IN CONST CHAR8  *NamePrefix,
  IN UINTN        Found,
  IN UINTN        Published
  )
{
  if (Found == Published) {
    if (Published)
      DEBUG ((DEBUG_INFO, "%a: %u %a controllers\n", __func__, (UINT32)Published, NamePrefix));
    return;
  }
  DEBUG ((
    DEBUG_WARN,
    "%a: %u of %u %a controllers not published; this part has no known _HID\n",
    __func__, (UINT32)(Found - Published), (UINT32)Found, NamePrefix
  ));
}

CONST ACPI_DRIVER  gAcpiDriverCommon = {
  .Name  = "platform",
  .Begin = CommonBegin
};
