/** @file
  Allwinner SMHC controllers (\_SB.SDCn, RADXA210) for sunxi_mmc. An
  external card detect becomes GpioInt + GpioIo on the same pin plus the
  pin and polarity in _DSD (sdport reads a GpioIo as active low).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/FdtDeviceLib.h>
#include "Sunxi.h"

#define MMC_HID  "RADXA210"
//
// Module clock for a controller UEFI left unconfigured: the 24 MHz the
// UEFI-initialised SDC0 runs from.
//
#define MMC_DEFAULT_MODULE_HZ  24000000

STATIC CONST CHAR8 *CONST  mMmcFlags[] = {
  "non-removable",
  "cap-sdio-irq",
  "cap-sd-highspeed",
  "cap-mmc-highspeed",
  "sd-uhs-sdr50",
  "sd-uhs-ddr50",
  "sd-uhs-sdr104",
  "mmc-ddr-1_8v",
  "mmc-hs200-1_8v",
  "no-1-8-v",
};

//
// Each TM4 word holds four packed sample delays. Zero is a valid tap.
// Pass the exact DT cells through so the OS can select a tap for the
// actual card clock and confirm it using CMD21.
//
STATIC CONST CHAR8 *CONST  mMmcHs200Delays[] = {
  "sdc_tm4_sm3_freq0",
  "sdc_tm4_sm3_freq1"
};

//
// Node of the phandle in a single-cell property.
//
STATIC
INT32
PhandleTarget (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *Name
  )
{
  CONST UINT32 *Cell;
  INT32 Length;

  Cell = fdt_getprop (Fdt, Node, Name, &Length);
  if ((Cell == NULL) || (Length < (INT32)sizeof (UINT32))) return -1;
  return AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (*Cell));
}

//
// The regulator-name of a supply property's target.
//
STATIC
CONST CHAR8 *
SupplyName (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *Supply,
  OUT INT32       *Regulator
  )
{
  *Regulator = PhandleTarget (Fdt, Node, Supply);
  if (*Regulator < 0) return NULL;
  return fdt_getprop (Fdt, *Regulator, "regulator-name", NULL);
}

//
// The PMIC a regulator belongs to: <pmic> { regulators { <rail> } }.
//
STATIC
INT32
RegulatorPmic (
  IN CONST VOID  *Fdt,
  IN INT32       Regulator
  )
{
  INT32 Container = fdt_parent_offset (Fdt, Regulator);

  if ((Container < 0) || (AsciiStrnCmp (fdt_get_name (Fdt, Container, NULL), "regulators", 10) != 0)) {
    return -1;
  }
  return fdt_parent_offset (Fdt, Container);
}

//
// The pin controller and bank of the slot's pins: the first pin of the
// first pinctrl-0 group ("PF0" -> bank 5).
//
STATIC
INT32
SlotPinBank (
  IN  CONST VOID  *Fdt,
  IN  INT32       Node,
  OUT UINT32      *Bank
  )
{
  CONST CHAR8 *Pin;
  INT32 Group, Controller;

  Group = PhandleTarget (Fdt, Node, "pinctrl-0");
  if (Group < 0) return -1;
  Pin = fdt_getprop (Fdt, Group, "pins", NULL);
  if ((Pin == NULL) || (Pin[0] != 'P') || (Pin[1] < 'A') || (Pin[1] > 'Z')) return -1;
  *Bank = (UINT32)(Pin[1] - 'A');
  //
  // Groups sit directly under their pin controller.
  //
  Controller = fdt_parent_offset (Fdt, Group);
  return Controller;
}

STATIC
VOID
MmcAddVoltage (
  IN OUT AML_BUFFER          *Extra,
  IN OUT UINTN               *Count,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node
  )
{
  CONST VOID *Fdt = Context->Fdt;
  CONST CHAR8 *Rail33, *Rail18, *PmicPath, *PioPath;
  INT32 Reg33, Reg18, Pmic, Pio;
  UINT32 Bank;

  Rail33 = SupplyName (Fdt, Node, "vqmmc33sw-supply", &Reg33);
  Rail18 = SupplyName (Fdt, Node, "vqmmc18sw-supply", &Reg18);
  if ((Rail33 == NULL) || (Rail18 == NULL)) return;

  Pmic = RegulatorPmic (Fdt, Reg18);
  PmicPath = (Pmic >= 0) ? AcpiNamespaceLookup (Context->Namespace, Pmic) : NULL;
  Pio = SlotPinBank (Fdt, Node, &Bank);
  PioPath = (Pio >= 0) ? AcpiNamespaceLookup (Context->Namespace, Pio) : NULL;
  if ((PmicPath == NULL) || (PioPath == NULL) || (RegulatorPmic (Fdt, Reg33) != Pmic)) {
    DEBUG ((
      DEBUG_WARN,
      "%a: %a: I/O voltage switch not described (PMIC %a, pin controller %a)\n",
      __func__, fdt_get_name (Fdt, Node, NULL), PmicPath ? PmicPath : "?", PioPath ? PioPath : "?"
      ));
    return;
  }

  SunxiDsdAddString (Extra, Count, "sunxi,vqmmc-3v3", Rail33);
  SunxiDsdAddString (Extra, Count, "sunxi,vqmmc-1v8", Rail18);
  SunxiDsdAddString (Extra, Count, "sunxi,vqmmc-controller", PmicPath);
  SunxiDsdAddString (Extra, Count, "sunxi,io-voltage-controller", PioPath);
  SunxiDsdAddInteger (Extra, Count, "sunxi,io-voltage-bank", Bank);
}

//
// Card detect on an external GPIO: <&pio bank pin flags>. sdport takes the
// GpioInt for insert/remove events but reads a GpioIo as active low, so the
// pin and its polarity also go to _DSD for sunxi_mmc to read the level.
//
STATIC
BOOLEAN
MmcAddCardDetect (
  IN OUT AML_BUFFER          *Resources,
  IN OUT AML_BUFFER          *Extra,
  IN OUT UINTN               *Count,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node
  )
{
  CONST VOID *Fdt = Context->Fdt;
  CONST UINT32 *Cells;
  CONST CHAR8 *Path;
  INT32 Length, Controller;
  UINT32 Pin;
  BOOLEAN ActiveHigh;
  UINT8 Vendor;

  Cells = fdt_getprop (Fdt, Node, "cd-gpios", &Length);
  if ((Cells == NULL) || (Length < (INT32)(4 * sizeof (UINT32)))) return FALSE;
  Controller = AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (Cells[0]));
  Path = (Controller >= 0) ? AcpiNamespaceLookup (Context->Namespace, Controller) : NULL;
  Pin = fdt32_to_cpu (Cells[1]) * 32 + fdt32_to_cpu (Cells[2]);
  if ((Path == NULL) || (Pin > MAX_UINT16)) {
    DEBUG ((DEBUG_WARN, "%a: %a: card detect GPIO not described\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    return FALSE;
  }

  AmlGenRdGpioInt (
    Resources, (UINT16)Pin, AML_RD_GPIO_INT_EDGE | AML_RD_GPIO_INT_ACTIVE_BOTH | AML_RD_GPIO_INT_SHARED | AML_RD_GPIO_INT_WAKE,
    AML_RD_GPIO_PULL_UP, Path, NULL, 0
    );
  //
  // sdport reads the card-detect GpioIo itself and takes low as present.  An
  // active-high detector asks the pin controller to report the pin inverted.
  //
  ActiveHigh = (fdt32_to_cpu (Cells[3]) & 1) == 0;     // GPIO_ACTIVE_LOW is bit 0
  Vendor = AML_RD_SUNXI_GPIO_VENDOR_INVERT;
  AmlGenRdGpioInputVendor (Resources, (UINT16)Pin, AML_RD_GPIO_PULL_UP, Path, &Vendor, ActiveHigh ? 1 : 0);
  SunxiDsdAddString (Extra, Count, "sunxi,cd-controller", Path);
  SunxiDsdAddInteger (Extra, Count, "sunxi,cd-bank", fdt32_to_cpu (Cells[1]));
  SunxiDsdAddInteger (Extra, Count, "sunxi,cd-pin", fdt32_to_cpu (Cells[2]));
  if (ActiveHigh) {
    SunxiDsdAddInteger (Extra, Count, "sunxi,cd-active-high", 1);
  }
  return TRUE;
}

STATIC
VOID
MmcAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  AML_BUFFER Device, Resources, Extra;
  CONST VOID *Fdt = Context->Fdt;
  CONST CHAR8 *Type;
  CHAR8 Name[5];
  UINT64 Value, InputHz = 0;
  UINTN Count = 0, Flag, Uid = Index;
  BOOLEAN Removable;

  //
  // \_SB.SDCn after the DT controller number, so names match the hardware.
  //
  Type = fdt_getprop (Fdt, Node, "device_type", NULL);
  if ((Type != NULL) && (AsciiStrnCmp (Type, "sdc", 3) == 0) && (Type[3] >= '0') && (Type[3] <= '9') && (Type[4] == '\0')) {
    Uid = (UINTN)(Type[3] - '0');
  }
  if (!DsdtDeviceName (Name, "SDC", "SD", Uid)) return;

  AmlBufferInit (&Resources);
  if (EFI_ERROR (DsdtAddRegisters (&Resources, Fdt, Node)) ||
      EFI_ERROR (DsdtAddInterrupts (&Resources, Fdt, Node)))
  {
    DEBUG ((DEBUG_ERROR, "%a: %a cannot be described; not published\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    AmlBufferFree (&Resources);
    return;
  }
  Removable = (fdt_getprop (Fdt, Node, "non-removable", NULL) == NULL);

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);
  if (Removable) MmcAddCardDetect (&Resources, &Extra, &Count, Context, Node);
  SunxiDsdAddInteger (
    &Extra, &Count, "bus-width",
    EFI_ERROR (AcpiDtGetInteger (Fdt, Node, "bus-width", &Value)) ? 1 : Value
    );
  if (!EFI_ERROR (AcpiDtGetInteger (Fdt, Node, "max-frequency", &Value))) {
    SunxiDsdAddInteger (&Extra, &Count, "max-frequency", Value);
  }
  //
  // sunxi_mmc does not program the CCU: a controller UEFI never brought up
  // (module clock still gated, rate 0) gets its bus clocks on, reset
  // released and the module clock at the card identification parent rate.
  //
  if (EFI_ERROR (FdtDeviceGetClockRate (Fdt, Node, "mmc", &InputHz)) || (InputHz == 0)) {
    if (!EFI_ERROR (FdtDeviceEnableClocks (Fdt, Node, TRUE)) &&
        !EFI_ERROR (FdtDeviceSetResets (Fdt, Node, FALSE)) &&
        !EFI_ERROR (FdtDeviceSetClockRate (Fdt, Node, "mmc", MMC_DEFAULT_MODULE_HZ)))
    {
      DEBUG ((DEBUG_INFO, "%a: %a: module clock set up by firmware\n", __func__, Name));
    }
  }
  if (!EFI_ERROR (FdtDeviceGetClockRate (Fdt, Node, "mmc", &InputHz)) && (InputHz != 0)) {
    SunxiDsdAddInteger (&Extra, &Count, "sunxi,input-clock-hz", InputHz);
  } else {
    DEBUG ((DEBUG_ERROR, "%a: %a: module clock rate unknown\n", __func__, Name));
  }
  for (Flag = 0; Flag < ARRAY_SIZE (mMmcFlags); Flag++) {
    if (fdt_getprop (Fdt, Node, mMmcFlags[Flag], NULL) != NULL) {
      SunxiDsdAddInteger (&Extra, &Count, mMmcFlags[Flag], 1);
    }
  }
  //
  // Only a tree that asks for it may detect the card on DAT3: the line carries
  // data once the card uses four bits.
  //
  if (fdt_getprop (Fdt, Node, "data3-detect", NULL) != NULL) {
    SunxiDsdAddInteger (&Extra, &Count, "sunxi,native-card-detect", 1);
  }
  if (!Removable && (fdt_getprop (Fdt, Node, "mmc-hs200-1_8v", NULL) != NULL)) {
    for (Flag = 0; Flag < ARRAY_SIZE (mMmcHs200Delays); Flag++) {
      INT32         Length;
      CONST UINT32  *Cell;

      Cell = fdt_getprop (Fdt, Node, mMmcHs200Delays[Flag], &Length);
      if ((Cell != NULL) && (Length == sizeof (*Cell))) {
        SunxiDsdAddInteger (&Extra, &Count, mMmcHs200Delays[Flag], fdt32_to_cpu (*Cell));
      }
    }
  }
  MmcAddVoltage (&Extra, &Count, Context, Node);

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", MMC_HID);
  AmlGenNameInteger (&Device, "_UID", Uid);
  DsdtAddCoherency (&Device, Fdt, Node);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  DsdtAddTreePath (&Device, Fdt, Node);
  AmlGenDevice (Scope, Name, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, Name);
  DEBUG ((DEBUG_INFO, "%a: %a is %a (%a), module %lu Hz%a\n", __func__, Name, MMC_HID,
    fdt_get_name (Fdt, Node, NULL), InputHz, Removable ? ", removable" : ""));
  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

STATIC CONST CHAR8 *CONST  mMmcCompatible[] = {
  "allwinner,sunxi-mmc-v5p3x",
  "allwinner,sunxi-mmc-v4p6x",
  "allwinner,sunxi-mmc-v4p5x",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSdhc = {
  .Name       = "sunxi SMHC",
  .Compatible = mMmcCompatible,
  .Add        = MmcAdd
};
