/** @file
  A733 LRADC key ladder (\_SB.KEY0, RADXA600) for sunxi_adc_keys.

  Key centres and codes come from the device tree. Press windows (midpoint
  to the neighbour less 15 mV), 10 mV hysteresis, idle above 1.1 V and 3
  samples are derived, not measured. Firmware only releases the reset and
  opens the bus gate.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/IoLib.h>
#include <Library/PrintLib.h>
#include "Sunxi.h"
#include "AmlCode.h"

#define KEYS_HID             "RADXA600"
#define KEYS_NAME            "KEY0"
#define KEYS_MIN_SIZE        0x14
#define KEYS_MAX             5
#define KEYS_REFERENCE_UV    1350000
#define KEYS_IDLE_UV         1100000
#define KEYS_IDLE_MAX_UV     1328906      // 63 / 64 of the reference: the driver's limit
#define KEYS_HYSTERESIS_UV   10000
#define KEYS_GUARD_UV        15000
#define KEYS_DEBOUNCE        3

#define CCU_LRADC_BGR        0x1024

typedef struct {
  UINT32    LinuxCode;
  UINT32    UsagePage;
  UINT32    Usage;
} KEY_USAGE;

//
// The usage pairs sunxi_adc_keys accepts (driver.c: usages[], page 7 only
// for Enter), from the Linux input codes the vendor tree uses.
//
STATIC CONST KEY_USAGE  mKeyUsages[] = {
  { 115, 0x0C, 0x00E9 },    // KEY_VOLUMEUP      -> Consumer Volume Increment
  { 114, 0x0C, 0x00EA },    // KEY_VOLUMEDOWN    -> Consumer Volume Decrement
  { 139, 0x0C, 0x0040 },    // KEY_MENU          -> Consumer Menu
  {  28, 0x07, 0x0028 },    // KEY_ENTER         -> Keyboard Return (Enter)
  { 172, 0x0C, 0x0223 },    // KEY_HOMEPAGE      -> Consumer AC Home
};

typedef struct {
  UINT32    Center;
  UINT32    Low;
  UINT32    High;
  UINT32    UsagePage;
  UINT32    Usage;
} KEY_WINDOW;

/**
  The key map from the tree; FALSE when it is not one the driver takes.
**/
STATIC
BOOLEAN
KeysRead (
  IN  CONST VOID  *Fdt,
  IN  INT32       Node,
  OUT KEY_WINDOW  *Keys,
  OUT UINTN       *KeyCount
  )
{
  CONST UINT32  *Cell;
  INT32         Length;
  UINT64        Count;
  UINTN         Index, Usage;
  CHAR8         Name[8];
  UINT32        Below, Above;

  if (EFI_ERROR (AcpiDtGetInteger (Fdt, Node, "key_cnt", &Count)) || (Count == 0) || (Count > KEYS_MAX)) {
    return FALSE;
  }

  for (Index = 0; Index < Count; Index++) {
    AsciiSPrint (Name, sizeof (Name), "key%u", (UINT32)Index);
    Cell = fdt_getprop (Fdt, Node, Name, &Length);
    if ((Cell == NULL) || (Length != 8)) {
      return FALSE;
    }

    Keys[Index].Center = fdt32_to_cpu (Cell[0]) * 1000;
    for (Usage = 0; Usage < ARRAY_SIZE (mKeyUsages); Usage++) {
      if (mKeyUsages[Usage].LinuxCode == fdt32_to_cpu (Cell[1])) {
        break;
      }
    }

    if ((Usage == ARRAY_SIZE (mKeyUsages)) || ((Index > 0) && (Keys[Index].Center <= Keys[Index - 1].Center))) {
      DEBUG ((DEBUG_ERROR, "%a: %a: code %u has no usage, or the centers are not ascending\n", __func__, Name,
        fdt32_to_cpu (Cell[1])));
      return FALSE;
    }

    Keys[Index].UsagePage = mKeyUsages[Usage].UsagePage;
    Keys[Index].Usage     = mKeyUsages[Usage].Usage;
  }

  for (Index = 0; Index < Count; Index++) {
    Below = (Index > 0) ? (Keys[Index].Center - Keys[Index - 1].Center) / 2 : 0;
    Above = (Index + 1 < Count) ? (Keys[Index + 1].Center - Keys[Index].Center) / 2 : 0;
    if (Index == 0) {
      Below = (Count > 1) ? Above : KEYS_HYSTERESIS_UV * 10;
    }

    if (Index + 1 == Count) {
      Above = (Count > 1) ? Below : KEYS_HYSTERESIS_UV * 10;
    }

    if ((Below <= KEYS_GUARD_UV) || (Above <= KEYS_GUARD_UV)) {
      return FALSE;
    }

    Keys[Index].Low  = (Keys[Index].Center > Below - KEYS_GUARD_UV) ? Keys[Index].Center - (Below - KEYS_GUARD_UV) : 0;
    Keys[Index].High = Keys[Index].Center + (Above - KEYS_GUARD_UV);
  }

  //
  // The driver's own checks: windows apart by more than twice the
  // hysteresis, the last below idle less the hysteresis.
  //
  for (Index = 1; Index < Count; Index++) {
    if (Keys[Index].Low <= Keys[Index - 1].High + 2 * KEYS_HYSTERESIS_UV) {
      return FALSE;
    }
  }

  if (Keys[Count - 1].High >= KEYS_IDLE_UV - KEYS_HYSTERESIS_UV) {
    return FALSE;
  }

  *KeyCount = (UINTN)Count;
  return TRUE;
}

STATIC
VOID
KeysAddPackage (
  IN OUT AML_BUFFER        *Extra,
  IN OUT UINTN             *Count,
  IN     CONST CHAR8       *Name,
  IN     CONST KEY_WINDOW  *Keys,
  IN     UINTN             KeyCount,
  IN     UINTN             Field
  )
{
  AML_BUFFER  Elements;
  UINTN       Index;

  AmlBufferInit (&Elements);
  for (Index = 0; Index < KeyCount; Index++) {
    AmlGenInteger (&Elements, ((CONST UINT32 *)&Keys[Index])[Field]);
  }

  SunxiDsdAddPackage (Extra, Count, Name, &Elements, KeyCount);
  AmlBufferFree (&Elements);
}

STATIC
VOID
KeysAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  AML_BUFFER  Device, Resources, Extra;
  CONST VOID  *Fdt = Context->Fdt;
  KEY_WINDOW  Keys[KEYS_MAX];
  UINT64      Base, Size;
  UINTN       Count = 0, KeyCount = 0;
  INT32       Ccu;
  UINT64      CcuBase, CcuSize;

  if (Index != 0) {
    DEBUG ((DEBUG_WARN, "%a: only one key ladder is described; %a skipped\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    return;
  }

  if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size)) || (Size < KEYS_MIN_SIZE) || ((Base + Size) > MAX_UINT32)) {
    DEBUG ((DEBUG_ERROR, "%a: LRADC reg unusable; KEY0 not published\n", __func__));
    return;
  }

  if (!KeysRead (Fdt, Node, Keys, &KeyCount)) {
    DEBUG ((DEBUG_ERROR, "%a: no usable key map in %a; KEY0 not published\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    return;
  }

  AmlBufferInit (&Resources);
  AmlGenRdMemory32Fixed (&Resources, TRUE, (UINT32)Base, (UINT32)Size);
  if (EFI_ERROR (DsdtAddInterrupts (&Resources, Fdt, Node))) {
    DEBUG ((DEBUG_ERROR, "%a: LRADC interrupt cannot be described; KEY0 not published\n", __func__));
    AmlBufferFree (&Resources);
    return;
  }

  Ccu = FdtNodeOffsetByCompatible (Fdt, -1, "allwinner,sun60iw2-ccu");
  if ((Ccu < 0) || EFI_ERROR (AcpiDtGetReg (Fdt, Ccu, 0, &CcuBase, &CcuSize)) || (CcuSize < CCU_LRADC_BGR + 4)) {
    DEBUG ((DEBUG_ERROR, "%a: CCU registers not found; KEY0 not published\n", __func__));
    AmlBufferFree (&Resources);
    return;
  }

  MmioOr32 ((UINTN)CcuBase + CCU_LRADC_BGR, BIT16);
  MmioOr32 ((UINTN)CcuBase + CCU_LRADC_BGR, BIT0);

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,adc-channel", 0);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,reference-microvolt", KEYS_REFERENCE_UV);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,idle-min-microvolt", KEYS_IDLE_UV);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,hysteresis-microvolt", KEYS_HYSTERESIS_UV);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,debounce-samples", KEYS_DEBOUNCE);
  KeysAddPackage (&Extra, &Count, "sunxi,key-microvolt", Keys, KeyCount, OFFSET_OF (KEY_WINDOW, Center) / sizeof (UINT32));
  KeysAddPackage (&Extra, &Count, "sunxi,key-min-microvolt", Keys, KeyCount, OFFSET_OF (KEY_WINDOW, Low) / sizeof (UINT32));
  KeysAddPackage (&Extra, &Count, "sunxi,key-max-microvolt", Keys, KeyCount, OFFSET_OF (KEY_WINDOW, High) / sizeof (UINT32));
  KeysAddPackage (&Extra, &Count, "sunxi,key-usage-pages", Keys, KeyCount, OFFSET_OF (KEY_WINDOW, UsagePage) / sizeof (UINT32));
  KeysAddPackage (&Extra, &Count, "sunxi,key-usages", Keys, KeyCount, OFFSET_OF (KEY_WINDOW, Usage) / sizeof (UINT32));

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", KEYS_HID);
  AmlGenNameInteger (&Device, "_UID", 0);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  AmlGenDevice (Scope, KEYS_NAME, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, KEYS_NAME);
  DEBUG ((DEBUG_INFO, "%a: %a is %a (%a) at 0x%lx/0x%lx, %u keys, BGR %08x\n", __func__, KEYS_NAME, KEYS_HID,
    fdt_get_name (Fdt, Node, NULL), Base, Size, (UINT32)KeyCount, MmioRead32 ((UINTN)CcuBase + CCU_LRADC_BGR)));

  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

STATIC CONST CHAR8 *CONST  mKeysCompatible[] = {
  "allwinner,keyboard_1350mv",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiAdcKeys = {
  .Name       = "sunxi LRADC keys",
  .Compatible = mKeysCompatible,
  .Add        = KeysAdd
};
