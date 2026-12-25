/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "AcpiTablesDxe.h"
#include "AcpiDt.h"
#include "Timer.h"

STATIC
UINT32
GtdtTimerFlags (
  IN UINT32  DtFlags
  )
{
  UINT32 Flags = 0;
  if ((DtFlags & (ACPI_DT_IRQ_EDGE_RISING | ACPI_DT_IRQ_EDGE_FALLING)) != 0)
    Flags |= EFI_ACPI_6_5_GTDT_TIMER_FLAG_TIMER_INTERRUPT_MODE;
  if ((DtFlags & (ACPI_DT_IRQ_LEVEL_LOW | ACPI_DT_IRQ_EDGE_FALLING)) != 0)
    Flags |= EFI_ACPI_6_5_GTDT_TIMER_FLAG_TIMER_INTERRUPT_POLARITY;
  return Flags;
}

EFI_STATUS
EFIAPI
GenerateGtdt (
  IN  CONST ACPI_CONTEXT           *Context,
  OUT EFI_ACPI_DESCRIPTION_HEADER  **Table
  )
{
  EFI_ACPI_6_5_GENERIC_TIMER_DESCRIPTION_TABLE *Gtdt;
  // Measured on the A733: the timers wake a CPU from the PSCI power-down states,
  // whatever local-timer-stop in the tree says.
  CONST UINT32 AlwaysOn = EFI_ACPI_6_5_GTDT_TIMER_FLAG_ALWAYS_ON_CAPABILITY;
  CONST ACPI_TIMER *Timer = Context->Timer;
  if (!Timer || !Timer->Found) {
    DEBUG ((DEBUG_WARN, "%a: the tree describes no architected timer\n", __func__));
    return EFI_UNSUPPORTED;
  }
  if (!(Gtdt = AllocateZeroPool (sizeof (*Gtdt)))) return EFI_OUT_OF_RESOURCES;
  AcpiInitHeader (
    &Gtdt->Header,
    EFI_ACPI_6_5_GENERIC_TIMER_DESCRIPTION_TABLE_SIGNATURE,
    sizeof (*Gtdt),
    EFI_ACPI_6_5_GENERIC_TIMER_DESCRIPTION_TABLE_REVISION,
    ACPI_CREATOR_ID_INTL
  );
  Gtdt->CntControlBasePhysicalAddress = MAX_UINT64;
  Gtdt->CntReadBasePhysicalAddress    = MAX_UINT64;
  Gtdt->SecurePL1TimerGSIV     = Timer->Gsiv[TIMER_SECURE_EL1];
  Gtdt->SecurePL1TimerFlags    = GtdtTimerFlags (Timer->Flags[TIMER_SECURE_EL1]) | AlwaysOn;
  Gtdt->NonSecurePL1TimerGSIV  = Timer->Gsiv[TIMER_NON_SECURE_EL1];
  Gtdt->NonSecurePL1TimerFlags = GtdtTimerFlags (Timer->Flags[TIMER_NON_SECURE_EL1]) | AlwaysOn;
  Gtdt->VirtualTimerGSIV       = Timer->Gsiv[TIMER_VIRTUAL];
  Gtdt->VirtualTimerFlags      = GtdtTimerFlags (Timer->Flags[TIMER_VIRTUAL]) | AlwaysOn;
  Gtdt->NonSecurePL2TimerGSIV  = Timer->Gsiv[TIMER_NON_SECURE_EL2];
  Gtdt->NonSecurePL2TimerFlags = GtdtTimerFlags (Timer->Flags[TIMER_NON_SECURE_EL2]) | AlwaysOn;
  Gtdt->PlatformTimerCount  = 0;
  Gtdt->PlatformTimerOffset = 0;
  *Table = &Gtdt->Header;
  return EFI_SUCCESS;
}
