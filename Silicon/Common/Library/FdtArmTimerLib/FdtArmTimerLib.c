/** @file
  Read the Arm generic timer PPIs from the device tree ("arm,armv8-timer")
  and publish them through the PCDs consumed by ArmPkg's TimerDxe.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/DebugLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/PcdLib.h>

#define GIC_PPI_TYPE    1
#define GIC_PPI_OFFSET  16

STATIC CONST CHAR8 *CONST  mTimerCompat[] = {
  "arm,armv8-timer",
  "arm,armv7-timer",
  NULL
};

typedef enum {
  TimerSecure,
  TimerNonSecure,
  TimerVirtual,
  TimerHyp,
  TimerHypVirtual,
  TimerMax
} TIMER_INDEX;

RETURN_STATUS
EFIAPI
FdtArmTimerLibConstructor (
  VOID
  )
{
  VOID           *Fdt;
  INT32          Node;
  UINT32         Intid[TimerMax];
  UINT32         Type;
  UINT32         Number;
  UINTN          Index;
  RETURN_STATUS  Status;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    return RETURN_NOT_FOUND;
  }

  Node = FdtHelperFindCompatible (Fdt, -1, mTimerCompat, NULL);
  if (Node < 0) {
    DEBUG ((DEBUG_ERROR, "%a: no generic timer node\n", __func__));
    return RETURN_NOT_FOUND;
  }

  for (Index = 0; Index < TimerMax; Index++) {
    Intid[Index] = 0;
    if (!EFI_ERROR (FdtHelperGetGicInterrupt (Fdt, Node, Index, &Type, &Number, NULL)) &&
        (Type == GIC_PPI_TYPE))
    {
      Intid[Index] = Number + GIC_PPI_OFFSET;
    }
  }

  Status = PcdSet32S (PcdArmArchTimerSecIntrNum, Intid[TimerSecure]);
  ASSERT_RETURN_ERROR (Status);
  Status = PcdSet32S (PcdArmArchTimerIntrNum, Intid[TimerNonSecure]);
  ASSERT_RETURN_ERROR (Status);
  Status = PcdSet32S (PcdArmArchTimerVirtIntrNum, Intid[TimerVirtual]);
  ASSERT_RETURN_ERROR (Status);
  Status = PcdSet32S (PcdArmArchTimerHypIntrNum, Intid[TimerHyp]);
  ASSERT_RETURN_ERROR (Status);
  Status = PcdSet32S (PcdArmArchTimerHypVirtIntrNum, Intid[TimerHypVirtual]);
  ASSERT_RETURN_ERROR (Status);

  DEBUG ((
    DEBUG_INFO,
    "Generic timer INTIDs: sec %u ns %u virt %u hyp %u hypvirt %u\n",
    Intid[TimerSecure],
    Intid[TimerNonSecure],
    Intid[TimerVirtual],
    Intid[TimerHyp],
    Intid[TimerHypVirtual]
    ));
  return RETURN_SUCCESS;
}
