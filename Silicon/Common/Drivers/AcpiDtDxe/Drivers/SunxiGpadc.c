/** @file
  Hand the DT-selected general-purpose ADC to sunxi_gpadc (RADXA170).
  The LRADC keyboard and THS block have separate register windows.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/FdtDeviceLib.h>
#include <Library/IoLib.h>
#include "Sunxi.h"

#define GPADC_COMPATIBLE  "allwinner,sunxi-gpadc-v101"
#define GPADC_CLOCK_HZ    24000000U
#define GPADC_VREF_UV     1800000U
#define GPADC_CTRL        0x04
#define GPADC_SELECT      0x08
#define GPADC_FIFO_IE     0x0C
#define GPADC_LOW_IE      0x20
#define GPADC_HIGH_IE     0x24
#define GPADC_DATA_IE     0x28

STATIC
BOOLEAN
GpadcExclusive (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN UINT64      Base,
  IN UINT64      Size,
  IN UINT32      Gsiv
  )
{
  INT32         Peer, Length;
  UINTN         Index;
  UINT64        Address, Bytes;
  UINT32        Other, Phandle;
  CONST UINT32  *Cells;

  // Reject a second enabled owner, including consumers using io-channels.
  // A reference can be one of several specifiers in a property.
  Phandle = fdt_get_phandle (Fdt, Node);
  for (Peer = fdt_next_node (Fdt, -1, NULL); Peer >= 0; Peer = fdt_next_node (Fdt, Peer, NULL)) {
    if ((Peer == Node) || !AcpiDtIsEnabled (Fdt, Peer)) {
      continue;
    }

    if (AcpiDtIsCompatible (Fdt, Peer, GPADC_COMPATIBLE)) {
      return FALSE;
    }

    Cells = fdt_getprop (Fdt, Peer, "io-channels", &Length);
    if ((Phandle != 0) && (Cells != NULL)) {
      while (Length > 0) {
        INT32  Target, Len;
        CONST UINT32  *Number;
        UINT32  Args;

        if ((Length < 4) || (fdt32_to_cpu (*Cells) == Phandle)) {
          return FALSE;
        }
        Target = AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (*Cells));
        if (Target < 0) {
          return FALSE;
        }
        Number = fdt_getprop (Fdt, Target, "#io-channel-cells", &Len);
        if ((Number == NULL) || (Len != 4)) {
          return FALSE;
        }
        Args = fdt32_to_cpu (*Number);
        if (Args > (UINT32)(Length - 4) / 4U) {
          return FALSE;
        }
        Cells += 1 + Args;
        Length -= (INT32)(4 * (1 + Args));
      }
    }

    // The controller's MMIO and interrupt belong to its SoC bus.
    if (AcpiDtParent (Fdt, Peer) != AcpiDtParent (Fdt, Node)) {
      continue;
    }
    for (Index = 0; !EFI_ERROR (AcpiDtGetReg (Fdt, Peer, Index, &Address, &Bytes)); Index++) {
      if ((Bytes != 0) && (Address < Base + Size) && ((Address >= Base) || (Bytes > Base - Address))) {
        return FALSE;
      }
    }
    for (Index = 0; Index < AcpiDtInterruptCount (Fdt, Peer); Index++) {
      if (!EFI_ERROR (AcpiDtGetInterrupt (Fdt, Peer, Index, &Other, NULL)) && (Other == Gsiv)) {
        return FALSE;
      }
    }
  }
  return TRUE;
}

STATIC
VOID
GpadcAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  CONST VOID  *Fdt = Context->Fdt;
  UINT64      Base, Size, ExtraBase, ExtraSize, Channels, Mask, Rate;
  UINT32      Gsiv, Flags;
  AML_BUFFER  Device, Resources, Extra;
  UINTN       Count = 0;
  EFI_STATUS  Status;
  INT32       Length;

  if ((Index != 0) || !AcpiDtIsEnabled (Fdt, Node) ||
      !AcpiDtIsCompatible (Fdt, Node, GPADC_COMPATIBLE)) {
    return;
  }

  if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size)) || (Size != 0x400) ||
      (Base == 0) || ((Base & 3) != 0) || (Base > MAX_UINT32 - (Size - 1)) ||
      !EFI_ERROR (AcpiDtGetReg (Fdt, Node, 1, &ExtraBase, &ExtraSize)) ||
      (AcpiDtInterruptCount (Fdt, Node) != 1) ||
      EFI_ERROR (AcpiDtGetInterrupt (Fdt, Node, 0, &Gsiv, &Flags)) ||
      (Gsiv < 32) || ((Flags & 0xF) != 4) ||
      EFI_ERROR (AcpiDtGetInteger (Fdt, Node, "channel_num", &Channels)) ||
      (Channels == 0) || (Channels > 8) ||
      EFI_ERROR (AcpiDtGetInteger (Fdt, Node, "channel_select", &Mask)) ||
      (Mask == 0) || (Mask >= (1U << Channels)) ||
      (fdt_getprop (Fdt, Node, "resets", &Length) == NULL) || (Length != 8) ||
      (fdt_getprop (Fdt, Node, "clocks", &Length) == NULL) || (Length != 16) ||
      !GpadcExclusive (Fdt, Node, Base, Size, Gsiv)) {
    DEBUG ((DEBUG_ERROR, "%a: invalid or shared GPADC resources, omitting ADC0\n", __func__));
    return;
  }

  // A733 V0.91 pp. 1599, 1609-1612 describe CH0..CH6. Some vendor
  // trees count an eighth slot even on boards selecting only CH0..CH3.
  if (Channels == 8) {
    Channels = 7;
    Mask &= 0x7F;
    if (Mask == 0) {
      return;
    }
  }

  // The source is shared with THS. Never reparent, retune or gate it off.
  Status = FdtDeviceGetClockRate (Fdt, Node, "hosc", &Rate);
  if (EFI_ERROR (Status) || (Rate != GPADC_CLOCK_HZ)) {
    DEBUG ((DEBUG_ERROR, "%a: GPADC needs an existing 24 MHz source, omitting ADC0\n", __func__));
    return;
  }
  Status = FdtDeviceEnableClock (Fdt, Node, "hosc", TRUE);
  if (!EFI_ERROR (Status)) Status = FdtDeviceEnableClock (Fdt, Node, "bus", TRUE);
  if (!EFI_ERROR (Status)) Status = FdtDeviceSetResets (Fdt, Node, FALSE);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: GPADC clocks/reset: %r\n", __func__, Status));
    return;
  }

  // BOOT0 can leave continuous mode armed after deselecting every
  // input. Stop only this idle state. Never take over a live conversion,
  // calibration, comparator or interrupt source.
  if ((MmioRead32 ((UINTN)Base + GPADC_SELECT) != 0) ||
      ((MmioRead32 ((UINTN)Base + GPADC_CTRL) & BIT17) != 0) ||
      ((MmioRead32 ((UINTN)Base + GPADC_FIFO_IE) & (BIT16 | BIT17 | BIT18)) != 0) ||
      (MmioRead32 ((UINTN)Base + GPADC_LOW_IE) != 0) ||
      (MmioRead32 ((UINTN)Base + GPADC_HIGH_IE) != 0) ||
      (MmioRead32 ((UINTN)Base + GPADC_DATA_IE) != 0)) {
    DEBUG ((DEBUG_ERROR, "%a: GPADC still in use, omitting ADC0\n", __func__));
    return;
  }

  if ((MmioRead32 ((UINTN)Base + GPADC_CTRL) & BIT16) != 0) {
    MmioAnd32 ((UINTN)Base + GPADC_CTRL, ~(UINT32)BIT16);
    if ((MmioRead32 ((UINTN)Base + GPADC_CTRL) & (BIT16 | BIT17)) != 0) {
      DEBUG ((DEBUG_ERROR, "%a: GPADC idle stop failed, omitting ADC0\n", __func__));
      return;
    }
  }

  AmlBufferInit (&Resources);
  AmlGenRdMemory32Fixed (&Resources, TRUE, (UINT32)Base, (UINT32)Size);
  AmlGenRdInterrupt (&Resources, AML_RD_INT_CONSUMER, &Gsiv, 1);
  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,channel-count", Channels);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,channel-mask", Mask);
  SunxiDsdAddInteger (&Extra, &Count, "clock-frequency", Rate);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,vref-microvolt", GPADC_VREF_UV);
  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", "RADXA170");
  AmlGenNameInteger (&Device, "_UID", 0);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  AmlGenDevice (Scope, "ADC0", &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, "ADC0");
  DEBUG ((DEBUG_INFO, "%a: ADC0 at 0x%lx, GSIV %u, mask 0x%lx, 24 MHz\n", __func__, Base, Gsiv, Mask));
  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

STATIC CONST CHAR8 *CONST  mGpadcCompatible[] = { GPADC_COMPATIBLE, NULL };

CONST ACPI_DRIVER  gAcpiDriverSunxiGpadc = {
  .Name       = "sunxi GPADC",
  .Compatible = mGpadcCompatible,
  .Add        = GpadcAdd
};
