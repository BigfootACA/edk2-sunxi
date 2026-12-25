/** @file
  The device drivers, in the order they run. The first driver whose
  compatible matches a node is the one that gets it.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "AcpiTablesDxe.h"
#include "AcpiDriver.h"

STATIC CONST ACPI_DRIVER  *CONST  mAcpiDrivers[] = {
  &gAcpiDriverCommon,
  &gAcpiDriverCpu,
  &gAcpiDriverTimer,
  &gAcpiDriverPsci,
  &gAcpiDriverOpteeFtpm,
  &gAcpiDriverOpteeRawFs,
  &gAcpiDriverSunxiPep,
  &gAcpiDriverGpio,
  &gAcpiDriverI2c,
  &gAcpiDriverSdhc,
  &gAcpiDriverSunxiUart,        // ahead of the console UART: it hands the console back
  &gAcpiDriverUart,
  &gAcpiDriverUsb,
  &gAcpiDriverSunxiKdMusb,
  &gAcpiDriverUfs,
  &gAcpiDriverSunxiWlan,
  &gAcpiDriverSunxiUsbHost,
  &gAcpiDriverSunxiPcie,
  &gAcpiDriverSunxiGmac,
  &gAcpiDriverSunxiThs,
  &gAcpiDriverSunxiNsi,
  &gAcpiDriverSunxiPwm,
  &gAcpiDriverSunxiPwmFan,      // after the PWM controllers it depends on
  &gAcpiDriverSunxiLed,
  &gAcpiDriverSunxiRtc,
  &gAcpiDriverSunxiWdt,
  &gAcpiDriverSunxiIommu,
  &gAcpiDriverSunxiG2d,
  &gAcpiDriverSunxiVe2,         // ahead of the VE: "allwinner,sunxi-cedar-ve" matches "-ve2" too
  &gAcpiDriverSunxiVe,
  &gAcpiDriverSunxiVin,         // camera VIN/CSI (after GPIO, TWI, IOMMU)
  &gAcpiDriverSunxiCe,          // after the VE: "allwinner,sunxi-ce" matches "-cedar-ve*" too
  &gAcpiDriverSunxiDeinterlacer,
  &gAcpiDriverSunxiNpu,
  &gAcpiDriverSunxiDisplay,
  &gAcpiDriverSunxiDma,
  &gAcpiDriverSunxiIrRx,
  &gAcpiDriverSunxiIrTx,
  &gAcpiDriverSunxiAdcKeys,
  &gAcpiDriverSunxiGpadc,
  &gAcpiDriverSunxiI2s,         // publishes in End, after DMA0 (FixedDMA)
  &gAcpiDriverSunxiHdmiAudio,   // publishes in End, after the I2S provider and DISP
};

CONST ACPI_DRIVER *CONST  *gAcpiDrivers    = mAcpiDrivers;
CONST UINTN               gAcpiDriverCount = ARRAY_SIZE (mAcpiDrivers);
