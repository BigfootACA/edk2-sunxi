/** @file
  Shared pieces of the devices described for windows-sunxi drivers: the
  common _DSD properties and small property builders. Device IDs and
  properties: windows-sunxi docs/acpi-interface.md.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef SUNXI_ACPI_H_
#define SUNXI_ACPI_H_

#include "AcpiTablesDxe.h"
#include "AcpiDt.h"
#include "Dsdt.h"

#define SUNXI_ACPI_INTERFACE_VERSION  1

BOOLEAN
SunxiNpuOppProperties (AML_BUFFER *Extra, UINTN *Count, CONST VOID *Fdt);

BOOLEAN
SunxiMediaBootClock (CONST VOID *Fdt, INT32 Node, UINT32 *Clock);

//
// Value of an integer property the tree does not give (for example a
// regulator without voltage limits).
//
#define SUNXI_ACPI_UNSPECIFIED  0xFFFFFFFF

VOID
SunxiDsdAddInteger (
  IN OUT AML_BUFFER   *Extra,
  IN OUT UINTN        *Count,
  IN     CONST CHAR8  *Name,
  IN     UINT64       Value
  );

VOID
SunxiDsdAddString (
  IN OUT AML_BUFFER   *Extra,
  IN OUT UINTN        *Count,
  IN     CONST CHAR8  *Name,
  IN     CONST CHAR8  *Value
  );

//
// A property whose value is a package of already generated elements.
//
VOID
SunxiDsdAddPackage (
  IN OUT AML_BUFFER        *Extra,
  IN OUT UINTN             *Count,
  IN     CONST CHAR8       *Name,
  IN     CONST AML_BUFFER  *Elements,
  IN     UINTN             ElementCount
  );

//
// Device properties UUID (daffd814-...).
//
#define SUNXI_DSD_UUID  "daffd814-6eba-4d8c-8a91-bc9bbf4aa301"

//
// TRUE when the root compatible names an Allwinner sunNNiwM SoC.
//
BOOLEAN
SunxiIsSoc (
  IN CONST VOID  *Fdt
  );

//
// _DSD for a device whose compatible is not the DT node's own (a board
// function composed from several DT nodes): compatible = { Compatible }
// (omitted when Compatible is NULL) followed by Extra's ExtraCount
// properties.
//
VOID
SunxiAddDeviceProperties (
  IN OUT AML_BUFFER        *Device,
  IN     CONST CHAR8       *Compatible,
  IN     CONST AML_BUFFER  *Extra,
  IN     UINTN             ExtraCount
  );

//
// "sunxi,acpi-interface" and "sunxi,soc" (every windows-sunxi device).
//
VOID
SunxiDsdAddCommon (
  IN OUT AML_BUFFER  *Extra,
  IN OUT UINTN       *Count,
  IN     CONST VOID  *Fdt
  );

//
// The CPU DVFS data block of the PEP0 _DSD (SunxiDvfs.c); nothing when the
// tree / chip does not give a complete one.
//
VOID
SunxiDvfsAddProperties (
  IN OUT AML_BUFFER          *Extra,
  IN OUT UINTN               *Count,
  IN     CONST ACPI_CONTEXT  *Context
  );

//
// Whether R_PWM (pwm2) is handed to sunxi_pep as its DEV2 profile
// (SunxiPwm.c); decided once, so PEP0 and PWM2 agree.
// Node < 0 asks about the profile as a whole; GateAddress gets the R_CCU
// word PEP0 claims.
//
BOOLEAN
SunxiPwmPepManaged (
  IN  CONST VOID  *Fdt,
  IN  INT32       Node,
  OUT UINT32      *GateAddress OPTIONAL
  );

//
// Index-th entry of the PEP-gateable PWM list (SunxiPwm.c): FALSE past the
// end; *GateAddress = 0 when that controller is not handed to the PEP.
//
BOOLEAN
SunxiPwmPepProfile (
  IN  CONST VOID  *Fdt,
  IN  UINTN       Index,
  OUT UINT32      *Alias,
  OUT UINT32      *GateAddress
  );

//
// Index-th entry of the PEP D-state-gateable UART list (SunxiUart.c):
// FALSE past the end; *GateAddress = 0 when that port
// is not handed to the PEP. Decided once, so PEP0 and UARn agree.
//
BOOLEAN
SunxiUartPepProfile (
  IN  CONST ACPI_CONTEXT  *Context,
  IN  UINTN               Index,
  OUT UINT32              *Alias,
  OUT UINT32              *GateAddress
  );

//
// Index-th entry of the PEP D-state-gateable R_TWI list (SunxiTwi.c):
// FALSE past the end; *GateAddress = 0 when that
// controller is not handed to the PEP. *Uid is the \_SB.TWIn number.
// Decided once, so PEP0 and TWIn agree.
//
BOOLEAN
SunxiTwiPepProfile (
  IN  CONST ACPI_CONTEXT  *Context,
  IN  UINTN               Index,
  OUT UINT32              *Uid,
  OUT UINT32              *GateAddress
  );

#endif // SUNXI_ACPI_H_

//
// PMIC consumer rows letting \_SB.PEP0 scale the CPU DVFS rails the PMIC
// names and the GPU supply (SunxiDvfs.c); nothing without the CPU PLL
// handoff / complete GPU DVFS data.
//
VOID
SunxiDvfsAddPmicConsumers (
  IN OUT AML_BUFFER         *Extra,
  IN OUT UINTN              *Count,
  IN     CONST VOID         *Fdt,
  IN     CONST CHAR8 *CONST *RailNames,
  IN     UINTN              RailCount
  );

//
// The GPU DVFS data block of the PEP0 _DSD (SunxiGpuDvfs.c); nothing unless
// the tree / chip give complete data.
//
VOID
SunxiGpuDvfsAddProperties (
  IN OUT AML_BUFFER          *Extra,
  IN OUT UINTN               *Count,
  IN     CONST ACPI_CONTEXT  *Context
  );

//
// The regulator-name of the GPU supply when complete GPU DVFS data exists,
// else NULL (SunxiGpuDvfs.c).
//
CONST CHAR8 *
SunxiGpuDvfsRail (
  IN CONST VOID  *Fdt
  );

//
// The FixedDMA channel of DMA request line Request: the logical channel
// HalExtSunxiDma.dll serves it on (SunxiDma.c). FALSE when \_SB.DMA0 and the
// CSRT are not published or the HAL extension has no endpoint for it.
//
BOOLEAN
SunxiDmaChannelFor (
  IN  UINT32  Request,
  OUT UINT16  *Channel
  );

//
// Hand one channel of DMA0 to the driver of a single device: Window gets its
// 0x40 bytes of registers. Independent of \_SB.DMA0 and the CSRT, which never
// get a channel from SUNXI_DMA_CHANNEL_AUDIO up.
//
#define SUNXI_DMA_CHANNEL_AUDIO    5
#define SUNXI_DMA_CHANNEL_WINDOW   0x40
EFI_STATUS
SunxiDmaHandOffChannel (
  IN  CONST VOID  *Fdt,
  IN  UINT32      Channel,
  OUT UINT64      *Window
  );
