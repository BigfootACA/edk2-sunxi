/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef DSDT_H_
#define DSDT_H_

#include "AcpiTablesDxe.h"
#include "AcpiDriver.h"
#include "AmlGen.h"
#include "AmlCode.h"

#define DSDT_SYSTEM_BUS     "\\_SB"
#define DSDT_NANOSIC_DEVICE "N803"
#define DSDT_NANOSIC_PATH   "\\_SB.N803"
#define DSDT_NOVATEK_DEVICE "NTVT"
#define DSDT_NOVATEK_PATH   "\\_SB.NTVT"
#define DSDT_BLUETOOTH_PATH "\\_SB.BTH0"
#define DSDT_FINGERPRINT_DEVICE "FPNT"
#define DSDT_FINGERPRINT_PATH   "\\_SB.FPNT"
#define DSDT_FIRMWARE_PATH  "\\_SB.SOCP"
#define DSDT_MAX_TREE_PATH  128

#define DSDT_LPI_LEVEL_PROCESSOR  0
#define DSDT_LPI_LEVEL_CLUSTER    1
#define DSDT_LPI_LEVEL_SYSTEM     2

typedef struct {
  CONST CHAR8    *Part;
  CONST CHAR8    *Hid;
  CONST CHAR8    *Cid;
} DSDT_SERIAL_BUS_PART;

BOOLEAN
DsdtDeviceName (
  OUT CHAR8        *Name,
  IN  CONST CHAR8  *Prefix,
  IN  CONST CHAR8  *Short,
  IN  UINTN        Index
  );

EFI_STATUS
DsdtAddDtResources (
  IN OUT AML_BUFFER  *Resources,
  IN     CONST VOID  *Fdt,
  IN     INT32       Node
  );

EFI_STATUS
DsdtAddRegisters (
  IN OUT AML_BUFFER  *Resources,
  IN     CONST VOID  *Fdt,
  IN     INT32       Node
  );

EFI_STATUS
DsdtAddRegisterSpan (
  IN OUT AML_BUFFER  *Resources,
  IN     CONST VOID  *Fdt,
  IN     INT32       Node
  );

EFI_STATUS
DsdtAddInterrupts (
  IN OUT AML_BUFFER  *Resources,
  IN     CONST VOID  *Fdt,
  IN     INT32       Node
  );

BOOLEAN
DsdtAddProcessorLpi (
  IN OUT AML_BUFFER          *Body,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               CpuNode,
  IN     UINTN               Cluster,
  IN     UINTN               Seat
  );

BOOLEAN
DsdtAddContainerLpi (
  IN OUT AML_BUFFER          *Body,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               CpuNode,
  IN     UINT32              Level,
  IN     UINTN               Cluster
  );

VOID
DsdtAddTreePath (
  IN OUT AML_BUFFER  *Device,
  IN     CONST VOID  *Fdt,
  IN     INT32       Node
  );

BOOLEAN
DsdtAddSupplyReady (
  IN OUT AML_BUFFER          *Device,
  IN     CONST VOID          *Fdt,
  IN     INT32               Node,
  IN     CONST CHAR8 *CONST  *Supplies,
  IN     UINTN               Count
  );

BOOLEAN
GpiBlockNumber (
  IN  CONST VOID  *Fdt,
  IN  INT32       Node,
  OUT UINTN       *Block
  );

VOID
DsdtAddCoherency (
  IN OUT AML_BUFFER  *Device,
  IN     CONST VOID  *Fdt,
  IN     INT32       Node
  );

VOID
DsdtAddDependency (
  IN OUT AML_BUFFER   *Device,
  IN     CONST CHAR8  *Path
  );

VOID
DsdtAddDependencies (
  IN OUT AML_BUFFER          *Device,
  IN     CONST CHAR8 *CONST  *Paths,
  IN     UINTN               Count
  );

VOID
DsdtAddDeviceProperties (
  IN OUT AML_BUFFER  *Device,
  IN     CONST VOID  *Fdt,
  IN     INT32       Node
  );

VOID
DsdtAddDevicePropertiesEx (
  IN OUT AML_BUFFER        *Device,
  IN     CONST VOID        *Fdt,
  IN     INT32             Node,
  IN     CONST AML_BUFFER  *Extra,
  IN     UINTN             ExtraCount
  );

VOID
DsdtAddDevicePropertiesFull (
  IN OUT AML_BUFFER        *Device,
  IN     CONST VOID        *Fdt,
  IN     INT32             Node,
  IN     CONST AML_BUFFER  *Extra,
  IN     UINTN             ExtraCount,
  IN     CONST AML_BUFFER  *Children,
  IN     UINTN             ChildCount
  );

UINTN
DsdtAddChildNodes (
  IN OUT AML_BUFFER  *Device,
  IN OUT AML_BUFFER  *Links,
  IN     CONST VOID  *Fdt,
  IN     INT32       Node
  );

BOOLEAN
DsdtAddReferenceProperty (
  IN OUT AML_BUFFER          *Property,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     CONST CHAR8         *DtName,
  IN     CONST CHAR8         *CellsName
  );

BOOLEAN
DsdtAddTreeProperty (
  IN OUT AML_BUFFER   *Property,
  IN     CONST VOID   *Fdt,
  IN     INT32        Node,
  IN     CONST CHAR8  *DtName
  );

BOOLEAN
DsdtAddCellsProperty (
  IN OUT AML_BUFFER   *Property,
  IN     CONST VOID   *Fdt,
  IN     INT32        Node,
  IN     CONST CHAR8  *DtName
  );

BOOLEAN
DsdtAddGpioProperty (
  IN OUT AML_BUFFER          *Resources,
  IN OUT AML_BUFFER          *Property,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     CONST CHAR8         *DtName,
  IN     CONST CHAR8         *SelfPath,
  IN     UINTN               Index
  );

VOID
DsdtAddTreeCompatibleId (
  IN OUT AML_BUFFER  *Device
  );

VOID
DsdtAddCompatibleIds (
  IN OUT AML_BUFFER   *Device,
  IN     CONST CHAR8  *First
  );

VOID
DsdtAddTreeHardwareId (
  IN OUT AML_BUFFER  *Device
  );

VOID
DsdtResetTreeHardwareIds (
  VOID
  );

VOID
DsdtAddTreeOnlyStatus (
  IN OUT AML_BUFFER  *Device
  );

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
  );

VOID
DsdtReportSerialBus (
  IN CONST CHAR8  *NamePrefix,
  IN UINTN        Found,
  IN UINTN        Published
  );


VOID
DsdtAddUsbCPld (
  IN OUT AML_BUFFER  *Device
  );

BOOLEAN
DsdtRoleSwitchHasUsbC (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  );

#endif // DSDT_H_
