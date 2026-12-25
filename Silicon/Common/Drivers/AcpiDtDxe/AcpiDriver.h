/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ACPI_DRIVER_H_
#define ACPI_DRIVER_H_

#include "AcpiTablesDxe.h"
#include "AmlGen.h"
#include "Dbg2.h"

typedef struct _ACPI_DRIVER ACPI_DRIVER;

struct _ACPI_DRIVER {
  CONST CHAR8            *Name;
  CONST CHAR8            *CONST *Compatible;
  VOID (*Begin) (
    IN OUT AML_BUFFER          *Scope,
    IN     CONST ACPI_CONTEXT  *Context
    );
  VOID (*Add) (
    IN OUT AML_BUFFER          *Scope,
    IN     CONST ACPI_CONTEXT  *Context,
    IN     INT32               Node,
    IN     UINTN               Index
    );
  VOID (*End) (
    IN OUT AML_BUFFER          *Scope,
    IN     CONST ACPI_CONTEXT  *Context,
    IN     UINTN               Count
    );
};

#define ACPI_DRIVER_MAX  64

extern CONST ACPI_DRIVER *CONST  *gAcpiDrivers;
extern CONST UINTN               gAcpiDriverCount;

VOID
AcpiRunDrivers (
  IN OUT ACPI_CONTEXT  *Context
  );

extern CONST ACPI_DRIVER  gAcpiDriverCommon;
extern CONST ACPI_DRIVER  gAcpiDriverCpu;
extern CONST ACPI_DRIVER  gAcpiDriverTimer;
extern CONST ACPI_DRIVER  gAcpiDriverPsci;
extern CONST ACPI_DRIVER  gAcpiDriverOpteeFtpm;
extern CONST ACPI_DRIVER  gAcpiDriverOpteeRawFs;
extern CONST ACPI_DRIVER  gAcpiDriverGpio;
extern CONST ACPI_DRIVER  gAcpiDriverGpi;
extern CONST ACPI_DRIVER  gAcpiDriverSdhc;
extern CONST ACPI_DRIVER  gAcpiDriverUfs;
extern CONST ACPI_DRIVER  gAcpiDriverUsb;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiKdMusb;
extern CONST ACPI_DRIVER  gAcpiDriverUart;
extern CONST ACPI_DRIVER  gAcpiDriverI2c;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiWlan;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiUsbHost;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiPcie;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiGmac;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiPep;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiThs;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiNsi;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiPwm;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiPwmFan;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiUart;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiLed;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiRtc;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiWdt;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiG2d;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiIommu;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiVe;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiDeinterlacer;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiNpu;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiDisplay;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiVe2;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiVin;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiCe;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiDma;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiIrRx;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiIrTx;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiAdcKeys;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiGpadc;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiI2s;
extern CONST ACPI_DRIVER  gAcpiDriverSunxiHdmiAudio;

#endif // ACPI_DRIVER_H_
