/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "AcpiTablesDxe.h"
#include "AcpiDt.h"
#include "Dsdt.h"

#define DSDT_MAX_WINDOWS     8
#define DSDT_MAX_INTERRUPTS  16

EFI_STATUS
DsdtAddRegisters (
  IN OUT AML_BUFFER  *Resources,
  IN     CONST VOID  *Fdt,
  IN     INT32       Node
  )
{
  UINT64 Base, Size;
  UINTN Index;
  for (Index = 0; Index < DSDT_MAX_WINDOWS; Index++) {
    if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, Index, &Base, &Size))) break;
    if (((Base + Size) > MAX_UINT32) || (Size == 0)) {
      DEBUG ((
        DEBUG_ERROR,
        "%a: %a window %u is 0x%lx+0x%lx, which no 32-bit descriptor covers\n",
        __func__, fdt_get_name (Fdt, Node, NULL), (UINT32)Index, Base, Size
      ));
      return EFI_UNSUPPORTED;
    }
    AmlGenRdMemory32Fixed (Resources, TRUE, (UINT32)Base, (UINT32)Size);
  }
  if (Index == 0) return EFI_NOT_FOUND;
  return EFI_SUCCESS;
}

EFI_STATUS
DsdtAddRegisterSpan (
  IN OUT AML_BUFFER  *Resources,
  IN     CONST VOID  *Fdt,
  IN     INT32       Node
  )
{
  UINT64 Base, Size, First = MAX_UINT64, Last = 0;
  UINTN Index;
  for (Index = 0; Index < DSDT_MAX_WINDOWS; Index++) {
    if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, Index, &Base, &Size))) break;
    if (Size == 0) continue;
    if (Base < First) First = Base;
    if ((Base + Size) > Last) Last = Base + Size;
  }
  if (Index == 0) return EFI_NOT_FOUND;
  if ((Last > MAX_UINT32) || (Last <= First)) {
    DEBUG ((
      DEBUG_ERROR,
      "%a: %a spans 0x%lx..0x%lx, which no 32-bit descriptor covers\n",
      __func__, fdt_get_name (Fdt, Node, NULL), First, Last
    ));
    return EFI_UNSUPPORTED;
  }
  AmlGenRdMemory32Fixed (Resources, TRUE, (UINT32)First, (UINT32)(Last - First));
  return EFI_SUCCESS;
}

EFI_STATUS
DsdtAddInterrupts (
  IN OUT AML_BUFFER  *Resources,
  IN     CONST VOID  *Fdt,
  IN     INT32       Node
  )
{
  UINT32 Gsivs[DSDT_MAX_INTERRUPTS];
  UINTN Count;
  for (Count = 0; Count < DSDT_MAX_INTERRUPTS; Count++)
    if (EFI_ERROR (AcpiDtGetInterrupt (Fdt, Node, Count, &Gsivs[Count], NULL))) break;
  if (Count == 0) return EFI_NOT_FOUND;
  AmlGenRdInterrupt (Resources, AML_RD_INT_CONSUMER, Gsivs, Count);
  return EFI_SUCCESS;
}

EFI_STATUS
DsdtAddDtResources (
  IN OUT AML_BUFFER  *Resources,
  IN     CONST VOID  *Fdt,
  IN     INT32       Node
  )
{
  EFI_STATUS Status = DsdtAddRegisters (Resources, Fdt, Node);
  if (EFI_ERROR (Status)) return Status;
  DsdtAddInterrupts (Resources, Fdt, Node);
  return EFI_SUCCESS;
}
