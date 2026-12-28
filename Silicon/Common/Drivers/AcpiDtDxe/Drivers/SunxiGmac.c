/** @file
  Allwinner sun60i DWC Ethernet QoS GMAC (\_SB.GMA0, RADXA400) for sunxi_gmac.

  SunxiGmacDxe powers the controller, configures the Allwinner wrapper delay
  chains, resets the PHY, programs MAC_Address0, and stops DMA cleanly at
  ExitBootServices while leaving clocks, wrapper, PHY and MAC address intact
  for the OS driver.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/IoLib.h>
#include "Sunxi.h"

#define GMAC_HID              "RADXA400"
#define GMAC_COMPATIBLE       "allwinner,sunxi-gmac-210"
#define GMAC_CSR_CLOCK_RANGE  4

#define EQOS_MAC_VERSION       0x0110
#define EQOS_MAC_ADDRESS0_HIGH 0x0300
#define EQOS_MAC_ADDRESS0_LOW  0x0304

#define SUN60IW2_CCU_COMPAT    "allwinner,sun60iw2-ccu"
#define SUN60IW2_GMAC0_BASE    0x04500000ULL
#define SUN60IW2_GMAC1_BASE    0x04510000ULL
#define SUN60IW2_GMAC0_BGR     0x141CU
#define SUN60IW2_GMAC1_BGR     0x142CU
#define SUN60IW2_GMAC_BGR_ON   (BIT17 | BIT16 | BIT0)

STATIC
BOOLEAN
GmacCcuClocked (
  IN CONST VOID  *Fdt,
  IN UINT64      Base
  )
{
  INT32   CcuNode;
  UINT64  CcuBase, CcuSize;
  UINT32  BgrOffset, Word;

  if (Base == SUN60IW2_GMAC0_BASE) {
    BgrOffset = SUN60IW2_GMAC0_BGR;
  } else if (Base == SUN60IW2_GMAC1_BASE) {
    BgrOffset = SUN60IW2_GMAC1_BGR;
  } else {
    return TRUE;
  }

  CcuNode = AcpiDtFindCompatible (Fdt, SUN60IW2_CCU_COMPAT);
  if ((CcuNode < 0) || EFI_ERROR (AcpiDtGetReg (Fdt, CcuNode, 0, &CcuBase, &CcuSize)) ||
      (CcuSize < BgrOffset + sizeof (UINT32)))
  {
    return TRUE;
  }

  Word = MmioRead32 ((UINTN)CcuBase + BgrOffset);
  return (Word & SUN60IW2_GMAC_BGR_ON) == SUN60IW2_GMAC_BGR_ON;
}

STATIC
CONST CHAR8 *
GmacGetStringProp (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *Name
  )
{
  CONST CHAR8  *Value;
  INT32        Length;

  Value = fdt_getprop (Fdt, Node, Name, &Length);
  if ((Value == NULL) || (Length <= 1) || (Value[Length - 1] != '\0')) {
    return NULL;
  }

  return Value;
}

STATIC
VOID
GmacAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  AML_BUFFER   Device, Resources, Extra, Address;
  CONST VOID   *Fdt = Context->Fdt;
  CONST CHAR8  *PhyMode;
  CHAR8        Name[5];
  UINT64       Base, Size;
  UINT64       PhyPhandle, PhyReg;
  UINT32       Version, Hi, Lo, PhyAddr;
  UINT8        Mac[6];
  INT32        PhyNode;
  UINTN        Count = 0, Byte;

  if (!AcpiDtIsEnabled (Fdt, Node) || !AcpiDtIsCompatible (Fdt, Node, GMAC_COMPATIBLE)) {
    return;
  }

  if (!DsdtDeviceName (Name, "GMA", "GM", Index)) {
    return;
  }

  if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size)) ||
      (Size < 0x1200) || (Base > MAX_UINT32) || (Size > MAX_UINT32 - Base))
  {
    DEBUG ((DEBUG_ERROR, "%a: %a: bad reg window\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    return;
  }

  //
  // Reading an unclocked or reset-asserted GMAC MMIO register on sun60i hangs
  // the bus. Confirm the CCU bus gate and resets are open before probing EQoS.
  //
  if (!GmacCcuClocked (Fdt, Base)) {
    DEBUG ((DEBUG_WARN, "%a: %a: CCU gate/reset off; %a not published\n",
      __func__, fdt_get_name (Fdt, Node, NULL), Name));
    return;
  }

  Version = MmioRead32 ((UINTN)Base + EQOS_MAC_VERSION);
  if (((Version & 0xFF) < 0x40) || (Version == MAX_UINT32)) {
    DEBUG ((DEBUG_WARN, "%a: %a: EQoS not clocked/ready (ver 0x%08x); %a not published\n",
      __func__, fdt_get_name (Fdt, Node, NULL), Version, Name));
    return;
  }

  Hi     = MmioRead32 ((UINTN)Base + EQOS_MAC_ADDRESS0_HIGH);
  Lo     = MmioRead32 ((UINTN)Base + EQOS_MAC_ADDRESS0_LOW);
  Mac[0] = (UINT8)(Lo & 0xFF);
  Mac[1] = (UINT8)((Lo >> 8) & 0xFF);
  Mac[2] = (UINT8)((Lo >> 16) & 0xFF);
  Mac[3] = (UINT8)((Lo >> 24) & 0xFF);
  Mac[4] = (UINT8)(Hi & 0xFF);
  Mac[5] = (UINT8)((Hi >> 8) & 0xFF);
  if (((Mac[0] & 1) != 0) ||
      ((Mac[0] | Mac[1] | Mac[2] | Mac[3] | Mac[4] | Mac[5]) == 0))
  {
    DEBUG ((DEBUG_WARN, "%a: %a: invalid MAC_Address0; %a not published\n",
      __func__, fdt_get_name (Fdt, Node, NULL), Name));
    return;
  }

  PhyAddr = 1;
  if (!EFI_ERROR (AcpiDtGetInteger (Fdt, Node, "phy-handle", &PhyPhandle))) {
    PhyNode = fdt_node_offset_by_phandle (Fdt, (UINT32)PhyPhandle);
    if ((PhyNode >= 0) && !EFI_ERROR (AcpiDtGetInteger (Fdt, PhyNode, "reg", &PhyReg)) && (PhyReg < 32)) {
      PhyAddr = (UINT32)PhyReg;
    }
  }

  PhyMode = GmacGetStringProp (Fdt, Node, "phy-mode");
  if (PhyMode == NULL) {
    PhyMode = GmacGetStringProp (Fdt, Node, "phy-connection-type");
  }
  if (PhyMode == NULL) {
    PhyMode = "rgmii";
  }

  AmlBufferInit (&Resources);
  AmlGenRdMemory32Fixed (&Resources, TRUE, (UINT32)Base, (UINT32)Size);
  if (EFI_ERROR (DsdtAddInterrupts (&Resources, Fdt, Node))) {
    DEBUG ((DEBUG_ERROR, "%a: %a: no interrupts; %a not published\n",
      __func__, fdt_get_name (Fdt, Node, NULL), Name));
    AmlBufferFree (&Resources);
    return;
  }

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,gmac-handoff", 1);
  SunxiDsdAddInteger (&Extra, &Count, "phy-address", PhyAddr);
  SunxiDsdAddString (&Extra, &Count, "phy-mode", PhyMode);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,gmac-csr-clock-range", GMAC_CSR_CLOCK_RANGE);
  // _DSD allows integers, strings, references and packages of them, no buffers.
  AmlBufferInit (&Address);
  for (Byte = 0; Byte < sizeof (Mac); Byte++) {
    AmlGenInteger (&Address, Mac[Byte]);
  }
  SunxiDsdAddPackage (&Extra, &Count, "mac-address", &Address, sizeof (Mac));
  AmlBufferFree (&Address);

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", GMAC_HID);
  AmlGenNameInteger (&Device, "_UID", Index);
  AmlGenNameInteger (&Device, "_CCA", 0);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  AmlGenDevice (Scope, Name, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, Name);
  DEBUG ((DEBUG_INFO, "%a: %a is %a (%a) at 0x%lx/0x%lx, EQoS v%02x, PHY %u (%a), MAC %02x:%02x:%02x:%02x:%02x:%02x\n",
    __func__, Name, GMAC_HID, fdt_get_name (Fdt, Node, NULL), Base, Size, Version & 0xFF,
    PhyAddr, PhyMode, Mac[0], Mac[1], Mac[2], Mac[3], Mac[4], Mac[5]));

  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

STATIC CONST CHAR8 *CONST  mGmacCompatible[] = {
  GMAC_COMPATIBLE,
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiGmac = {
  .Name       = "sunxi GMAC",
  .Compatible = mGmacCompatible,
  .Add        = GmacAdd,
};
