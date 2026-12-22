/** @file
  ACPI tables generated from the device tree at ReadyToBoot: FADT,
  DSDT, MADT, GTDT, PPTT, SPCR, DBG2, MCFG. Device drivers (Drivers/List.c) turn
  tree nodes into DSDT devices; table generators (Tables/) read the same
  context. The "Generate" variable (ACPI_GENERATOR_PROTOCOL_GUID) set to 0
  switches it off.

  Ported from the QcomPkg AcpiTablesDxe DT-to-ACPI generator; the Qualcomm
  device drivers, CSRT, PDC interrupts and workarounds are left out.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "AcpiTablesDxe.h"
#include "AcpiDriver.h"
#include "AcpiDt.h"
#include "Dbg2.h"
#include "Dsdt.h"
#include "Pcie.h"
#include "Psci.h"
#include "Smmu.h"
#include "Cooling.h"
#include "Timer.h"
#include "AcpiGenerator.h"

#include <Library/TimerLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

STATIC CONST EFI_GUID  mAcpiGeneratorProtocolGuid = ACPI_GENERATOR_PROTOCOL_GUID;
STATIC BOOLEAN         mGenerated = FALSE;

//
// Filled once from the tree, before any table is built. The fallback keeps
// the header well formed for a tree whose root says nothing useful.
//
STATIC ACPI_MACHINE_ID  mMachine = {
  { 'E', 'D', 'K', '2', ' ', ' ' },
  { 'F', 'D', 'T', 'A', 'C', 'P', 'I', ' ' },
  0x00000001
};

STATIC
CHAR8
AcpiUpper (
  IN CHAR8  Character
  )
{
  return ((Character >= 'a') && (Character <= 'z')) ?
         (CHAR8)(Character - 'a' + 'A') : Character;
}

//
// The root node's last compatible string, split at the comma, names the
// chip: "allwinner,sun60i-a733" gives OEM "ALLWIN", table "A733" (the part
// after the last '-', if any) and revision 0x733 (its trailing digits).
//
VOID
AcpiMachineIdRead (
  IN CONST VOID  *Fdt
  )
{
  CONST CHAR8 *List, *Entry = NULL, *Part;
  INT32 Length, Used;
  UINT32 Revision = 0;
  UINTN Index;
  List = fdt_getprop (Fdt, 0, "compatible", &Length);
  if (!List || (Length <= 0)) return;
  for (Used = 0; Used < Length; Used += (INT32)AsciiStrLen (List + Used) + 1)
    Entry = List + Used;
  if (!Entry || (*Entry == '\0')) return;
  Part = Entry;
  while (*Part && (*Part != ',')) Part++;
  if (*Part != ',') return;
  SetMem (mMachine.OemId, sizeof (mMachine.OemId), ' ');
  for (Index = 0; (Index < sizeof (mMachine.OemId)) && ((Entry + Index) < Part); Index++)
    mMachine.OemId[Index] = (UINT8)AcpiUpper (Entry[Index]);
  Part++;
  for (Index = 0; Part[Index]; Index++) {
    if ((Part[Index] == '-') && Part[Index + 1]) {
      Part += Index + 1;
      Index = (UINTN)-1;
    }
  }
  SetMem (mMachine.OemTableId, sizeof (mMachine.OemTableId), ' ');
  for (Index = 0; (Index < sizeof (mMachine.OemTableId)) && Part[Index]; Index++)
    mMachine.OemTableId[Index] = (UINT8)AcpiUpper (Part[Index]);
  for (Index = 0; Part[Index]; Index++) {
    if ((Part[Index] < '0') || (Part[Index] > '9')) {
      Revision = 0;
      continue;
    }
    Revision = (Revision << 4) | (UINT32)(Part[Index] - '0');
  }
  if (Revision) mMachine.OemRevision = Revision;
  DEBUG ((
    DEBUG_INFO,
    "%a: %a -> OEM \"%.6a\", table \"%.8a\", revision 0x%08x\n",
    __func__, Entry, mMachine.OemId, mMachine.OemTableId, mMachine.OemRevision
  ));
}

VOID
AcpiInitHeader (
  OUT EFI_ACPI_DESCRIPTION_HEADER  *Header,
  IN  UINT32                       Signature,
  IN  UINT32                       Length,
  IN  UINT8                        Revision,
  IN  UINT32                       CreatorId
  )
{
  ZeroMem (Header, sizeof (*Header));
  Header->Signature = Signature;
  Header->Length    = Length;
  Header->Revision  = Revision;
  CopyMem (Header->OemId, mMachine.OemId, sizeof (mMachine.OemId));
  CopyMem (&Header->OemTableId, mMachine.OemTableId, sizeof (mMachine.OemTableId));
  Header->OemRevision     = mMachine.OemRevision;
  Header->CreatorId       = CreatorId;
  Header->CreatorRevision = ACPI_CREATOR_REVISION;
}

STATIC
VOID
InstallGeneratedTable (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable,
  IN CONST ACPI_CONTEXT       *Context,
  IN ACPI_TABLE_GENERATOR     Generator,
  IN CONST CHAR8              *Name
  )
{
  EFI_ACPI_DESCRIPTION_HEADER *Table = NULL;
  UINTN TableKey = 0;
  EFI_STATUS Status = Generator (Context, &Table);
  if (Status == EFI_UNSUPPORTED) {
    DEBUG ((DEBUG_INFO, "AcpiTablesDxe: %a not published on this board\n", Name));
    return;
  }
  if (EFI_ERROR (Status) || !Table) {
    DEBUG ((DEBUG_ERROR, "AcpiTablesDxe: generating %a failed: %r\n", Name, Status));
    return;
  }
  Status = AcpiTable->InstallAcpiTable (AcpiTable, Table, Table->Length, &TableKey);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "AcpiTablesDxe: installing %a failed: %r\n", Name, Status));
  } else {
    DEBUG ((DEBUG_INFO, "AcpiTablesDxe: installed %a (%u bytes)\n", Name, Table->Length));
  }
  FreePool (Table);
}

STATIC
BOOLEAN
BuildContext (
  OUT ACPI_CONTEXT    *Context,
  IN  ACPI_NAMESPACE  *Namespace
  )
{
  ZeroMem (Context, sizeof (*Context));
  Context->Fdt = AcpiDtGetTree ();
  if (!Context->Fdt) return FALSE;
  AcpiNamespaceInit (Namespace);
  Context->Namespace = Namespace;
  if (EFI_ERROR (AcpiTopologyRead (Context->Fdt, &Context->Topology))) {
    DEBUG ((DEBUG_ERROR, "AcpiTablesDxe: the tree describes no cores\n"));
    return FALSE;
  }
  Context->HasConsole = !EFI_ERROR (SerialFindConsole (Context->Fdt, &Context->Console));
  if (!Context->HasConsole)
    DEBUG ((DEBUG_WARN, "AcpiTablesDxe: the tree names no serial console\n"));
  return TRUE;
}

STATIC
VOID
InstallTables (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable,
  IN CONST ACPI_CONTEXT       *Context
  )
{
  InstallGeneratedTable (AcpiTable, Context, GenerateFadt, "FACP");
  InstallGeneratedTable (AcpiTable, Context, GenerateDsdt, "DSDT");
  InstallGeneratedTable (AcpiTable, Context, GenerateMadt, "APIC");
  InstallGeneratedTable (AcpiTable, Context, GenerateGtdt, "GTDT");
  InstallGeneratedTable (AcpiTable, Context, GeneratePptt, "PPTT");
  InstallGeneratedTable (AcpiTable, Context, GenerateSpcr, "SPCR");
  InstallGeneratedTable (AcpiTable, Context, GenerateDbg2, "DBG2");
  InstallGeneratedTable (AcpiTable, Context, GenerateMcfg, "MCFG");
  InstallGeneratedTable (AcpiTable, Context, GenerateCsrt, "CSRT");
  InstallGeneratedTable (AcpiTable, Context, GenerateTpm2, "TPM2");
}

//
// The performance counter can run either way and need not exist at all; a
// zero frequency means the platform has no counter, and nothing is timed.
//
STATIC
UINT64
ElapsedMicroseconds (
  IN UINT64  Start
  )
{
  UINT64 Low, High, Now = GetPerformanceCounter ();
  if (GetPerformanceCounterProperties (&Low, &High) == 0) return 0;
  return GetTimeInNanoSecond ((Low <= High) ? (Now - Start) : (Start - Now)) / 1000;
}

STATIC
EFI_STATUS
GenerateEverything (
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable  OPTIONAL
  )
{
  EFI_STATUS Status;
  ACPI_CONTEXT Context;
  ACPI_NAMESPACE Namespace;
  ACPI_DBG2_PORTS Dbg2Ports;
  ACPI_TIMER Timer;
  ACPI_PSCI Psci;
  ACPI_PCIE Pcie;
  ACPI_SMMUS Smmus;
  ACPI_COOLING Cooling;
  AML_BUFFER Devices, SystemInit;
  UINT64 Start;
  if (mGenerated) return EFI_SUCCESS;
  Start = GetPerformanceCounter ();
  if (!AcpiTable) {
    Status = gBS->LocateProtocol (&gEfiAcpiTableProtocolGuid, NULL, (VOID **)&AcpiTable);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "AcpiTablesDxe: no ACPI table protocol: %r\n", Status));
      return EFI_UNSUPPORTED;
    }
  }
  if (!BuildContext (&Context, &Namespace)) {
    DEBUG ((DEBUG_ERROR, "AcpiTablesDxe: no device tree; nothing generated\n"));
    return EFI_NOT_FOUND;
  }
  ZeroMem (&Dbg2Ports, sizeof (Dbg2Ports));
  ZeroMem (&Timer, sizeof (Timer));
  ZeroMem (&Psci, sizeof (Psci));
  ZeroMem (&Pcie, sizeof (Pcie));
  ZeroMem (&Smmus, sizeof (Smmus));
  ZeroMem (&Cooling, sizeof (Cooling));
  AmlBufferInit (&Devices);
  Context.Dbg2    = &Dbg2Ports;
  Context.Timer   = &Timer;
  Context.Psci    = &Psci;
  Context.Pcie    = &Pcie;
  Context.Smmus   = &Smmus;
  Context.Cooling = &Cooling;
  Context.Devices = &Devices;
  AmlBufferInit (&SystemInit);
  Context.SystemInit = &SystemInit;
  AcpiMachineIdRead (Context.Fdt);
  DsdtResetTreeHardwareIds ();
  AcpiRunDrivers (&Context);
  if (SystemInit.Size) AmlGenMethod (&Devices, "_INI", 0, FALSE, &SystemInit);
  AmlBufferFree (&SystemInit);
  mGenerated = TRUE;
  InstallTables (AcpiTable, &Context);
  AmlBufferFree (&Devices);
  AcpiNamespaceFree (&Namespace);
  AcpiTopologyFree (&Context.Topology);
  DEBUG ((DEBUG_INFO, "AcpiTablesDxe: generated in %lu us\n", ElapsedMicroseconds (Start)));
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
AcpiGeneratorGenerate (
  IN ACPI_GENERATOR_PROTOCOL  *This,
  IN EFI_ACPI_TABLE_PROTOCOL  *AcpiTable  OPTIONAL
  )
{
  return GenerateEverything (AcpiTable);
}

STATIC ACPI_GENERATOR_PROTOCOL  mAcpiGenerator = {
  AcpiGeneratorGenerate
};

STATIC
BOOLEAN
GeneratorEnabled (
  VOID
  )
{
  EFI_STATUS Status;
  UINT8 Enabled = 1;
  UINTN Size = sizeof (Enabled);
  Status = gRT->GetVariable (
    ACPI_GENERATOR_ENABLE_VARIABLE,
    (EFI_GUID *)&mAcpiGeneratorProtocolGuid,
    NULL, &Size, &Enabled
  );
  if (EFI_ERROR (Status) || (Size != sizeof (Enabled))) return TRUE;
  return (BOOLEAN)(Enabled != 0);
}

STATIC
VOID
EFIAPI
AcpiTablesDxeOnReadyToBoot (
  IN EFI_EVENT  Event,
  IN VOID       *Cotext
  )
{
  if (!GeneratorEnabled ()) {
    DEBUG ((DEBUG_WARN, "AcpiTablesDxe: switched off; publishing nothing\n"));
    return;
  }
  GenerateEverything (NULL);
}

EFI_STATUS
EFIAPI
AcpiTablesDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS Status;
  EFI_EVENT ReadyToBoot;
  VOID *Running;
  //
  // The driver may be in the firmware volume and also be started from a
  // disk by the boot manager (\EFI\edk2-sunxi\AcpiDtDxe.efi); only the
  // first instance generates, or every table would be installed twice.
  //
  if (!EFI_ERROR (gBS->LocateProtocol ((EFI_GUID *)&mAcpiGeneratorProtocolGuid, NULL, &Running))) {
    DEBUG ((DEBUG_WARN, "AcpiTablesDxe: another instance is already running\n"));
    return EFI_ALREADY_STARTED;
  }
  Status = EfiCreateEventReadyToBootEx (TPL_CALLBACK, AcpiTablesDxeOnReadyToBoot, NULL, &ReadyToBoot);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "AcpiTablesDxe: no ReadyToBoot event: %r\n", Status));
    return Status;
  }
  Status = gBS->InstallMultipleProtocolInterfaces (
    &ImageHandle, &mAcpiGeneratorProtocolGuid, &mAcpiGenerator, NULL
  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "AcpiTablesDxe: publishing the generator: %r\n", Status));
    gBS->CloseEvent (ReadyToBoot);
    return Status;
  }
  DEBUG ((DEBUG_INFO, "AcpiTablesDxe: ready; generating at ReadyToBoot\n"));
  return EFI_SUCCESS;
}
