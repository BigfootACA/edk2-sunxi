/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ACPI_TABLES_DXE_H_
#define ACPI_TABLES_DXE_H_

#include <Uefi.h>
#include <IndustryStandard/Acpi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "Namespace.h"
#include "Serial.h"
#include "Topology.h"

//
// OEM IDs of every table, from the root's last compatible (the chip part
// number, AcpiMachineIdRead).
//
#define ACPI_OEM_ID_LENGTH        6
#define ACPI_OEM_TABLE_ID_LENGTH  8

#define ACPI_CREATOR_ID_EDK2   SIGNATURE_32 ('E','D','K','2')
#define ACPI_CREATOR_ID_INTL   SIGNATURE_32 ('I','N','T','L')
#define ACPI_CREATOR_REVISION  0x00000001

typedef struct {
  UINT8     OemId[ACPI_OEM_ID_LENGTH];
  UINT8     OemTableId[ACPI_OEM_TABLE_ID_LENGTH];
  UINT32    OemRevision;
} ACPI_MACHINE_ID;

VOID
AcpiMachineIdRead (
  IN CONST VOID  *Fdt
  );

#define ACPI_VERIFY(Condition, Tag)  extern UINT8 Tag[(Condition) ? 1 : -1]

VOID
AcpiInitHeader (
  OUT EFI_ACPI_DESCRIPTION_HEADER  *Header,
  IN  UINT32                       Signature,
  IN  UINT32                       Length,
  IN  UINT8                        Revision,
  IN  UINT32                       CreatorId
  );

typedef struct {
  CONST VOID                 *Fdt;
  BOOLEAN                    HasConsole;
  SERIAL_CONSOLE             Console;
  ACPI_NAMESPACE             *Namespace;
  ACPI_TOPOLOGY              Topology;
  struct _AML_BUFFER         *Devices;
  //
  // What \_SB._INI does.  More than one driver has something to put there -
  // the rails to raise, the clocks to ungate - and a scope may hold only one
  // method of that name, so they share a body and it is wrapped once.
  //
  struct _AML_BUFFER         *SystemInit;
  struct _ACPI_DBG2_PORTS    *Dbg2;
  struct _ACPI_TIMER         *Timer;
  struct _ACPI_PSCI          *Psci;
  struct _ACPI_PCIE          *Pcie;
  struct _ACPI_SMMUS         *Smmus;
  struct _ACPI_COOLING       *Cooling;
} ACPI_CONTEXT;

typedef
EFI_STATUS
(EFIAPI *ACPI_TABLE_GENERATOR) (
  IN  CONST ACPI_CONTEXT           *Context,
  OUT EFI_ACPI_DESCRIPTION_HEADER  **Table
  );


EFI_STATUS EFIAPI GenerateFadt (IN CONST ACPI_CONTEXT *Context, OUT EFI_ACPI_DESCRIPTION_HEADER **Table);
EFI_STATUS EFIAPI GenerateFacs (IN CONST ACPI_CONTEXT *Context, OUT EFI_ACPI_DESCRIPTION_HEADER **Table);
EFI_STATUS EFIAPI GenerateDsdt (IN CONST ACPI_CONTEXT *Context, OUT EFI_ACPI_DESCRIPTION_HEADER **Table);
EFI_STATUS EFIAPI GenerateMadt (IN CONST ACPI_CONTEXT *Context, OUT EFI_ACPI_DESCRIPTION_HEADER **Table);
EFI_STATUS EFIAPI GenerateGtdt (IN CONST ACPI_CONTEXT *Context, OUT EFI_ACPI_DESCRIPTION_HEADER **Table);
EFI_STATUS EFIAPI GeneratePptt (IN CONST ACPI_CONTEXT *Context, OUT EFI_ACPI_DESCRIPTION_HEADER **Table);
EFI_STATUS EFIAPI GenerateSpcr (IN CONST ACPI_CONTEXT *Context, OUT EFI_ACPI_DESCRIPTION_HEADER **Table);
EFI_STATUS EFIAPI GenerateDbg2 (IN CONST ACPI_CONTEXT *Context, OUT EFI_ACPI_DESCRIPTION_HEADER **Table);
EFI_STATUS EFIAPI GenerateMcfg (IN CONST ACPI_CONTEXT *Context, OUT EFI_ACPI_DESCRIPTION_HEADER **Table);
EFI_STATUS EFIAPI GenerateCsrt (IN CONST ACPI_CONTEXT *Context, OUT EFI_ACPI_DESCRIPTION_HEADER **Table);  // Drivers/SunxiDma.c
EFI_STATUS EFIAPI GenerateTpm2 (IN CONST ACPI_CONTEXT *Context, OUT EFI_ACPI_DESCRIPTION_HEADER **Table);  // Drivers/OpteeFtpm.c

#endif // ACPI_TABLES_DXE_H_
