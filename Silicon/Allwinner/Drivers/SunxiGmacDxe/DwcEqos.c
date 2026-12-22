/** @file
  DesignWare Ethernet QoS core: MDIO and clause 22 PHY, queue 0 MTL/DMA set-up,
  polled transmit / receive over driver-owned bounce buffers (non-cacheable,
  below 4 GiB: the sun60i GMAC master only reaches 32 bits).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "DwcEqos.h"

#define MDIO_TIMEOUT_US        10000
#define RESET_TIMEOUT_US       200000
#define PHY_RESET_TIMEOUT_US   500000

//
// Motorcomm YT8531 extended registers (indirect through 0x1E / 0x1F)
//
#define MOTORCOMM_PHY_ID          0x4F51E91B
#define YT_EXT_ADDR               0x1E
#define YT_EXT_DATA               0x1F
#define YT_CHIP_CONFIG            0xA001
#define   YT_CCR_RXC_DLY_EN         BIT8
#define YT_RGMII_CONFIG1          0xA003
#define   YT_RC1R_RX_DELAY_MASK     (0xFU << 10)
#define   YT_RC1R_FE_TX_DELAY_MASK  (0xFU << 4)
#define   YT_RC1R_GE_TX_DELAY_MASK  0xFU

STATIC
EFI_STATUS
MdioWait (
  IN SUNXI_GMAC  *Gmac
  )
{
  UINTN  Waited;

  for (Waited = 0; Waited < MDIO_TIMEOUT_US; Waited += 10) {
    if ((MmioRead32 (Gmac->Base + EQOS_MAC_MDIO_ADDRESS) & EQOS_MDIO_GB) == 0) {
      return EFI_SUCCESS;
    }

    MicroSecondDelay (10);
  }

  return EFI_TIMEOUT;
}

STATIC
EFI_STATUS
MdioRead (
  IN  SUNXI_GMAC  *Gmac,
  IN  UINT32      Reg,
  OUT UINT16      *Value
  )
{
  EFI_STATUS  Status;

  Status = MdioWait (Gmac);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  MmioWrite32 (
    Gmac->Base + EQOS_MAC_MDIO_ADDRESS,
    EQOS_MDIO_PA (Gmac->PhyAddr) | EQOS_MDIO_RDA (Reg) | EQOS_MDIO_CR (Gmac->CsrClockRange) |
    EQOS_MDIO_GOC_READ | EQOS_MDIO_GB
    );
  Status = MdioWait (Gmac);
  if (!EFI_ERROR (Status)) {
    *Value = (UINT16)MmioRead32 (Gmac->Base + EQOS_MAC_MDIO_DATA);
  }

  return Status;
}

STATIC
EFI_STATUS
MdioWrite (
  IN SUNXI_GMAC  *Gmac,
  IN UINT32      Reg,
  IN UINT16      Value
  )
{
  EFI_STATUS  Status;

  Status = MdioWait (Gmac);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  MmioWrite32 (Gmac->Base + EQOS_MAC_MDIO_DATA, Value);
  MmioWrite32 (
    Gmac->Base + EQOS_MAC_MDIO_ADDRESS,
    EQOS_MDIO_PA (Gmac->PhyAddr) | EQOS_MDIO_RDA (Reg) | EQOS_MDIO_CR (Gmac->CsrClockRange) |
    EQOS_MDIO_GOC_WRITE | EQOS_MDIO_GB
    );
  return MdioWait (Gmac);
}

STATIC
VOID
MotorcommExtModify (
  IN SUNXI_GMAC  *Gmac,
  IN UINT16      Reg,
  IN UINT16      Clear,
  IN UINT16      Set
  )
{
  UINT16  Value;

  if (EFI_ERROR (MdioWrite (Gmac, YT_EXT_ADDR, Reg)) || EFI_ERROR (MdioRead (Gmac, YT_EXT_DATA, &Value))) {
    return;
  }

  MdioWrite (Gmac, YT_EXT_DATA, (Value & ~Clear) | Set);
}

/**
  Find / reset the PHY and start autonegotiation (10/100/1000, pause).
**/
EFI_STATUS
EqosPhyInit (
  IN SUNXI_GMAC  *Gmac
  )
{
  UINT16      Id1;
  UINT16      Id2;
  UINT16      Bmcr;
  UINTN       Waited;
  UINT32      Addr;
  EFI_STATUS  Status;

  //
  // The device tree address first, else the first address that answers.
  //
  Status = MdioRead (Gmac, MII_PHYID1, &Id1);
  if (EFI_ERROR (Status) || (Id1 == 0xFFFF) || (Id1 == 0)) {
    for (Addr = 0; Addr < 32; Addr++) {
      Gmac->PhyAddr = Addr;
      Status        = MdioRead (Gmac, MII_PHYID1, &Id1);
      if (!EFI_ERROR (Status) && (Id1 != 0xFFFF) && (Id1 != 0)) {
        break;
      }
    }

    if (Addr == 32) {
      DEBUG ((DEBUG_ERROR, "%a: %a: no PHY on MDIO (%r)\n", __func__, Gmac->Path, Status));
      return EFI_NOT_FOUND;
    }
  }

  MdioRead (Gmac, MII_PHYID2, &Id2);
  Gmac->PhyId = ((UINT32)Id1 << 16) | Id2;

  MdioWrite (Gmac, MII_BMCR, MII_BMCR_RESET);
  for (Waited = 0; Waited < PHY_RESET_TIMEOUT_US; Waited += 1000) {
    if (!EFI_ERROR (MdioRead (Gmac, MII_BMCR, &Bmcr)) && ((Bmcr & MII_BMCR_RESET) == 0)) {
      break;
    }

    MicroSecondDelay (1000);
  }

  //
  // Motorcomm YT8531, phy-mode "rgmii": the MAC delay chains provide the
  // RGMII clock skew, the PHY adds none (as Linux's motorcomm driver does).
  //
  if ((Gmac->PhyId & 0xFFFFFFF0) == (MOTORCOMM_PHY_ID & 0xFFFFFFF0)) {
    MotorcommExtModify (Gmac, YT_CHIP_CONFIG, YT_CCR_RXC_DLY_EN, 0);
    MotorcommExtModify (
      Gmac,
      YT_RGMII_CONFIG1,
      YT_RC1R_RX_DELAY_MASK | YT_RC1R_FE_TX_DELAY_MASK | YT_RC1R_GE_TX_DELAY_MASK,
      0
      );
  }

  MdioWrite (
    Gmac,
    MII_ANAR,
    MII_ANAR_SELECTOR | MII_ANAR_10 | MII_ANAR_10FD | MII_ANAR_100 | MII_ANAR_100FD |
    MII_ANAR_PAUSE | MII_ANAR_ASM_PAUSE
    );
  MdioWrite (Gmac, MII_GTCR, MII_GTCR_1000FD);
  MdioWrite (Gmac, MII_BMCR, MII_BMCR_ANENABLE | MII_BMCR_ANRESTART);

  DEBUG ((DEBUG_INFO, "%a: %a: PHY %u id 0x%08x, autonegotiating\n", __func__, Gmac->Path, Gmac->PhyAddr, Gmac->PhyId));
  return EFI_SUCCESS;
}

/**
  Read the PHY link; on a change, program MAC speed / duplex.
  @return Link up.
**/
BOOLEAN
EqosUpdateLink (
  IN SUNXI_GMAC  *Gmac
  )
{
  UINT16   Bmsr;
  UINT16   Anar;
  UINT16   Anlpar;
  UINT16   Gtcr;
  UINT16   Gtsr;
  UINT32   Speed;
  BOOLEAN  Full;
  UINT32   Conf;

  //
  // BMSR link status is latched low: the second read is the current one.
  //
  MdioRead (Gmac, MII_BMSR, &Bmsr);
  if (EFI_ERROR (MdioRead (Gmac, MII_BMSR, &Bmsr))) {
    return FALSE;
  }

  Speed = 0;
  Full  = FALSE;
  if (((Bmsr & MII_BMSR_LINK) != 0) && ((Bmsr & MII_BMSR_ANCOMPLETE) != 0)) {
    MdioRead (Gmac, MII_GTCR, &Gtcr);
    MdioRead (Gmac, MII_GTSR, &Gtsr);
    MdioRead (Gmac, MII_ANAR, &Anar);
    MdioRead (Gmac, MII_ANLPAR, &Anlpar);
    Anar &= Anlpar;
    if (((Gtcr & MII_GTCR_1000FD) != 0) && ((Gtsr & MII_GTSR_LP_1000FD) != 0)) {
      Speed = 1000;
      Full  = TRUE;
    } else if ((Anar & MII_ANAR_100FD) != 0) {
      Speed = 100;
      Full  = TRUE;
    } else if ((Anar & MII_ANAR_100) != 0) {
      Speed = 100;
    } else if ((Anar & MII_ANAR_10FD) != 0) {
      Speed = 10;
      Full  = TRUE;
    } else {
      Speed = 10;
    }
  }

  if ((Speed != Gmac->Speed) || (Full != Gmac->FullDuplex)) {
    Conf = MmioRead32 (Gmac->Base + EQOS_MAC_CONFIGURATION);
    Conf &= ~(EQOS_MAC_CONF_PS | EQOS_MAC_CONF_FES | EQOS_MAC_CONF_DM);
    if (Speed == 100) {
      Conf |= EQOS_MAC_CONF_PS | EQOS_MAC_CONF_FES;
    } else if (Speed == 10) {
      Conf |= EQOS_MAC_CONF_PS;
    }

    if (Full) {
      Conf |= EQOS_MAC_CONF_DM;
    }

    MmioWrite32 (Gmac->Base + EQOS_MAC_CONFIGURATION, Conf);
    if (Speed != 0) {
      DEBUG ((DEBUG_INFO, "%a: %a: link up %u Mb/s %a duplex\n", __func__, Gmac->Path, Speed, Full ? "full" : "half"));
    } else {
      DEBUG ((DEBUG_INFO, "%a: %a: link down\n", __func__, Gmac->Path));
    }

    Gmac->Speed      = Speed;
    Gmac->FullDuplex = Full;
  }

  return Speed != 0;
}

/**
  One non-cacheable allocation below 4 GiB: TX ring, RX ring, buffers.
**/
EFI_STATUS
EqosAllocateRings (
  IN SUNXI_GMAC  *Gmac
  )
{
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Desc;
  UINTN                            Size;
  EFI_STATUS                       Status;

  Size           = EFI_PAGE_SIZE * 2 + EQOS_BUFFER_SIZE * (EQOS_TX_DESC_COUNT + EQOS_RX_DESC_COUNT);
  Gmac->DmaPages = EFI_SIZE_TO_PAGES (Size);
  Gmac->DmaBase  = MAX_UINT32;
  Status         = gBS->AllocatePages (AllocateMaxAddress, EfiBootServicesData, Gmac->DmaPages, &Gmac->DmaBase);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gDS->GetMemorySpaceDescriptor (Gmac->DmaBase, &Desc);
  if (!EFI_ERROR (Status)) {
    Status = gDS->SetMemorySpaceAttributes (
                    Gmac->DmaBase,
                    EFI_PAGES_TO_SIZE (Gmac->DmaPages),
                    (Desc.Attributes & ~(UINT64)(EFI_MEMORY_UC | EFI_MEMORY_WC | EFI_MEMORY_WT | EFI_MEMORY_WB | EFI_MEMORY_UCE | EFI_MEMORY_WP)) | EFI_MEMORY_WC
                    );
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: non-cacheable mapping: %r\n", __func__, Status));
    gBS->FreePages (Gmac->DmaBase, Gmac->DmaPages);
    return Status;
  }

  ZeroMem ((VOID *)(UINTN)Gmac->DmaBase, EFI_PAGES_TO_SIZE (Gmac->DmaPages));
  Gmac->TxRing    = (EQOS_DESC *)(UINTN)Gmac->DmaBase;
  Gmac->RxRing    = (EQOS_DESC *)(UINTN)(Gmac->DmaBase + EFI_PAGE_SIZE);
  Gmac->TxBuffers = (UINT8 *)(UINTN)(Gmac->DmaBase + 2 * EFI_PAGE_SIZE);
  Gmac->RxBuffers = Gmac->TxBuffers + EQOS_BUFFER_SIZE * EQOS_TX_DESC_COUNT;
  return EFI_SUCCESS;
}

STATIC
UINT32
DescAddr (
  IN EQOS_DESC  *Ring,
  IN UINT32     Index
  )
{
  return (UINT32)(UINTN)&Ring[Index];
}

STATIC
VOID
RxGive (
  IN SUNXI_GMAC  *Gmac,
  IN UINT32      Index
  )
{
  EQOS_DESC  *Desc;

  Desc       = &Gmac->RxRing[Index];
  Desc->Des0 = (UINT32)(UINTN)(Gmac->RxBuffers + Index * EQOS_BUFFER_SIZE);
  Desc->Des1 = 0;
  Desc->Des2 = 0;
  MemoryFence ();
  Desc->Des3 = EQOS_RDES3_OWN | EQOS_RDES3_IOC | EQOS_RDES3_BUF1V;
  MemoryFence ();
  MmioWrite32 (Gmac->Base + EQOS_DMA_CH0_RXDESC_TAIL, DescAddr (Gmac->RxRing, Index));
}

VOID
EqosSetMacAddress (
  IN SUNXI_GMAC             *Gmac,
  IN CONST EFI_MAC_ADDRESS  *Mac
  )
{
  MmioWrite32 (
    Gmac->Base + EQOS_MAC_ADDRESS0_HIGH,
    EQOS_MAC_ADDR_AE | Mac->Addr[4] | ((UINT32)Mac->Addr[5] << 8)
    );
  MmioWrite32 (
    Gmac->Base + EQOS_MAC_ADDRESS0_LOW,
    Mac->Addr[0] | ((UINT32)Mac->Addr[1] << 8) | ((UINT32)Mac->Addr[2] << 16) | ((UINT32)Mac->Addr[3] << 24)
    );
}

VOID
EqosSetFilter (
  IN SUNXI_GMAC  *Gmac,
  IN UINT32      ReceiveFilter
  )
{
  UINT32  Filter;

  Filter = 0;
  if ((ReceiveFilter & EFI_SIMPLE_NETWORK_RECEIVE_PROMISCUOUS) != 0) {
    Filter |= EQOS_MAC_PF_PR;
  }

  if ((ReceiveFilter & (EFI_SIMPLE_NETWORK_RECEIVE_MULTICAST | EFI_SIMPLE_NETWORK_RECEIVE_PROMISCUOUS_MULTICAST)) != 0) {
    Filter |= EQOS_MAC_PF_PM;
  }

  if ((ReceiveFilter & EFI_SIMPLE_NETWORK_RECEIVE_BROADCAST) == 0) {
    Filter |= EQOS_MAC_PF_DBF;
  }

  MmioWrite32 (Gmac->Base + EQOS_MAC_PACKET_FILTER, Filter);
}

/**
  Software reset, MTL queue 0, DMA channel 0 rings, MAC on. The PHY must be
  out of reset (the reset completes on its RX clock).
**/
EFI_STATUS
EqosHwInit (
  IN SUNXI_GMAC  *Gmac
  )
{
  UINTN   Waited;
  UINT32  Feature1;
  UINT32  TxFifo;
  UINT32  RxFifo;
  UINT32  Index;

  MmioOr32 (Gmac->Base + EQOS_DMA_MODE, EQOS_DMA_MODE_SWR);
  for (Waited = 0; Waited < RESET_TIMEOUT_US; Waited += 10) {
    if ((MmioRead32 (Gmac->Base + EQOS_DMA_MODE) & EQOS_DMA_MODE_SWR) == 0) {
      break;
    }

    MicroSecondDelay (10);
  }

  if (Waited >= RESET_TIMEOUT_US) {
    DEBUG ((DEBUG_ERROR, "%a: %a: DMA reset stuck (no PHY clock?)\n", __func__, Gmac->Path));
    return EFI_DEVICE_ERROR;
  }

  //
  // MTL queue 0, store and forward, whole FIFOs.
  //
  Feature1 = MmioRead32 (Gmac->Base + EQOS_MAC_HW_FEATURE1);
  RxFifo   = 128U << (Feature1 & 0x1F);
  TxFifo   = 128U << ((Feature1 >> 6) & 0x1F);
  MmioWrite32 (
    Gmac->Base + EQOS_MTL_TXQ0_OPERATION_MODE,
    EQOS_MTL_TXQ_TSF | EQOS_MTL_TXQ_TXQEN | (((TxFifo / 256) - 1) << EQOS_MTL_TXQ_TQS_SHIFT)
    );
  MmioWrite32 (
    Gmac->Base + EQOS_MTL_RXQ0_OPERATION_MODE,
    EQOS_MTL_RXQ_RSF | (((RxFifo / 256) - 1) << EQOS_MTL_RXQ_RQS_SHIFT)
    );
  MmioAndThenOr32 (Gmac->Base + EQOS_MAC_RXQ_CTRL0, ~(UINT32)EQOS_MAC_RXQ0EN_MASK, EQOS_MAC_RXQ0EN_DCB);

  //
  // DMA: 32-bit addresses, bursts up to 16, channel 0 rings.
  //
  MmioWrite32 (
    Gmac->Base + EQOS_DMA_SYSBUS_MODE,
    EQOS_DMA_SYSBUS_FB | EQOS_DMA_SYSBUS_AAL | EQOS_DMA_SYSBUS_BLEN16 | EQOS_DMA_SYSBUS_BLEN8 |
    EQOS_DMA_SYSBUS_BLEN4 | EQOS_DMA_SYSBUS_RD_OSR (3) | EQOS_DMA_SYSBUS_WR_OSR (3)
    );
  MmioWrite32 (Gmac->Base + EQOS_DMA_CH0_CONTROL, 0);
  MmioWrite32 (Gmac->Base + EQOS_DMA_CH0_TX_CONTROL, EQOS_DMA_CH_PBL (16) | EQOS_DMA_CH_TX_OSF);
  MmioWrite32 (Gmac->Base + EQOS_DMA_CH0_RX_CONTROL, EQOS_DMA_CH_PBL (16) | EQOS_DMA_CH_RX_RBSZ (EQOS_BUFFER_SIZE));
  MmioWrite32 (Gmac->Base + EQOS_DMA_CH0_INTERRUPT_ENABLE, 0);

  ZeroMem (Gmac->TxRing, sizeof (EQOS_DESC) * EQOS_TX_DESC_COUNT);
  ZeroMem (Gmac->RxRing, sizeof (EQOS_DESC) * EQOS_RX_DESC_COUNT);
  ZeroMem (Gmac->TxCallerBuffer, sizeof (Gmac->TxCallerBuffer));
  Gmac->TxHead  = 0;
  Gmac->TxTail  = 0;
  Gmac->RxIndex = 0;

  MmioWrite32 (Gmac->Base + EQOS_DMA_CH0_TXDESC_LIST_HI, 0);
  MmioWrite32 (Gmac->Base + EQOS_DMA_CH0_TXDESC_LIST_LO, DescAddr (Gmac->TxRing, 0));
  MmioWrite32 (Gmac->Base + EQOS_DMA_CH0_TXDESC_RING_LEN, EQOS_TX_DESC_COUNT - 1);
  MmioWrite32 (Gmac->Base + EQOS_DMA_CH0_TXDESC_TAIL, DescAddr (Gmac->TxRing, 0));
  MmioWrite32 (Gmac->Base + EQOS_DMA_CH0_RXDESC_LIST_HI, 0);
  MmioWrite32 (Gmac->Base + EQOS_DMA_CH0_RXDESC_LIST_LO, DescAddr (Gmac->RxRing, 0));
  MmioWrite32 (Gmac->Base + EQOS_DMA_CH0_RXDESC_RING_LEN, EQOS_RX_DESC_COUNT - 1);

  //
  // MAC: address, filter, no flow control, strip CRC / pad.
  //
  EqosSetMacAddress (Gmac, &Gmac->Mode.CurrentAddress);
  EqosSetFilter (Gmac, Gmac->Mode.ReceiveFilterSetting);
  MmioWrite32 (Gmac->Base + EQOS_MAC_Q0_TX_FLOW_CTRL, 0);
  MmioWrite32 (Gmac->Base + EQOS_MAC_RX_FLOW_CTRL, 0);
  MmioWrite32 (Gmac->Base + EQOS_MAC_INTERRUPT_ENABLE, 0);
  MmioWrite32 (Gmac->Base + EQOS_MAC_CONFIGURATION, EQOS_MAC_CONF_ACS | EQOS_MAC_CONF_CST);
  Gmac->Speed      = 0;
  Gmac->FullDuplex = FALSE;
  EqosUpdateLink (Gmac);

  MmioOr32 (Gmac->Base + EQOS_DMA_CH0_TX_CONTROL, EQOS_DMA_CH_TX_ST);
  MmioOr32 (Gmac->Base + EQOS_DMA_CH0_RX_CONTROL, EQOS_DMA_CH_RX_SR);
  for (Index = 0; Index < EQOS_RX_DESC_COUNT; Index++) {
    RxGive (Gmac, Index);
  }

  MmioOr32 (Gmac->Base + EQOS_MAC_CONFIGURATION, EQOS_MAC_CONF_TE | EQOS_MAC_CONF_RE);
  Gmac->HwUp = TRUE;
  DEBUG ((
    DEBUG_INFO,
    "%a: %a: DWC EQoS v%02x, FIFO tx %u rx %u, rings at 0x%lx\n",
    __func__,
    Gmac->Path,
    MmioRead32 (Gmac->Base + EQOS_MAC_VERSION) & 0xFF,
    TxFifo,
    RxFifo,
    Gmac->DmaBase
    ));
  return EFI_SUCCESS;
}

/**
  Quiesce: stop TX DMA (after the queue drains), MAC, RX DMA. The MAC
  address registers are kept for the OS.
**/
VOID
EqosHwStop (
  IN SUNXI_GMAC  *Gmac
  )
{
  UINTN  Waited;

  if (!Gmac->HwUp) {
    return;
  }

  MmioAnd32 (Gmac->Base + EQOS_DMA_CH0_TX_CONTROL, ~(UINT32)EQOS_DMA_CH_TX_ST);
  for (Waited = 0; Waited < 10000; Waited += 10) {
    if ((MmioRead32 (Gmac->Base + EQOS_DMA_DEBUG_STATUS0) & (0xFU << 12)) == 0) {   // TPS0 stopped
      break;
    }

    MicroSecondDelay (10);
  }

  MmioAnd32 (Gmac->Base + EQOS_MAC_CONFIGURATION, ~(UINT32)(EQOS_MAC_CONF_TE | EQOS_MAC_CONF_RE));
  MmioAnd32 (Gmac->Base + EQOS_DMA_CH0_RX_CONTROL, ~(UINT32)EQOS_DMA_CH_RX_SR);
  MmioWrite32 (Gmac->Base + EQOS_DMA_CH0_STATUS, MAX_UINT32);
  Gmac->HwUp = FALSE;
}

EFI_STATUS
EqosTransmit (
  IN SUNXI_GMAC  *Gmac,
  IN VOID        *Frame,
  IN UINTN       Length,
  IN VOID        *CallerBuffer
  )
{
  EQOS_DESC  *Desc;
  UINT32     Index;
  UINT32     Next;
  UINT8      *Buffer;

  if ((Length == 0) || (Length > EQOS_MAX_FRAME)) {
    return EFI_INVALID_PARAMETER;
  }

  Index = Gmac->TxHead;
  Next  = (Index + 1) % EQOS_TX_DESC_COUNT;
  if (Next == Gmac->TxTail) {
    return EFI_NOT_READY;
  }

  Buffer = Gmac->TxBuffers + Index * EQOS_BUFFER_SIZE;
  CopyMem (Buffer, Frame, Length);
  if (Length < 60) {
    ZeroMem (Buffer + Length, 60 - Length);
    Length = 60;
  }

  Gmac->TxCallerBuffer[Index] = CallerBuffer;
  Desc                        = &Gmac->TxRing[Index];
  Desc->Des0                  = (UINT32)(UINTN)Buffer;
  Desc->Des1                  = 0;
  Desc->Des2                  = (UINT32)Length;
  MemoryFence ();
  Desc->Des3 = EQOS_TDES3_OWN | EQOS_TDES3_FD | EQOS_TDES3_LD | (UINT32)Length;
  MemoryFence ();
  Gmac->TxHead = Next;
  MmioWrite32 (Gmac->Base + EQOS_DMA_CH0_TXDESC_TAIL, DescAddr (Gmac->TxRing, Next));
  return EFI_SUCCESS;
}

/**
  @return The caller buffer of the oldest completed transmit, or NULL.
**/
VOID *
EqosReclaimTx (
  IN SUNXI_GMAC  *Gmac
  )
{
  VOID    *Caller;
  UINT32  Index;

  Index = Gmac->TxTail;
  if ((Index == Gmac->TxHead) || ((Gmac->TxRing[Index].Des3 & EQOS_TDES3_OWN) != 0)) {
    return NULL;
  }

  Caller                      = Gmac->TxCallerBuffer[Index];
  Gmac->TxCallerBuffer[Index] = NULL;
  Gmac->TxTail                = (Index + 1) % EQOS_TX_DESC_COUNT;
  return Caller;
}

EFI_STATUS
EqosReceive (
  IN     SUNXI_GMAC  *Gmac,
  OUT    VOID        *Buffer,
  IN OUT UINTN       *Length
  )
{
  EQOS_DESC  *Desc;
  UINT32     Index;
  UINT32     Des3;
  UINTN      FrameLength;

  for ( ; ;) {
    Index = Gmac->RxIndex;
    Desc  = &Gmac->RxRing[Index];
    Des3  = Desc->Des3;
    if ((Des3 & EQOS_RDES3_OWN) != 0) {
      return EFI_NOT_READY;
    }

    MemoryFence ();
    if (((Des3 & (EQOS_RDES3_ES | EQOS_RDES3_CTXT)) != 0) ||
        ((Des3 & (EQOS_RDES3_FD | EQOS_RDES3_LD)) != (EQOS_RDES3_FD | EQOS_RDES3_LD)))
    {
      //
      // Error, context or split frame: drop.
      //
      RxGive (Gmac, Index);
      Gmac->RxIndex = (Index + 1) % EQOS_RX_DESC_COUNT;
      continue;
    }

    FrameLength = Des3 & EQOS_RDES3_PL_MASK;
    if (FrameLength > *Length) {
      *Length = FrameLength;
      return EFI_BUFFER_TOO_SMALL;
    }

    CopyMem (Buffer, Gmac->RxBuffers + Index * EQOS_BUFFER_SIZE, FrameLength);
    *Length = FrameLength;
    RxGive (Gmac, Index);
    Gmac->RxIndex = (Index + 1) % EQOS_RX_DESC_COUNT;
    return EFI_SUCCESS;
  }
}
