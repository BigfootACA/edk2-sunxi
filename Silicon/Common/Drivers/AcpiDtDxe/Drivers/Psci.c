/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "AcpiTablesDxe.h"
#include "AcpiDriver.h"
#include "AcpiDt.h"
#include "Psci.h"

STATIC
VOID
PsciAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  CONST CHAR8 *Method;
  ACPI_PSCI *Psci = Context->Psci;
  if (!Psci || Psci->Found) return;
  Method = fdt_getprop (Context->Fdt, Node, "method", NULL);
  Psci->UseHvc = (BOOLEAN)(Method && (AsciiStrCmp (Method, "hvc") == 0));
  Psci->Found = TRUE;
  DEBUG ((DEBUG_INFO, "%a: PSCI via %a\n", __func__, Psci->UseHvc ? "HVC" : "SMC"));
}

STATIC CONST CHAR8 *CONST  mPsciCompatible[] = {
  "arm,psci-1.0",
  "arm,psci-0.2",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverPsci = {
  .Name       = "PSCI",
  .Compatible = mPsciCompatible,
  .Add        = PsciAdd
};
