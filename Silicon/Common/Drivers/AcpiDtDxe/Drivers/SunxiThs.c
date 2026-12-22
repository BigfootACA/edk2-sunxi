/** @file
  A733 THS hotspot sensor (\_SB.THS0, RADXA510) for sunxi_thermal_sensor,
  with SID calibration in _DSD, and the aggregate zone \_TZ.TZHS read
  through the Microsoft thermal _DSM. No trip points: no hotspot policy is
  approved yet.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/FdtDeviceLib.h>
#include <Library/IoLib.h>
#include <Library/PrintLib.h>
#include "Sunxi.h"
#include "AmlCode.h"

#define THS_HID             "RADXA510"
#define THS_PATH            "\\_SB.THS0"
#define THS_ZONE            "\\_TZ.TZHS"
#define THS_SID_COMPATIBLE  "allwinner,sunxi-sid"
#define THS_THERMAL_DSM     "14d399cd-7a27-4b18-8fb4-7cb7b9f4e500"

//
// The eFuse words sit at SID + 0x200 (the sunxi SID's efuse window, as in
// Linux sunxi-sid's value_offset); the offsets are within the efuse.
//
#define THS_SID_EFUSE_BASE  0x200
STATIC CONST UINT32  mThsCalibrationOffsets[] = { 0x44, 0x48, 0x4C };

//
// The SID words the driver calibrates with; FALSE when the SID is not
// described or the words are not readable.
//
STATIC
BOOLEAN
ThsReadCalibration (
  IN  CONST VOID  *Fdt,
  OUT UINT32      *Words
  )
{
  UINT64 Base, Size;
  INT32 Sid;
  UINTN Index;

  Sid = AcpiDtFindCompatible (Fdt, THS_SID_COMPATIBLE);
  if ((Sid < 0) || EFI_ERROR (AcpiDtGetReg (Fdt, Sid, 0, &Base, &Size)) || (Size < THS_SID_EFUSE_BASE + 0x50)) return FALSE;
  for (Index = 0; Index < ARRAY_SIZE (mThsCalibrationOffsets); Index++) {
    Words[Index] = MmioRead32 ((UINTN)Base + THS_SID_EFUSE_BASE + mThsCalibrationOffsets[Index]);
  }
  //
  // An unprogrammed (or unreadable) efuse reads as zeros: no calibration.
  //
  return (Words[0] | Words[1] | Words[2]) != 0;
}

STATIC
VOID
ThsAddZone (
  IN OUT AML_BUFFER  *Scope
  )
{
  STATIC CONST UINT8 Functions0[] = { 0x05 };     // functions 0 and 2
  STATIC CONST AML_DSM_FUNCTION Functions[] = {
    { .FunctionIndex = 0, .Kind = AmlDsmReturnBuffer, .Bytes = Functions0, .Size = sizeof (Functions0) },
    { .FunctionIndex = 2, .Kind = AmlDsmReturnString, .Method = THS_PATH },  // Microsoft sample: Return ("\\_SB.TSEN")
  };
  AML_BUFFER Zone, Elements, Value;

  AmlBufferInit (&Zone);
  AmlBufferInit (&Elements);
  AmlGenNameRef (&Elements, THS_PATH);
  AmlBufferInit (&Value);
  AmlGenPackage (&Value, 1, &Elements);
  AmlBufferFree (&Elements);
  AmlGenNameBuffer (&Zone, "_DEP", &Value);
  AmlBufferFree (&Value);
  AmlGenDsm (&Zone, THS_THERMAL_DSM, Functions, ARRAY_SIZE (Functions));
  AmlGenThermalZone (Scope, THS_ZONE, &Zone);
  AmlBufferFree (&Zone);
}

//
// Per-channel sensors: \_SB.THS0.SENn, _HID RADXA512,
// one per physical channel, and one zone each. Channel order and roles
// follow the sun60iw2p1 device tree's thermal-zones (thermal-sensors =
// <&ths n>): 0 cpul (A55), 1 ddr, 2 npu, 3 cpub (A76), 4 gpu. The zone gets
// _CRT from that DT zone's "critical" trip; the CPU zones also get a passive
// trip (ThsAddPassive); GPU/NPU zones wait for a cooling-device interface.
//
#define THS_CHANNELS             5
#define THS_CHANNEL_HID          "RADXA512"
#define THS_CHANNEL_COMPATIBLE   "allwinner,sun60iw2p1-ths-channel"

STATIC CONST CHAR8 *CONST  mThsChannelZone[THS_CHANNELS] = {
  "\\_TZ.TZCL", "\\_TZ.TZDR", "\\_TZ.TZNP", "\\_TZ.TZCB", "\\_TZ.TZGP"
};

//
// The DT thermal zone that reads <&ths Channel>; negative when none.
//
STATIC
INT32
ThsZoneNode (
  IN CONST VOID  *Fdt,
  IN INT32       ThsNode,
  IN UINT32      Channel
  )
{
  INT32 Zones, Zone, Length;
  UINT32 Phandle;
  CONST UINT32 *Sensors;

  Phandle = fdt_get_phandle (Fdt, ThsNode);
  Zones = fdt_path_offset (Fdt, "/thermal-zones");
  if ((Phandle == 0) || (Zones < 0)) return -1;
  fdt_for_each_subnode (Zone, Fdt, Zones) {
    Sensors = fdt_getprop (Fdt, Zone, "thermal-sensors", &Length);
    if ((Sensors != NULL) && (Length == 8) && (fdt32_to_cpu (Sensors[0]) == Phandle) &&
        (fdt32_to_cpu (Sensors[1]) == Channel)) return Zone;
  }
  return -1;
}

//
// The "critical" trip of a DT thermal zone, in tenths of kelvin; 0 when the
// tree gives none.
//
STATIC
UINT32
ThsCriticalTrip (
  IN CONST VOID  *Fdt,
  IN INT32       Zone
  )
{
  INT32 Trips, Trip, Length;
  CONST UINT32 *Temperature;
  CONST CHAR8 *Type;

  if (Zone < 0) return 0;
  Trips = FdtSubnodeOffset (Fdt, Zone, "trips");
  if (Trips < 0) return 0;
  fdt_for_each_subnode (Trip, Fdt, Trips) {
    Type = fdt_getprop (Fdt, Trip, "type", &Length);
    Temperature = fdt_getprop (Fdt, Trip, "temperature", &Length);
    if ((Type == NULL) || (Temperature == NULL) || (Length != 4) || (AsciiStrCmp (Type, "critical") != 0)) continue;
    //
    // millidegrees Celsius -> tenths of kelvin; only plausible values.
    //
    if (((INT32)fdt32_to_cpu (*Temperature) < 60000) || ((INT32)fdt32_to_cpu (*Temperature) > 125000)) return 0;
    return (UINT32)(((INT32)fdt32_to_cpu (*Temperature) + 273150 + 50) / 100);
  }
  return 0;
}

//
// Windows throttles from _PSV. Default to 15 K below _CRT. A zone with
// edk2,use-passive-trip may request an earlier target via a CPU cooling
// map. Fan maps do not select _PSV. _PSL covers the entire CPU cluster.
//
#define THS_PASSIVE_MARGIN  150     // 15 K, in tenths of kelvin
#define THS_PSL_MAX         16

STATIC
UINT32
ThsCpuPassiveTrip (
  IN CONST VOID  *Fdt,
  IN INT32       Zone,
  IN INT32       Map,
  IN UINT32      Limit
  )
{
  CONST UINT32 *Cell;
  CONST CHAR8  *Type;
  INT32        Trip, Trips, Length, MilliCelsius;
  UINT32       Target;

  Cell = fdt_getprop (Fdt, Map, "trip", &Length);
  if ((Cell == NULL) || (Length != sizeof (*Cell))) return Limit;
  Trip = fdt_node_offset_by_phandle (Fdt, fdt32_to_cpu (*Cell));
  Trips = FdtSubnodeOffset (Fdt, Zone, "trips");
  if ((Trip < 0) || (Trips < 0) || (fdt_parent_offset (Fdt, Trip) != Trips)) return Limit;
  Type = fdt_getprop (Fdt, Trip, "type", &Length);
  if ((Type == NULL) || (Length != sizeof ("passive")) ||
      (CompareMem (Type, "passive", sizeof ("passive")) != 0)) return Limit;
  Cell = fdt_getprop (Fdt, Trip, "temperature", &Length);
  if ((Cell == NULL) || (Length != sizeof (*Cell))) return Limit;
  MilliCelsius = (INT32)fdt32_to_cpu (*Cell);
  if ((MilliCelsius < 40000) || (MilliCelsius > 125000)) return Limit;
  Target = (UINT32)((MilliCelsius + 273150 + 50) / 100);
  return MIN (Target, Limit);
}

//
// Adds the processors of the cpu-map cluster that holds Cpu to Paths.
//
STATIC
VOID
ThsAddCluster (
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Cpu,
  IN OUT CONST CHAR8         **Paths,
  IN OUT UINTN               *Count
  )
{
  CONST VOID *Fdt = Context->Fdt;
  INT32 Map, Cluster, Core, Node, Length;
  CONST UINT32 *Ref;
  CONST CHAR8 *Path;
  BOOLEAN Holds;
  UINTN Index;

  Map = fdt_path_offset (Fdt, "/cpus/cpu-map");
  if (Map < 0) return;
  fdt_for_each_subnode (Cluster, Fdt, Map) {
    Holds = FALSE;
    fdt_for_each_subnode (Core, Fdt, Cluster) {
      Ref = fdt_getprop (Fdt, Core, "cpu", &Length);
      if ((Ref != NULL) && (Length == 4) && (fdt_node_offset_by_phandle (Fdt, fdt32_to_cpu (*Ref)) == Cpu)) Holds = TRUE;
    }
    if (!Holds) continue;
    fdt_for_each_subnode (Core, Fdt, Cluster) {
      Ref = fdt_getprop (Fdt, Core, "cpu", &Length);
      if ((Ref == NULL) || (Length != 4)) continue;
      Node = fdt_node_offset_by_phandle (Fdt, fdt32_to_cpu (*Ref));
      Path = (Node >= 0) ? AcpiNamespaceLookup (Context->Namespace, Node) : NULL;
      if (Path == NULL) continue;
      for (Index = 0; (Index < *Count) && (AsciiStrCmp (Paths[Index], Path) != 0); Index++) {
      }
      if ((Index == *Count) && (*Count < THS_PSL_MAX)) Paths[(*Count)++] = Path;
    }
    return;
  }
}

STATIC
VOID
ThsAddPassive (
  IN OUT AML_BUFFER          *Body,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Zone,
  IN     UINT32              Critical
  )
{
  CONST VOID *Fdt = Context->Fdt;
  CONST CHAR8 *Paths[THS_PSL_MAX];
  CONST UINT32 *Cells;
  CONST CHAR8 *Type;
  AML_BUFFER Elements, Value;
  INT32 Maps, Map, Device, Length, TypeLength, Cell;
  UINT32 Passive;
  BOOLEAN UsePassiveTrip;
  UINTN Count = 0, Index;

  if ((Zone < 0) || (Critical <= THS_PASSIVE_MARGIN)) return;
  Passive = Critical - THS_PASSIVE_MARGIN;
  Maps = FdtSubnodeOffset (Fdt, Zone, "cooling-maps");
  if (Maps < 0) return;
  UsePassiveTrip = (fdt_getprop (Fdt, Zone, "edk2,use-passive-trip", &Length) != NULL) && (Length == 0);
  fdt_for_each_subnode (Map, Fdt, Maps) {
    //
    // cooling-device = <&dev min max>, possibly repeated.
    //
    Cells = fdt_getprop (Fdt, Map, "cooling-device", &Length);
    if (Cells == NULL) continue;
    for (Cell = 0; Cell + 3 <= Length / 4; Cell += 3) {
      Device = fdt_node_offset_by_phandle (Fdt, fdt32_to_cpu (Cells[Cell]));
      Type = (Device >= 0) ? fdt_getprop (Fdt, Device, "device_type", &TypeLength) : NULL;
      if ((Type != NULL) && (TypeLength == sizeof ("cpu")) &&
          (CompareMem (Type, "cpu", sizeof ("cpu")) == 0)) {
        ThsAddCluster (Context, Device, Paths, &Count);
        if (UsePassiveTrip) Passive = ThsCpuPassiveTrip (Fdt, Zone, Map, Passive);
      }
    }
  }
  if (Count == 0) return;

  AmlGenNameInteger (Body, "_PSV", Passive);
  AmlGenNameInteger (Body, "_TC1", 2);
  AmlGenNameInteger (Body, "_TC2", 5);
  AmlGenNameInteger (Body, "_TSP", 10);    // tenths of a second
  AmlBufferInit (&Elements);
  for (Index = 0; Index < Count; Index++) AmlGenNameRef (&Elements, Paths[Index]);
  AmlBufferInit (&Value);
  AmlGenPackage (&Value, Count, &Elements);
  AmlBufferFree (&Elements);
  AmlGenNameBuffer (Body, "_PSL", &Value);
  AmlBufferFree (&Value);
}

STATIC
VOID
ThsAddChannelZone (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     CONST CHAR8         *Zone,
  IN     CONST CHAR8         *Sensor,
  IN     INT32               DtZone,
  IN     UINT32              Critical
  )
{
  STATIC CONST UINT8 Functions0[] = { 0x05 };     // functions 0 and 2
  AML_DSM_FUNCTION Functions[2];
  AML_BUFFER Body, Elements, Value;

  ZeroMem (Functions, sizeof (Functions));
  Functions[0].FunctionIndex = 0;
  Functions[0].Kind = AmlDsmReturnBuffer;
  Functions[0].Bytes = Functions0;
  Functions[0].Size = sizeof (Functions0);
  Functions[1].FunctionIndex = 2;
  Functions[1].Kind = AmlDsmReturnString;
  Functions[1].Method = Sensor;

  AmlBufferInit (&Body);
  AmlBufferInit (&Elements);
  AmlGenNameRef (&Elements, Sensor);
  AmlBufferInit (&Value);
  AmlGenPackage (&Value, 1, &Elements);
  AmlBufferFree (&Elements);
  AmlGenNameBuffer (&Body, "_DEP", &Value);
  AmlBufferFree (&Value);
  AmlGenDsm (&Body, THS_THERMAL_DSM, Functions, ARRAY_SIZE (Functions));
  if (Critical != 0) AmlGenNameInteger (&Body, "_CRT", Critical);
  ThsAddPassive (&Body, Context, DtZone, Critical);
  AmlGenThermalZone (Scope, Zone, &Body);
  AmlBufferFree (&Body);
}

//
// The SENn children inside THS0's body; zones go to Scope.
//
STATIC
VOID
ThsAddChannels (
  IN OUT AML_BUFFER          *Device,
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node
  )
{
  CONST VOID *Fdt = Context->Fdt;
  CHAR8 Name[5], Path[24];
  AML_BUFFER Child, Extra;
  UINTN Count;
  UINT32 Channel, Critical;
  INT32 DtZone;

  for (Channel = 0; Channel < THS_CHANNELS; Channel++) {
    AsciiSPrint (Name, sizeof (Name), "SEN%u", Channel);
    AsciiSPrint (Path, sizeof (Path), "%a.%a", THS_PATH, Name);
    AmlBufferInit (&Extra);
    Count = 0;
    SunxiDsdAddCommon (&Extra, &Count, Fdt);
    SunxiDsdAddInteger (&Extra, &Count, "sunxi,ths-channel", Channel);
    AmlBufferInit (&Child);
    AmlGenNameString8 (&Child, "_HID", THS_CHANNEL_HID);
    AmlGenNameInteger (&Child, "_UID", Channel);
    SunxiAddDeviceProperties (&Child, THS_CHANNEL_COMPATIBLE, &Extra, Count);
    AmlGenDevice (Device, Name, &Child);
    AmlBufferFree (&Child);
    AmlBufferFree (&Extra);
    DtZone   = ThsZoneNode (Fdt, Node, Channel);
    Critical = ThsCriticalTrip (Fdt, DtZone);
    ThsAddChannelZone (Scope, Context, mThsChannelZone[Channel], Path, DtZone, Critical);
    DEBUG ((DEBUG_INFO, "%a: %a (%a) zone %a, _CRT %u dK\n", __func__, Path, THS_CHANNEL_HID,
      mThsChannelZone[Channel], Critical));
  }
}

STATIC
VOID
ThsAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  AML_BUFFER Device, Resources, Extra, Words, Zones;
  CONST VOID *Fdt = Context->Fdt;
  UINT32 Calibration[ARRAY_SIZE (mThsCalibrationOffsets)];
  UINTN Count = 0, Word;
  EFI_STATUS Status;

  if (Index != 0) {
    DEBUG ((DEBUG_WARN, "%a: only one THS is described; %a skipped\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    return;
  }
  AmlBufferInit (&Resources);
  if (EFI_ERROR (DsdtAddRegisters (&Resources, Fdt, Node))) {
    DEBUG ((DEBUG_ERROR, "%a: THS registers cannot be described; not published\n", __func__));
    AmlBufferFree (&Resources);
    return;
  }
  if (!ThsReadCalibration (Fdt, Calibration)) {
    DEBUG ((DEBUG_ERROR, "%a: SID calibration words unreadable; THS0 not published\n", __func__));
    AmlBufferFree (&Resources);
    return;
  }

  //
  // The driver needs the block clocked and out of reset; nothing else
  // owns it.
  //
  Status = FdtDeviceEnableClocks (Fdt, Node, TRUE);
  if (!EFI_ERROR (Status)) Status = FdtDeviceSetResets (Fdt, Node, FALSE);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: THS clocks / reset: %r; THS0 not published\n", __func__, Status));
    AmlBufferFree (&Resources);
    return;
  }

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);
  AmlBufferInit (&Words);
  for (Word = 0; Word < ARRAY_SIZE (Calibration); Word++) AmlGenInteger (&Words, Calibration[Word]);
  SunxiDsdAddPackage (&Extra, &Count, "sunxi,ths-calibration", &Words, ARRAY_SIZE (Calibration));
  AmlBufferFree (&Words);

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", THS_HID);
  AmlGenNameInteger (&Device, "_UID", 0);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  AmlBufferInit (&Zones);
  ThsAddChannels (&Device, &Zones, Context, Node);
  AmlGenDevice (Scope, "THS0", &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, "THS0");
  ThsAddZone (Scope);
  AmlBufferAppendBuffer (Scope, &Zones);
  AmlBufferFree (&Zones);
  DEBUG ((DEBUG_INFO, "%a: THS0 is %a (%a), calibration %08x %08x %08x; zone %a, no trips\n", __func__, THS_HID,
    fdt_get_name (Fdt, Node, NULL), Calibration[0], Calibration[1], Calibration[2], THS_ZONE));
  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

STATIC CONST CHAR8 *CONST  mThsCompatible[] = {
  "allwinner,sun60iw2p1-ths",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiThs = {
  .Name       = "sunxi THS",
  .Compatible = mThsCompatible,
  .Add        = ThsAdd
};
