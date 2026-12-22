/** @file
  Non-cyclic infrared transmitter. Require an explicitly wired emitter.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/BaseMemoryLib.h>
#include <Library/FdtDeviceLib.h>
#include <Library/IoLib.h>
#include "Sunxi.h"

#define IRTX_CLOCK_HZ  12000000U

STATIC
VOID
IrTxAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  CONST VOID  *Fdt = Context->Fdt;
  UINT64      Base, Size, Other, Length, Rate;
  INT32       Bytes;
  CONST CHAR8 *Names;
  UINTN       Count = 0;
  EFI_STATUS  Status;
  AML_BUFFER  Device, Resources, Extra;

  // Only an always-powered, active-high emitter is supported. No guessed
  // mux selection, regulator, DMA channel or wake source.
  if ((Index != 0) || !AcpiDtIsEnabled (Fdt, Node) ||
      (fdt_getprop (Fdt, Node, "allwinner,ir-tx-emitter", &Bytes) == NULL) || (Bytes != 0)) {
    return;
  }

  Names = fdt_getprop (Fdt, Node, "pinctrl-names", &Bytes);
  if ((Names == NULL) || (Bytes < 8) || (CompareMem (Names, "default", 8) != 0) ||
      EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size)) ||
      (Base == 0) || ((Base & 3) != 0) || (Size != 0x400) || (Base > MAX_UINT32 - (Size - 1)) ||
      !EFI_ERROR (AcpiDtGetReg (Fdt, Node, 1, &Other, &Length)) ||
      (fdt_getprop (Fdt, Node, "irtx-supply", NULL) != NULL) ||
      (fdt_getprop (Fdt, Node, "pinctrl-0", &Bytes) == NULL) || (Bytes != 4) ||
      (fdt_getprop (Fdt, Node, "resets", &Bytes) == NULL) || (Bytes != 8)) {
    DEBUG ((DEBUG_ERROR, "%a: unsupported transmitter wiring, omitting IRT0\n", __func__));
    return;
  }

  Status = FdtDeviceSetClockRate (Fdt, Node, "mclk", IRTX_CLOCK_HZ);
  if (!EFI_ERROR (Status)) Status = FdtDeviceGetClockRate (Fdt, Node, "mclk", &Rate);
  if (EFI_ERROR (Status) || (Rate != IRTX_CLOCK_HZ)) {
    DEBUG ((DEBUG_ERROR, "%a: cannot supply 12 MHz, omitting IRT0\n", __func__));
    return;
  }

  Status = FdtDeviceEnableClock (Fdt, Node, "bus", TRUE);
  if (!EFI_ERROR (Status)) Status = FdtDeviceEnableClock (Fdt, Node, "mclk", TRUE);
  if (!EFI_ERROR (Status)) Status = FdtDeviceSetResets (Fdt, Node, FALSE);
  if (!EFI_ERROR (Status)) {
    // Disable TX and its interrupts before connecting the output pin.
    MmioWrite32 ((UINTN)Base + 0x24, 0);
    MmioWrite32 ((UINTN)Base, 0);
    Status = FdtDeviceSetPinctrlState (Fdt, Node, "default");
  }
  if (EFI_ERROR (Status)) {
    FdtDeviceSetResets (Fdt, Node, TRUE);
    FdtDeviceEnableClock (Fdt, Node, "mclk", FALSE);
    FdtDeviceEnableClock (Fdt, Node, "bus", FALSE);
    DEBUG ((DEBUG_ERROR, "%a: IR TX handoff failed: %r\n", __func__, Status));
    return;
  }

  // Non-cyclic mode reports underrun on bit 0. It has no end-of-packet
  // interrupt. The OS driver checks the FIFO and idle counter directly.
  AmlBufferInit (&Resources);
  AmlGenRdMemory32Fixed (&Resources, TRUE, (UINT32)Base, (UINT32)Size);
  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);
  SunxiDsdAddInteger (&Extra, &Count, "clock-frequency", Rate);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,emitter-mask", 1);
  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", "RADXA611");
  AmlGenNameInteger (&Device, "_UID", 0);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  AmlGenDevice (Scope, "IRT0", &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, "IRT0");
  DEBUG ((DEBUG_INFO, "%a: IRT0 RADXA611 at 0x%lx, 12 MHz\n", __func__, Base));
  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

STATIC CONST CHAR8 *CONST  mIrTxCompatible[] = { "allwinner,irtx", NULL };

CONST ACPI_DRIVER  gAcpiDriverSunxiIrTx = {
  .Name       = "sunxi IR TX",
  .Compatible = mIrTxCompatible,
  .Add        = IrTxAdd
};
