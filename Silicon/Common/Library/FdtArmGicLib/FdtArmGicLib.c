/** @file
  Discover the GICv3 distributor/redistributor from the device tree and
  publish them through the dynamic PCDs consumed by ArmPkg's ArmGicDxe.

  Linked as a NULL library into ArmGicDxe; the constructor runs before the
  driver entry point.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/DebugLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/PcdLib.h>

STATIC CONST CHAR8 *CONST  mGicV3Compat[] = {
  "arm,gic-v3",
  NULL
};

RETURN_STATUS
EFIAPI
FdtArmGicLibConstructor (
  VOID
  )
{
  VOID           *Fdt;
  INT32          Node;
  UINT64         DistBase;
  UINT64         RedistBase;
  RETURN_STATUS  Status;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    DEBUG ((DEBUG_ERROR, "%a: no device tree\n", __func__));
    return RETURN_NOT_FOUND;
  }

  Node = FdtHelperFindCompatible (Fdt, -1, mGicV3Compat, NULL);
  if (Node < 0) {
    DEBUG ((DEBUG_ERROR, "%a: no arm,gic-v3 node\n", __func__));
    return RETURN_NOT_FOUND;
  }

  Status = FdtHelperGetReg (Fdt, Node, 0, &DistBase, NULL);
  if (!RETURN_ERROR (Status)) {
    Status = FdtHelperGetReg (Fdt, Node, 1, &RedistBase, NULL);
  }

  if (RETURN_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: bad GIC reg: %r\n", __func__, Status));
    return Status;
  }

  Status = PcdSet64S (PcdGicDistributorBase, DistBase);
  ASSERT_RETURN_ERROR (Status);
  Status = PcdSet64S (PcdGicRedistributorsBase, RedistBase);
  ASSERT_RETURN_ERROR (Status);

  DEBUG ((DEBUG_INFO, "GICv3: GICD @ 0x%lx, GICR @ 0x%lx\n", DistBase, RedistBase));
  return RETURN_SUCCESS;
}
