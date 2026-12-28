/** @file
  Allwinner TWI (I2C) controllers for sunxi_i2c, with the AXP PMIC
  (sunxi_axp_pmic) and its power key (PEK0) as child devices.

  The PMIC's regulators go out as parallel packages, one element per rail
  in the same order: _DSD allows no packages of packages.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/FdtDeviceLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include "Sunxi.h"

#define TWI_HID   "RADXA110"
#define PMIC_HID  "RADXA500"
#define TCPC_HID  "RADXA310"
#define TCPC_COMPATIBLE       "etek,et7304"
#define TCPC_CAPABILITY_UUID  "6b856e62-40f4-4688-bd46-5e888a2260de"
#define PEK_HID   "RADXA501"
#define GT911_HID             "RADXA630"
#define GT911_COMPATIBLE      "goodix,gt911"
#define GT9271_COMPATIBLE     "goodix,gt9271"

#define TWI_DEFAULT_BUS_HZ  100000
#define PMIC_MAX_RAILS      48
#define TWI_COMPATIBLE      "allwinner,sunxi-twi-v101"

STATIC
BOOLEAN
IsAxpPmic (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  );

//
// sunxi_pep gates an R_TWI's bit in R_TWI_BGR_REG while \_SB.TWIn is in Dx.
// The PMIC's TWI is never managed: sunxi_pep sets CPU voltages through it.
// Managed controllers get _DEP PEP0 and sunxi,runtime-idle = 1.
//
#define TWI_R_CCU_BASE  0x07010000
#define TWI_R_BGR       0x19C
#define TWI_RESET_BIT   16

typedef struct {
  UINT64    RegBase;                // controller MMIO base (DT reg)
  UINT32    Bit;                    // n in R_TWI_BGR_REG
  INT32     Node;                   // -2: not decided yet, -1: not managed
  UINT32    Uid;                    // \_SB.TWIn number (dispatch order)
  UINT32    Gate;
} TWI_PEP_PROFILE;

STATIC TWI_PEP_PROFILE  mTwiPep[] = {
  { 0x07084000, 1, -2, 0, 0 },      // s_twi1
};

STATIC UINTN            mGt911Count = 0;

//
// Decide once whether a controller can be handed to the PEP; PEP0 (Begin,
// before any TWI is added) and TWIn both ask. The TWI number is the
// dispatch index: enabled TWI nodes in DT order, as AcpiRunDrivers counts.
//
STATIC
INT32
TwiPepDecide (
  IN     CONST ACPI_CONTEXT  *Context,
  IN OUT TWI_PEP_PROFILE     *Profile
  )
{
  CONST VOID *Fdt = Context->Fdt;
  CONST UINT32 *Clocks;
  UINT64 Base, Size, CcuBase, CcuSize;
  UINT32 Word, Want, Uid = 0;
  INT32 Node, Child, Ccu, Length;

  for (Node = FdtNodeOffsetByCompatible (Fdt, -1, TWI_COMPATIBLE); Node >= 0;
       Node = FdtNodeOffsetByCompatible (Fdt, Node, TWI_COMPATIBLE)) {
    if (!AcpiDtIsEnabled (Fdt, Node)) continue;
    if (!EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size)) && (Base == Profile->RegBase)) break;
    Uid++;
  }
  if (Node < 0) {
    DEBUG ((DEBUG_WARN, "%a: no enabled TWI at 0x%lx; not in DEV2\n", __func__, Profile->RegBase));
    return -1;
  }
  //
  // sunxi_pep's DEV2 allowlist matches the exact ACPI device path and clock
  // tag (e.g. \_SB_.TWI1 / r-twi1-bus-clock for R_TWI_BGR_REG bit 1). Boards
  // or overlays that enable an earlier main-domain TWI shift s_twi1 to a
  // higher _UID; skip PEP gating rather than emitting an unrecognized DEV2 row.
  //
  if (Uid != Profile->Bit) {
    DEBUG ((DEBUG_INFO, "%a: %a dispatched as TWI%u (PEP expects TWI%u); not in DEV2\n",
      __func__, fdt_get_name (Fdt, Node, NULL), Uid, Profile->Bit));
    return -1;
  }
  fdt_for_each_subnode (Child, Fdt, Node) {
    if (IsAxpPmic (Fdt, Child)) {
      DEBUG ((DEBUG_WARN, "%a: TWI%u carries the PMIC; not in DEV2\n", __func__, Uid));
      return -1;
    }
  }
  Clocks = fdt_getprop (Fdt, Node, "clocks", &Length);
  Ccu = (Clocks != NULL) && (Length >= (INT32)sizeof (UINT32)) ? AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (Clocks[0])) : -1;
  if ((Ccu < 0) || EFI_ERROR (AcpiDtGetReg (Fdt, Ccu, 0, &CcuBase, &CcuSize)) ||
      (CcuBase != TWI_R_CCU_BASE) || (CcuSize < TWI_R_BGR + 4)) {
    DEBUG ((DEBUG_WARN, "%a: TWI%u clock controller is not R_CCU; not in DEV2\n", __func__, Uid));
    return -1;
  }
  // The same clock / reset hand-off the boot path did (idempotent).
  if (EFI_ERROR (FdtDeviceEnableClocks (Fdt, Node, TRUE)) || EFI_ERROR (FdtDeviceSetResets (Fdt, Node, FALSE))) {
    DEBUG ((DEBUG_WARN, "%a: TWI%u clocks / reset unavailable; not in DEV2\n", __func__, Uid));
    return -1;
  }
  Profile->Gate = (UINT32)CcuBase + TWI_R_BGR;
  Want          = (1U << Profile->Bit) | (1U << (TWI_RESET_BIT + Profile->Bit));
  Word          = MmioRead32 (Profile->Gate);
  if ((Word & Want) != Want) {
    DEBUG ((DEBUG_WARN, "%a: R_CCU 0x%08x = 0x%08x: TWI%u bus gate off or in reset; not in DEV2\n", __func__, Profile->Gate, Word, Uid));
    return -1;
  }
  Profile->Uid = Uid;
  DEBUG ((DEBUG_INFO, "%a: TWI%u (%a) D-state gated by PEP0: R_CCU 0x%08x = 0x%08x, bit %u\n", __func__, Uid,
    fdt_get_name (Fdt, Node, NULL), Profile->Gate, Word, Profile->Bit));
  return Node;
}

STATIC
TWI_PEP_PROFILE *
TwiPepProfile (
  IN CONST ACPI_CONTEXT  *Context,
  IN UINTN               Index
  )
{
  if (Index >= ARRAY_SIZE (mTwiPep)) return NULL;
  if (mTwiPep[Index].Node == -2) mTwiPep[Index].Node = TwiPepDecide (Context, &mTwiPep[Index]);
  return &mTwiPep[Index];
}

BOOLEAN
SunxiTwiPepProfile (
  IN  CONST ACPI_CONTEXT  *Context,
  IN  UINTN               Index,
  OUT UINT32              *Uid,
  OUT UINT32              *GateAddress
  )
{
  TWI_PEP_PROFILE *Profile = TwiPepProfile (Context, Index);

  if (Profile == NULL) return FALSE;
  *Uid         = Profile->Uid;
  *GateAddress = (Profile->Node >= 0) ? Profile->Gate : 0;
  return TRUE;
}

STATIC
BOOLEAN
TwiPepManaged (
  IN CONST ACPI_CONTEXT  *Context,
  IN INT32               Node,
  IN UINTN               Index
  )
{
  TWI_PEP_PROFILE *Profile;
  UINTN Which;

  for (Which = 0; (Profile = TwiPepProfile (Context, Which)) != NULL; Which++) {
    if ((Profile->Node < 0) || (Profile->Node != Node)) continue;
    if (Profile->Uid != Index) {
      DEBUG ((DEBUG_ERROR, "%a: TWI%u decided as TWI%u; not handed to PEP0\n", __func__, (UINT32)Index, Profile->Uid));
      return FALSE;
    }
    return TRUE;
  }
  return FALSE;
}

//
// DT interrupt type cell (IRQ_TYPE_*).
//
STATIC
CONST CHAR8 *
TriggerName (
  IN UINT32  Type
  )
{
  switch (Type & 0xF) {
    case 1:  return "edge-rising";
    case 2:  return "edge-falling";
    case 4:  return "level-high";
    case 8:  return "level-low";
    default: return NULL;
  }
}

STATIC
BOOLEAN
IsAxpPmic (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  CONST CHAR8 *Compatible = fdt_getprop (Fdt, Node, "compatible", NULL);

  return (Compatible != NULL) && (AsciiStrnCmp (Compatible, "x-powers,axp", 12) == 0) &&
         (AsciiStrStr (Compatible, "-pek") == NULL) && AcpiDtIsEnabled (Fdt, Node);
}

STATIC
UINT64
RailVoltage (
  IN CONST VOID   *Fdt,
  IN INT32        Rail,
  IN CONST CHAR8  *Name
  )
{
  UINT64 Value;

  return EFI_ERROR (AcpiDtGetInteger (Fdt, Rail, Name, &Value)) ? SUNXI_ACPI_UNSPECIFIED : Value;
}

STATIC
VOID
PmicAddRegulators (
  IN OUT AML_BUFFER  *Extra,
  IN OUT UINTN       *Count,
  IN     CONST VOID  *Fdt,
  IN     INT32       Pmic
  )
{
  AML_BUFFER Nodes, Names, Min, Max, AlwaysOn, BootOn, Supplies;
  CONST CHAR8 *Name, *Supply, *RailNames[PMIC_MAX_RAILS];
  CONST UINT32 *Phandle;
  INT32 Container = -1, Child, Rail, Target;
  UINTN Rails = 0;

  fdt_for_each_subnode (Child, Fdt, Pmic) {
    if (AsciiStrnCmp (fdt_get_name (Fdt, Child, NULL), "regulators", 10) == 0) {
      Container = Child;
      break;
    }
  }
  if (Container < 0) return;

  AmlBufferInit (&Nodes);
  AmlBufferInit (&Names);
  AmlBufferInit (&Min);
  AmlBufferInit (&Max);
  AmlBufferInit (&AlwaysOn);
  AmlBufferInit (&BootOn);
  AmlBufferInit (&Supplies);
  fdt_for_each_subnode (Rail, Fdt, Container) {
    if (Rails == PMIC_MAX_RAILS) break;
    Name = fdt_getprop (Fdt, Rail, "regulator-name", NULL);
    Supply = "";
    //
    // A rail's input: vin-supply, or swin-supply on a switch (AXP DC1SW*,
    // which the vendor DT declares per rail).
    //
    Phandle = fdt_getprop (Fdt, Rail, "vin-supply", NULL);
    if (Phandle == NULL) Phandle = fdt_getprop (Fdt, Rail, "swin-supply", NULL);
    if (Phandle != NULL) {
      Target = AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (*Phandle));
      if (Target >= 0) {
        Supply = fdt_getprop (Fdt, Target, "regulator-name", NULL);
        if (Supply == NULL) Supply = "";
      }
    }
    AmlGenString (&Nodes, fdt_get_name (Fdt, Rail, NULL));
    RailNames[Rails] = (Name != NULL) ? Name : fdt_get_name (Fdt, Rail, NULL);
    AmlGenString (&Names, RailNames[Rails]);
    AmlGenInteger (&Min, RailVoltage (Fdt, Rail, "regulator-min-microvolt"));
    AmlGenInteger (&Max, RailVoltage (Fdt, Rail, "regulator-max-microvolt"));
    AmlGenInteger (&AlwaysOn, fdt_getprop (Fdt, Rail, "regulator-always-on", NULL) != NULL);
    AmlGenInteger (&BootOn, fdt_getprop (Fdt, Rail, "regulator-boot-on", NULL) != NULL);
    AmlGenString (&Supplies, Supply);
    Rails++;
  }

  if (Rails != 0) {
    SunxiDsdAddPackage (Extra, Count, "sunxi,regulator-nodes", &Nodes, Rails);
    SunxiDsdAddPackage (Extra, Count, "sunxi,regulator-names", &Names, Rails);
    SunxiDsdAddPackage (Extra, Count, "sunxi,regulator-min-microvolt", &Min, Rails);
    SunxiDsdAddPackage (Extra, Count, "sunxi,regulator-max-microvolt", &Max, Rails);
    SunxiDsdAddPackage (Extra, Count, "sunxi,regulator-always-on", &AlwaysOn, Rails);
    SunxiDsdAddPackage (Extra, Count, "sunxi,regulator-boot-on", &BootOn, Rails);
    SunxiDsdAddPackage (Extra, Count, "sunxi,regulator-supplies", &Supplies, Rails);
    SunxiDvfsAddPmicConsumers (Extra, Count, Fdt, RailNames, Rails);
  }

  AmlBufferFree (&Nodes);
  AmlBufferFree (&Names);
  AmlBufferFree (&Min);
  AmlBufferFree (&Max);
  AmlBufferFree (&AlwaysOn);
  AmlBufferFree (&BootOn);
  AmlBufferFree (&Supplies);
}

STATIC
VOID
PmicAddPowerKey (
  IN OUT AML_BUFFER  *PmicDevice,
  IN     CONST VOID  *Fdt,
  IN     INT32       Pmic
  )
{
  AML_BUFFER Device, Extra;
  CONST CHAR8 *Compatible;
  INT32 Child;
  UINTN Count = 0;

  fdt_for_each_subnode (Child, Fdt, Pmic) {
    Compatible = fdt_getprop (Fdt, Child, "compatible", NULL);
    if ((Compatible == NULL) || (AsciiStrStr (Compatible, "-pek") == NULL) || !AcpiDtIsEnabled (Fdt, Child)) continue;
    AmlBufferInit (&Extra);
    SunxiDsdAddCommon (&Extra, &Count, Fdt);
    AmlBufferInit (&Device);
    AmlGenNameString8 (&Device, "_HID", PEK_HID);
    AmlGenNameInteger (&Device, "_UID", 0);
    DsdtAddDevicePropertiesEx (&Device, Fdt, Child, &Extra, Count);
    AmlGenDevice (PmicDevice, "PEK0", &Device);
    AmlBufferFree (&Device);
    AmlBufferFree (&Extra);
    return;
  }
}

//
// The PMIC's interrupt: a line into the sun8i NMI controller, described by
// the controller's registers and its GIC interrupt.
//
STATIC
BOOLEAN
PmicAddInterrupt (
  IN OUT AML_BUFFER  *Resources,
  IN OUT AML_BUFFER  *Extra,
  IN OUT UINTN       *Count,
  IN     CONST VOID  *Fdt,
  IN     INT32       Pmic
  )
{
  CONST UINT32 *Parent, *Cells;
  CONST CHAR8 *Trigger;
  INT32 Nmi, Length;
  UINT64 Base, Size;
  UINT32 Gsiv, DtFlags;

  Parent = fdt_getprop (Fdt, Pmic, "interrupt-parent", NULL);
  Cells  = fdt_getprop (Fdt, Pmic, "interrupts", &Length);
  if ((Parent == NULL) || (Cells == NULL) || (Length < (INT32)(2 * sizeof (UINT32)))) return FALSE;
  Nmi = AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (*Parent));
  if ((Nmi < 0) || !AcpiDtIsCompatible (Fdt, Nmi, "allwinner,sun8i-nmi")) {
    DEBUG ((DEBUG_WARN, "%a: %a: interrupt parent is not a sun8i NMI controller\n", __func__, fdt_get_name (Fdt, Pmic, NULL)));
    return FALSE;
  }

  Trigger = TriggerName (fdt32_to_cpu (Cells[1]));
  if (EFI_ERROR (AcpiDtGetReg (Fdt, Nmi, 0, &Base, &Size)) || ((Base + Size) > MAX_UINT32) ||
      EFI_ERROR (AcpiDtGetInterrupt (Fdt, Nmi, 0, &Gsiv, &DtFlags)) || (Trigger == NULL))
  {
    DEBUG ((DEBUG_ERROR, "%a: %a: NMI controller cannot be described\n", __func__, fdt_get_name (Fdt, Pmic, NULL)));
    return FALSE;
  }

  AmlGenRdMemory32Fixed (Resources, TRUE, (UINT32)Base, (UINT32)Size);
  AmlGenRdInterrupt (Resources, AML_RD_INT_CONSUMER | (((DtFlags & 0x3) != 0) ? AML_RD_INT_EDGE : 0), &Gsiv, 1);
  SunxiDsdAddInteger (Extra, Count, "sunxi,nmi-input", fdt32_to_cpu (Cells[0]));
  SunxiDsdAddString (Extra, Count, "sunxi,nmi-trigger", Trigger);
  return TRUE;
}

STATIC
VOID
PmicAdd (
  IN OUT AML_BUFFER      *TwiDevice,
  IN OUT ACPI_NAMESPACE  *Namespace,
  IN     CONST VOID      *Fdt,
  IN     INT32           Pmic,
  IN     CONST CHAR8     *TwiPath,
  IN     UINT32          BusHz
  )
{
  AML_BUFFER Device, Resources, Extra;
  UINT64 Address;
  UINTN Count = 0;

  if (EFI_ERROR (AcpiDtGetInteger (Fdt, Pmic, "reg", &Address)) || (Address > 0x7F)) return;

  AmlBufferInit (&Resources);
  AmlBufferInit (&Extra);
  AmlGenRdI2cSerialBus (&Resources, (UINT16)Address, BusHz, TwiPath);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);
  if (!PmicAddInterrupt (&Resources, &Extra, &Count, Fdt, Pmic)) {
    DEBUG ((DEBUG_WARN, "%a: %a published without an interrupt\n", __func__, fdt_get_name (Fdt, Pmic, NULL)));
  }
  PmicAddRegulators (&Extra, &Count, Fdt, Pmic);

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", PMIC_HID);
  AmlGenNameInteger (&Device, "_UID", 0);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Pmic, &Extra, Count);
  PmicAddPowerKey (&Device, Fdt, Pmic);
  AmlGenDevice (TwiDevice, "PMIC", &Device);
  //
  // Rooted path for consumers of its regulators (MMC sunxi,vqmmc-controller).
  //
  AcpiNamespaceRecordVerbatim (Namespace, Pmic, TwiPath, "PMIC");
  DEBUG ((DEBUG_INFO, "%a: %a.PMIC is %a at 0x%02x (%a)\n", __func__, TwiPath, PMIC_HID, (UINT32)Address,
    fdt_get_name (Fdt, Pmic, NULL)));
  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

//
// Key 8, alternate modes, from the DT connector's altmodes/<n> svid + vdo:
// UcmCx (the parser, not UcmTcpciCx) wants one flat package of integers
// {SVID0, VDO0, SVID1, VDO1, ...}: an even, non-zero count, each SVID
// <= 0xFFFF (UcmCx.sys 10.0.28000, routine at RVA 0x30D8C). The VDO is taken
// as the DT gives it, as Linux does. Returns the number of pairs added.
//
STATIC
UINTN
TcpcAddAltModes (
  IN OUT AML_BUFFER  *Caps,
  IN     CONST VOID  *Fdt,
  IN     INT32       Connector
  )
{
  AML_BUFFER Modes, Pair;
  CONST UINT32 *Svid, *Vdo;
  INT32 AltModes, Mode, SvidLength, VdoLength;
  UINTN Count = 0;

  AltModes = FdtSubnodeOffset (Fdt, Connector, "altmodes");
  if (AltModes < 0) return 0;
  AmlBufferInit (&Modes);
  fdt_for_each_subnode (Mode, Fdt, AltModes) {
    Svid = fdt_getprop (Fdt, Mode, "svid", &SvidLength);
    Vdo = fdt_getprop (Fdt, Mode, "vdo", &VdoLength);
    if ((Svid == NULL) || (SvidLength != sizeof (UINT32)) || (fdt32_to_cpu (*Svid) > MAX_UINT16) ||
        (Vdo == NULL) || (VdoLength != sizeof (UINT32)))
    {
      DEBUG ((DEBUG_WARN, "%a: altmode %a has no usable svid / vdo, skipped\n", __func__, fdt_get_name (Fdt, Mode, NULL)));
      continue;
    }
    AmlGenInteger (&Modes, fdt32_to_cpu (*Svid));
    AmlGenInteger (&Modes, fdt32_to_cpu (*Vdo));
    Count++;
  }
  if (Count != 0) {
    AmlBufferInit (&Pair);
    AmlGenInteger (&Pair, 8);
    AmlGenPackage (&Pair, Count * 2, &Modes);
    AmlGenPackage (Caps, 2, &Pair);
    AmlBufferFree (&Pair);
  }
  AmlBufferFree (&Modes);
  return Count;
}

//
// CON0: the Type-C receptacle. Keys follow the UCM enums: 1 = operating
// mode (DFP 1, UFP 2, DRP 4), 4 = 1 PD capable, 5 = power-role mask (sink 1,
// source 2), 6 = source PDOs, 7 = sink PDOs, 8 = alternate modes. Without
// a VBUS switch the connector is UFP / sink only; with one (Source) it is
// DRP, sink + source, with the connector's source-pdos and the DT altmodes
// (entering one, DP, needs the DFP role, so a sink-only connector declares
// none). Its _PLD group (token 0, position 1) is the only USB-C port.
//
STATIC
VOID
TcpcAddConnector (
  IN OUT AML_BUFFER  *TcpcDevice,
  IN     CONST VOID  *Fdt,
  IN     INT32       Tcpc,
  IN     BOOLEAN     Source
  )
{
  AML_BUFFER Device, Value, Elements, Caps, Pair, Pdos;
  CONST UINT32 *Cells = NULL, *SourceCells = NULL;
  INT32 Connector, Length = 0, SourceLength = 0;
  UINTN Index, PdoCount = 0, SourceCount = 0, CapCount = 0;
  UINT32 Keys[][2] = { { 1, 2 }, { 4, 1 }, { 5, 1 } };

  Connector = FdtSubnodeOffset (Fdt, Tcpc, "connector");
  if (Connector >= 0) Cells = fdt_getprop (Fdt, Connector, "sink-pdos", &Length);
  if (Cells != NULL) PdoCount = (UINTN)Length / sizeof (UINT32);
  if (Source && (Connector >= 0)) SourceCells = fdt_getprop (Fdt, Connector, "source-pdos", &SourceLength);
  if (SourceCells != NULL) SourceCount = (UINTN)SourceLength / sizeof (UINT32);
  if (SourceCount != 0) {
    Keys[0][1] = 4;                   // DRP
    Keys[2][1] = 3;                   // sink + source
  } else if (Source) {
    DEBUG ((DEBUG_WARN, "%a: VBUS switch but no source-pdos; CON0 stays sink only\n", __func__));
  }

  AmlBufferInit (&Device);
  AmlGenNameInteger (&Device, "_ADR", 0);

  //
  // _UPC: connectable, type 0x09 (Type-C USB 2.0 and SuperSpeed with switch).
  //
  AmlBufferInit (&Elements);
  AmlGenInteger (&Elements, 0xFF);
  AmlGenInteger (&Elements, 0x09);
  AmlGenInteger (&Elements, 0);
  AmlGenInteger (&Elements, 0);
  AmlBufferInit (&Value);
  AmlGenPackage (&Value, 4, &Elements);
  AmlBufferFree (&Elements);
  AmlGenNameBuffer (&Device, "_UPC", &Value);
  AmlBufferFree (&Value);

  DsdtAddUsbCPld (&Device);           // same _PLD as the URS controller (Usb.c)

  AmlBufferInit (&Caps);
  for (Index = 0; Index < ARRAY_SIZE (Keys); Index++) {
    AmlBufferInit (&Pair);
    AmlGenInteger (&Pair, Keys[Index][0]);
    AmlGenInteger (&Pair, Keys[Index][1]);
    AmlGenPackage (&Caps, 2, &Pair);
    AmlBufferFree (&Pair);
    CapCount++;
  }
  if (SourceCount != 0) {
    AmlBufferInit (&Pdos);
    for (Index = 0; Index < SourceCount; Index++) AmlGenInteger (&Pdos, fdt32_to_cpu (SourceCells[Index]));
    AmlBufferInit (&Pair);
    AmlGenInteger (&Pair, 6);
    AmlGenPackage (&Pair, SourceCount, &Pdos);
    AmlBufferFree (&Pdos);
    AmlGenPackage (&Caps, 2, &Pair);
    AmlBufferFree (&Pair);
    CapCount++;
  }
  if (PdoCount != 0) {
    AmlBufferInit (&Pdos);
    for (Index = 0; Index < PdoCount; Index++) AmlGenInteger (&Pdos, fdt32_to_cpu (Cells[Index]));
    AmlBufferInit (&Pair);
    AmlGenInteger (&Pair, 7);
    AmlGenPackage (&Pair, PdoCount, &Pdos);
    AmlBufferFree (&Pdos);
    AmlGenPackage (&Caps, 2, &Pair);
    AmlBufferFree (&Pair);
    CapCount++;
  } else {
    DEBUG ((DEBUG_WARN, "%a: no sink-pdos; CON0 has no PDO list\n", __func__));
  }
  if (SourceCount != 0) CapCount += TcpcAddAltModes (&Caps, Fdt, Connector) != 0 ? 1 : 0;
  AmlBufferInit (&Elements);
  AmlGenUuid (&Elements, TCPC_CAPABILITY_UUID);
  AmlGenPackage (&Elements, CapCount, &Caps);
  AmlBufferFree (&Caps);
  AmlBufferInit (&Value);
  AmlGenPackage (&Value, 2, &Elements);
  AmlBufferFree (&Elements);
  AmlGenNameBuffer (&Device, "_DSD", &Value);
  AmlBufferFree (&Value);

  AmlGenDevice (TcpcDevice, "CON0", &Device);
  AmlBufferFree (&Device);
}

//
// The TCPC's vbus-supply as a switch the client can drive: a regulator-fixed
// with enable-active-high and "gpio = <&pinctrl bank pin flags>" on a
// published GPIO controller. Anything else (PMIC rail, active-low enable)
// is not described, and the port stays sink only.
//
STATIC
BOOLEAN
TcpcVbusSwitch (
  IN  CONST ACPI_CONTEXT  *Context,
  IN  INT32               Tcpc,
  OUT UINT32              *Pin,
  OUT CONST CHAR8         **Controller
  )
{
  CONST VOID *Fdt = Context->Fdt;
  CONST UINT32 *Phandle, *Cells;
  CONST CHAR8 *Path;
  INT32 Length, Regulator, Target;
  UINT32 Local;

  Phandle = fdt_getprop (Fdt, Tcpc, "vbus-supply", &Length);
  if ((Phandle == NULL) || (Length < (INT32)sizeof (UINT32))) return FALSE;
  Regulator = AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (*Phandle));
  if ((Regulator < 0) || !AcpiDtIsCompatible (Fdt, Regulator, "regulator-fixed") ||
      (fdt_getprop (Fdt, Regulator, "enable-active-high", NULL) == NULL))
  {
    DEBUG ((DEBUG_WARN, "%a: vbus-supply is not an active-high fixed regulator; sink only\n", __func__));
    return FALSE;
  }
  Cells = fdt_getprop (Fdt, Regulator, "gpio", &Length);
  if ((Cells == NULL) || (Length < (INT32)(4 * sizeof (UINT32)))) return FALSE;
  Target = AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (Cells[0]));
  Path   = (Target >= 0) ? AcpiNamespaceLookup (Context->Namespace, Target) : NULL;
  Local  = fdt32_to_cpu (Cells[1]) * 32 + fdt32_to_cpu (Cells[2]);
  if ((Path == NULL) || (Local > MAX_UINT16)) {
    DEBUG ((DEBUG_WARN, "%a: vbus-supply GPIO controller not published; sink only\n", __func__));
    return FALSE;
  }
  *Pin        = Local;
  *Controller = Path;
  DEBUG ((DEBUG_INFO, "%a: VBUS switch %a pin %u\n", __func__, Path, Local));
  return TRUE;
}

//
// USB Type-C port controller on the TWI (RADXA310, sunxi_usb_typec):
// I2cSerialBus, then GpioInt(Level, ActiveLow) from "<vendor>,intr_gpio"
// (<&pinctrl bank pin flags>, controller-local pin bank * 32 + pin).
// vbus-supply, when it is an active-high regulator-fixed with a gpio, adds
// that pin as GpioIo OutputOnly: sunxi_usb_typec drives it to source VBUS
// (a load switch between the 5 V rail and the receptacle).
// sunxi,usb-device-role-locked = 0 (sunxi_usb_typec requires the property):
// the DWC3 behind the port is a URS dual-role controller (RADXA301) that takes
// its role from this connector, and kd uses KDCOM, so the client runs the
// port as DRP. 1 would start the client passive (port kept for KDNET).
//
STATIC
VOID
TcpcAdd (
  IN OUT AML_BUFFER          *TwiDevice,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Tcpc,
  IN     CONST CHAR8         *TwiPath,
  IN     UINT32              BusHz
  )
{
  AML_BUFFER Device, Resources, Extra;
  CONST VOID *Fdt = Context->Fdt;
  CONST UINT32 *Cells;
  CONST CHAR8 *GpioPath;
  UINT64 Address;
  INT32 Length, Target;
  UINT32 Pin, VbusPin = 0;
  CONST CHAR8 *VbusPath = NULL;
  UINTN Count = 0;

  if (EFI_ERROR (AcpiDtGetInteger (Fdt, Tcpc, "reg", &Address)) || (Address > 0x7F)) return;
  Cells = fdt_getprop (Fdt, Tcpc, "et7304,intr_gpio", &Length);
  if ((Cells == NULL) || (Length < (INT32)(4 * sizeof (UINT32)))) {
    DEBUG ((DEBUG_WARN, "%a: %a has no interrupt GPIO; not published\n", __func__, fdt_get_name (Fdt, Tcpc, NULL)));
    return;
  }
  Target   = AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (Cells[0]));
  GpioPath = (Target >= 0) ? AcpiNamespaceLookup (Context->Namespace, Target) : NULL;
  Pin      = fdt32_to_cpu (Cells[1]) * 32 + fdt32_to_cpu (Cells[2]);
  if ((GpioPath == NULL) || (Pin > MAX_UINT16)) {
    DEBUG ((DEBUG_WARN, "%a: interrupt GPIO controller not published; TCPC not published\n", __func__));
    return;
  }

  AmlBufferInit (&Resources);
  AmlGenRdI2cSerialBus (&Resources, (UINT16)Address, BusHz, TwiPath);
  AmlGenRdGpioInt (&Resources, (UINT16)Pin, AML_RD_GPIO_INT_ACTIVE_LOW, 0, GpioPath, NULL, 0);
  if (TcpcVbusSwitch (Context, Tcpc, &VbusPin, &VbusPath)) AmlGenRdGpioOutput (&Resources, (UINT16)VbusPin, VbusPath);

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,usb-device-role-locked", 0);

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", TCPC_HID);
  AmlGenNameInteger (&Device, "_UID", 0);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Tcpc, &Extra, Count);
  TcpcAddConnector (&Device, Fdt, Tcpc, VbusPath != NULL);
  AmlGenDevice (TwiDevice, "TCPC", &Device);
  DEBUG ((DEBUG_INFO, "%a: %a.TCPC is %a at 0x%02x, alert %a pin %u\n", __func__, TwiPath, TCPC_HID,
    (UINT32)Address, GpioPath, Pin));
  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

STATIC
FDT_I2C_BUS_PROTOCOL *
TwiFindI2cBus (
  IN CONST VOID  *Fdt,
  IN INT32       TwiNode
  )
{
  EFI_HANDLE            *Handles = NULL;
  UINTN                 Count = 0;
  UINTN                 Index;
  CHAR8                 TargetPath[128];
  FDT_I2C_BUS_PROTOCOL  *Found = NULL;

  if (FdtGetPath ((VOID *)Fdt, TwiNode, TargetPath, sizeof (TargetPath)) != 0) {
    return NULL;
  }

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gFdtI2cBusProtocolGuid, NULL, &Count, &Handles))) {
    return NULL;
  }

  for (Index = 0; Index < Count; Index++) {
    FDT_I2C_BUS_PROTOCOL  *Bus = NULL;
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

//
// Goodix GT911 capacitive touch controller on a panel TWI (RADXA630,
// sunxi_gt911_touch): probed live on the I2C bus (reg 0x8140 Product ID) so
// absent panels never publish a ghost ACPI device.
//
STATIC
BOOLEAN
Gt911Add (
  IN OUT AML_BUFFER          *TwiDevice,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               TwiNode,
  IN     INT32               Touch,
  IN     CONST CHAR8         *TwiPath,
  IN     UINT32              BusHz,
  IN     UINTN               TouchIndex
  )
{
  AML_BUFFER            Device, Resources, Extra;
  CONST VOID            *Fdt = Context->Fdt;
  FDT_I2C_BUS_PROTOCOL  *Bus;
  CONST UINT32          *Cells;
  CONST CHAR8           *IrqPath, *RstPath = NULL;
  CHAR8                 Name[5];
  UINT64                Address, SizeX = 800, SizeY = 1280;
  UINT16                ProbeAddrs[2];
  UINT16                ActiveAddr = 0;
  UINT8                 RegId[2] = { 0x81, 0x40 };
  UINT8                 Pid[4] = { 0 };
  INT32                 Length, Target;
  UINT32                IrqPin, RstPin = 0;
  UINTN                 Count = 0;

  if (!DsdtDeviceName (Name, "TCH", "TC", TouchIndex)) {
    return FALSE;
  }

  if (EFI_ERROR (AcpiDtGetInteger (Fdt, Touch, "reg", &Address)) || (Address > 0x7F)) {
    return FALSE;
  }

  Bus = TwiFindI2cBus (Fdt, TwiNode);
  if (Bus == NULL) {
    DEBUG ((DEBUG_INFO, "%a: %a I2C bus not ready; %a not published\n", __func__, TwiPath, Name));
    return FALSE;
  }

  ProbeAddrs[0] = (UINT16)Address;
  ProbeAddrs[1] = (Address == 0x14) ? 0x5D : 0x14;
  for (UINTN I = 0; I < 2; I++) {
    if (!EFI_ERROR (Bus->Transfer (Bus, ProbeAddrs[I], RegId, sizeof (RegId), Pid, sizeof (Pid))) &&
        (Pid[0] == '9') && (Pid[1] >= '0') && (Pid[1] <= '9') && (Pid[2] >= '0') && (Pid[2] <= '9'))
    {
      ActiveAddr = ProbeAddrs[I];
      break;
    }
  }

  if (ActiveAddr == 0) {
    DEBUG ((DEBUG_INFO, "%a: no GT911 touch on %a (0x%02x/0x%02x); %a not published\n",
      __func__, TwiPath, ProbeAddrs[0], ProbeAddrs[1], Name));
    return FALSE;
  }

  Cells = fdt_getprop (Fdt, Touch, "irq-gpios", &Length);
  if ((Cells == NULL) || (Length < (INT32)(4 * sizeof (UINT32)))) {
    DEBUG ((DEBUG_WARN, "%a: %a has no irq-gpios; %a not published\n", __func__, fdt_get_name (Fdt, Touch, NULL), Name));
    return FALSE;
  }

  Target  = AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (Cells[0]));
  IrqPath = (Target >= 0) ? AcpiNamespaceLookup (Context->Namespace, Target) : NULL;
  IrqPin  = fdt32_to_cpu (Cells[1]) * 32 + fdt32_to_cpu (Cells[2]);
  if ((IrqPath == NULL) || (IrqPin > MAX_UINT16)) {
    DEBUG ((DEBUG_WARN, "%a: irq-gpios controller not published; %a not published\n", __func__, Name));
    return FALSE;
  }

  Cells = fdt_getprop (Fdt, Touch, "reset-gpios", &Length);
  if ((Cells != NULL) && (Length >= (INT32)(4 * sizeof (UINT32)))) {
    Target  = AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (Cells[0]));
    RstPath = (Target >= 0) ? AcpiNamespaceLookup (Context->Namespace, Target) : NULL;
    RstPin  = fdt32_to_cpu (Cells[1]) * 32 + fdt32_to_cpu (Cells[2]);
    if (RstPin > MAX_UINT16) {
      RstPath = NULL;
    }
  }

  (VOID)AcpiDtGetInteger (Fdt, Touch, "touchscreen-size-x", &SizeX);
  (VOID)AcpiDtGetInteger (Fdt, Touch, "touchscreen-size-y", &SizeY);

  AmlBufferInit (&Resources);
  AmlGenRdI2cSerialBus (&Resources, ActiveAddr, BusHz, TwiPath);
  AmlGenRdGpioInt (
    &Resources,
    (UINT16)IrqPin,
    AML_RD_GPIO_INT_EDGE | AML_RD_GPIO_INT_ACTIVE_BOTH,
    0,
    IrqPath,
    NULL,
    0
    );
  if (RstPath != NULL) {
    AmlGenRdGpioOutput (&Resources, (UINT16)RstPin, RstPath);
  }

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);
  SunxiDsdAddInteger (&Extra, &Count, "touchscreen-size-x", SizeX);
  SunxiDsdAddInteger (&Extra, &Count, "touchscreen-size-y", SizeY);

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", GT911_HID);
  AmlGenNameInteger (&Device, "_UID", mGt911Count++);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Touch, &Extra, Count);
  AmlGenDevice (TwiDevice, Name, &Device);
  DEBUG ((DEBUG_INFO, "%a: %a.%a is %a at 0x%02x (PID=\"%c%c%c%c\"), irq %a pin %u, %lux%lu\n",
    __func__, TwiPath, Name, GT911_HID, ActiveAddr,
    (Pid[0] >= 0x20 && Pid[0] < 0x7F) ? Pid[0] : '.',
    (Pid[1] >= 0x20 && Pid[1] < 0x7F) ? Pid[1] : '.',
    (Pid[2] >= 0x20 && Pid[2] < 0x7F) ? Pid[2] : '.',
    (Pid[3] >= 0x20 && Pid[3] < 0x7F) ? Pid[3] : '.',
    IrqPath, IrqPin, SizeX, SizeY));
  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
  return TRUE;
}

STATIC
VOID
TwiBegin (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context
  )
{
  mGt911Count = 0;
}

STATIC
VOID
TwiAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  AML_BUFFER Device, Resources, Extra;
  CONST VOID *Fdt = Context->Fdt;
  CHAR8 Name[5], Path[16];
  UINT64 BusHz, InputHz = 0;
  UINTN Count = 0, TouchIndex = 0;
  INT32 Child;
  BOOLEAN HavePmic = FALSE, PepManaged;

  if (!DsdtDeviceName (Name, "TWI", "TW", Index)) return;
  PepManaged = TwiPepManaged (Context, Node, Index);
  AmlBufferInit (&Resources);
  if (EFI_ERROR (DsdtAddRegisters (&Resources, Fdt, Node)) ||
      EFI_ERROR (DsdtAddInterrupts (&Resources, Fdt, Node)))
  {
    DEBUG ((DEBUG_ERROR, "%a: %a cannot be described; not published\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    AmlBufferFree (&Resources);
    return;
  }

  if (EFI_ERROR (AcpiDtGetInteger (Fdt, Node, "clock-frequency", &BusHz)) || (BusHz == 0)) {
    BusHz = TWI_DEFAULT_BUS_HZ;
  }

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);
  SunxiDsdAddInteger (&Extra, &Count, "clock-frequency", BusHz);
  if (!EFI_ERROR (FdtDeviceGetClockRate (Fdt, Node, NULL, &InputHz)) && (InputHz != 0)) {
    SunxiDsdAddInteger (&Extra, &Count, "sunxi,input-clock-hz", InputHz);
  } else {
    DEBUG ((DEBUG_ERROR, "%a: %a: input clock rate unknown; sunxi_i2c will refuse it\n", __func__, Name));
  }
  if (PepManaged) SunxiDsdAddInteger (&Extra, &Count, "sunxi,runtime-idle", 1);

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", TWI_HID);
  AmlGenNameInteger (&Device, "_UID", Index);
  if (PepManaged) DsdtAddDependency (&Device, "\\_SB.PEP0");
  DsdtAddCoherency (&Device, Fdt, Node);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  DsdtAddTreePath (&Device, Fdt, Node);

  AsciiSPrint (Path, sizeof (Path), "%a.%a", DSDT_SYSTEM_BUS, Name);
  fdt_for_each_subnode (Child, Fdt, Node) {
    if (!HavePmic && IsAxpPmic (Fdt, Child)) {
      PmicAdd (&Device, Context->Namespace, Fdt, Child, Path, (UINT32)BusHz);
      HavePmic = TRUE;
    } else if (AcpiDtIsCompatible (Fdt, Child, TCPC_COMPATIBLE) && AcpiDtIsEnabled (Fdt, Child)) {
      TcpcAdd (&Device, Context, Child, Path, (UINT32)BusHz);
    } else if ((AcpiDtIsCompatible (Fdt, Child, GT911_COMPATIBLE) ||
                AcpiDtIsCompatible (Fdt, Child, GT9271_COMPATIBLE)) &&
               AcpiDtIsEnabled (Fdt, Child)) {
      if (Gt911Add (&Device, Context, Node, Child, Path, (UINT32)BusHz, TouchIndex)) {
        TouchIndex++;
      }
    }
  }

  AmlGenDevice (Scope, Name, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, Name);
  DEBUG ((DEBUG_INFO, "%a: %a is %a (%a), %u Hz, input %lu Hz\n", __func__, Name, TWI_HID,
    fdt_get_name (Fdt, Node, NULL), (UINT32)BusHz, InputHz));
  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

STATIC CONST CHAR8 *CONST  mTwiCompatible[] = {
  TWI_COMPATIBLE,
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverI2c = {
  .Name       = "sunxi TWI",
  .Compatible = mTwiCompatible,
  .Begin      = TwiBegin,
  .Add        = TwiAdd
};
