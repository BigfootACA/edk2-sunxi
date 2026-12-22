/** @file
  Synopsys DesignWare Ethernet QoS (DWC_ether_qos 4.x/5.x, "GMAC4") as used
  by the Allwinner sun60i GMAC ("allwinner,sunxi-gmac-210", "snps,dwmac-5.20"):
  registers, descriptors and the driver context.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef DWC_EQOS_H_
#define DWC_EQOS_H_

#include <Uefi.h>
#include <Protocol/DevicePath.h>
#include <Protocol/SimpleNetwork.h>

//
// MAC
//
#define EQOS_MAC_CONFIGURATION       0x0000
#define   EQOS_MAC_CONF_RE             BIT0
#define   EQOS_MAC_CONF_TE             BIT1
#define   EQOS_MAC_CONF_DM             BIT13
#define   EQOS_MAC_CONF_FES            BIT14
#define   EQOS_MAC_CONF_PS             BIT15
#define   EQOS_MAC_CONF_JE             BIT16
#define   EQOS_MAC_CONF_ACS            BIT20
#define   EQOS_MAC_CONF_CST            BIT21
#define EQOS_MAC_PACKET_FILTER       0x0008
#define   EQOS_MAC_PF_PR               BIT0
#define   EQOS_MAC_PF_PM               BIT4
#define   EQOS_MAC_PF_DBF              BIT5
#define EQOS_MAC_Q0_TX_FLOW_CTRL     0x0070
#define EQOS_MAC_RX_FLOW_CTRL        0x0090
#define EQOS_MAC_RXQ_CTRL0           0x00A0
#define   EQOS_MAC_RXQ0EN_MASK         0x3
#define   EQOS_MAC_RXQ0EN_DCB          0x2
#define EQOS_MAC_INTERRUPT_ENABLE    0x00B4
#define EQOS_MAC_VERSION             0x0110
#define EQOS_MAC_HW_FEATURE0         0x011C
#define EQOS_MAC_HW_FEATURE1         0x0120
#define EQOS_MAC_MDIO_ADDRESS        0x0200
#define   EQOS_MDIO_GB                 BIT0
#define   EQOS_MDIO_GOC_WRITE          (1U << 2)
#define   EQOS_MDIO_GOC_READ           (3U << 2)
#define   EQOS_MDIO_CR(x)              (((x) & 0xF) << 8)
#define   EQOS_MDIO_RDA(x)             (((x) & 0x1F) << 16)
#define   EQOS_MDIO_PA(x)              (((x) & 0x1F) << 21)
#define EQOS_MAC_MDIO_DATA           0x0204
#define EQOS_MAC_ADDRESS0_HIGH       0x0300
#define   EQOS_MAC_ADDR_AE             BIT31
#define EQOS_MAC_ADDRESS0_LOW        0x0304

//
// MTL, queue 0
//
#define EQOS_MTL_TXQ0_OPERATION_MODE  0x0D00
#define   EQOS_MTL_TXQ_FTQ              BIT0
#define   EQOS_MTL_TXQ_TSF              BIT1
#define   EQOS_MTL_TXQ_TXQEN            (2U << 2)
#define   EQOS_MTL_TXQ_TQS_SHIFT        16
#define EQOS_MTL_RXQ0_OPERATION_MODE  0x0D30
#define   EQOS_MTL_RXQ_FUP              BIT3
#define   EQOS_MTL_RXQ_FEP              BIT4
#define   EQOS_MTL_RXQ_RSF              BIT5
#define   EQOS_MTL_RXQ_RQS_SHIFT        20

//
// DMA, channel 0
//
#define EQOS_DMA_MODE                 0x1000
#define   EQOS_DMA_MODE_SWR             BIT0
#define EQOS_DMA_SYSBUS_MODE          0x1004
#define   EQOS_DMA_SYSBUS_FB            BIT0
#define   EQOS_DMA_SYSBUS_BLEN16        BIT3
#define   EQOS_DMA_SYSBUS_BLEN8         BIT2
#define   EQOS_DMA_SYSBUS_BLEN4         BIT1
#define   EQOS_DMA_SYSBUS_AAL           BIT12
#define   EQOS_DMA_SYSBUS_RD_OSR(x)     (((x) & 0xF) << 16)
#define   EQOS_DMA_SYSBUS_WR_OSR(x)     (((x) & 0xF) << 24)
#define EQOS_DMA_CH0_CONTROL          0x1100
#define   EQOS_DMA_CH_PBLX8             BIT16
#define EQOS_DMA_CH0_TX_CONTROL       0x1104
#define   EQOS_DMA_CH_TX_ST             BIT0
#define   EQOS_DMA_CH_TX_OSF            BIT4
#define   EQOS_DMA_CH_PBL(x)            (((x) & 0x3F) << 16)
#define EQOS_DMA_CH0_RX_CONTROL       0x1108
#define   EQOS_DMA_CH_RX_SR             BIT0
#define   EQOS_DMA_CH_RX_RBSZ(x)        (((x) & 0x3FFF) << 1)
#define EQOS_DMA_CH0_TXDESC_LIST_HI   0x1110
#define EQOS_DMA_CH0_TXDESC_LIST_LO   0x1114
#define EQOS_DMA_CH0_RXDESC_LIST_HI   0x1118
#define EQOS_DMA_CH0_RXDESC_LIST_LO   0x111C
#define EQOS_DMA_CH0_TXDESC_TAIL      0x1120
#define EQOS_DMA_CH0_RXDESC_TAIL      0x1128
#define EQOS_DMA_CH0_TXDESC_RING_LEN  0x112C
#define EQOS_DMA_CH0_RXDESC_RING_LEN  0x1130
#define EQOS_DMA_CH0_INTERRUPT_ENABLE 0x1134
#define EQOS_DMA_CH0_STATUS           0x1160
#define   EQOS_DMA_CH_STATUS_TI         BIT0
#define   EQOS_DMA_CH_STATUS_RI         BIT6
#define EQOS_DMA_CH0_CUR_TX_DESC      0x1144
#define EQOS_DMA_CH0_CUR_RX_DESC      0x114C
#define EQOS_DMA_DEBUG_STATUS0        0x100C

//
// Descriptors (normal, 16 bytes)
//
typedef struct {
  UINT32    Des0;
  UINT32    Des1;
  UINT32    Des2;
  UINT32    Des3;
} EQOS_DESC;

#define EQOS_TDES2_IOC         BIT31
#define EQOS_TDES3_OWN         BIT31
#define EQOS_TDES3_FD          BIT29
#define EQOS_TDES3_LD          BIT28
#define EQOS_TDES3_ES          BIT15

#define EQOS_RDES3_OWN         BIT31
#define EQOS_RDES3_IOC         BIT30
#define EQOS_RDES3_BUF1V       BIT24
#define EQOS_RDES3_CTXT        BIT30
#define EQOS_RDES3_FD          BIT29
#define EQOS_RDES3_LD          BIT28
#define EQOS_RDES3_ES          BIT15
#define EQOS_RDES3_PL_MASK     0x7FFF

#define EQOS_TX_DESC_COUNT     32
#define EQOS_RX_DESC_COUNT     64
#define EQOS_BUFFER_SIZE       2048      // per descriptor, one frame each
#define EQOS_MAX_FRAME         1536

//
// MII (clause 22)
//
#define MII_BMCR               0x00
#define   MII_BMCR_RESET         BIT15
#define   MII_BMCR_ANENABLE      BIT12
#define   MII_BMCR_ANRESTART     BIT9
#define MII_BMSR               0x01
#define   MII_BMSR_LINK          BIT2
#define   MII_BMSR_ANCOMPLETE    BIT5
#define MII_PHYID1             0x02
#define MII_PHYID2             0x03
#define MII_ANAR               0x04
#define   MII_ANAR_SELECTOR      0x0001
#define   MII_ANAR_10            BIT5
#define   MII_ANAR_10FD          BIT6
#define   MII_ANAR_100           BIT7
#define   MII_ANAR_100FD         BIT8
#define   MII_ANAR_PAUSE         BIT10
#define   MII_ANAR_ASM_PAUSE     BIT11
#define MII_ANLPAR             0x05
#define MII_GTCR               0x09
#define   MII_GTCR_1000FD        BIT9
#define   MII_GTCR_1000HD        BIT8
#define MII_GTSR               0x0A
#define   MII_GTSR_LP_1000FD     BIT11
#define   MII_GTSR_LP_1000HD     BIT10

#ifndef NET_ETHER_ADDR_LEN
#define NET_ETHER_ADDR_LEN     6
#endif
#ifndef NET_IFTYPE_ETHERNET
#define NET_IFTYPE_ETHERNET    0x01
#endif

#define SUNXI_GMAC_SIGNATURE   SIGNATURE_32 ('S', 'G', 'M', 'C')

#pragma pack(1)
typedef struct {
  MAC_ADDR_DEVICE_PATH        Mac;
  EFI_DEVICE_PATH_PROTOCOL    End;
} SUNXI_GMAC_DEVICE_PATH;
#pragma pack()

typedef struct {
  UINT32                         Signature;
  EFI_HANDLE                     Handle;
  EFI_SIMPLE_NETWORK_PROTOCOL    Snp;
  EFI_SIMPLE_NETWORK_MODE        Mode;
  SUNXI_GMAC_DEVICE_PATH         DevicePath;
  EFI_EVENT                      ExitBootServicesEvent;

  CHAR8                          Path[64];
  UINTN                          Base;        // DWC EQoS
  UINTN                          Glue;        // Allwinner wrapper (syscon, delay chains)
  UINT32                         PhyAddr;
  UINT32                         PhyId;
  UINT32                         CsrClockRange;

  BOOLEAN                        HwUp;        // rings set up, DMA running
  UINT32                         Speed;       // 10 / 100 / 1000, 0 = no link
  BOOLEAN                        FullDuplex;
  UINT32                         LinkPollCount;

  //
  // Rings and their buffers: one allocation below 4 GiB, non-cacheable.
  //
  EFI_PHYSICAL_ADDRESS           DmaBase;
  UINTN                          DmaPages;
  EQOS_DESC                      *TxRing;
  EQOS_DESC                      *RxRing;
  UINT8                          *TxBuffers;
  UINT8                          *RxBuffers;
  UINT32                         TxHead;       // next descriptor to fill
  UINT32                         TxTail;       // oldest descriptor not reclaimed
  UINT32                         RxIndex;      // next descriptor to look at
  VOID                           *TxCallerBuffer[EQOS_TX_DESC_COUNT];
} SUNXI_GMAC;

#define SUNXI_GMAC_FROM_SNP(a)  CR (a, SUNXI_GMAC, Snp, SUNXI_GMAC_SIGNATURE)

//
// DwcEqos.c
//
EFI_STATUS
EqosAllocateRings (
  IN SUNXI_GMAC  *Gmac
  );

EFI_STATUS
EqosHwInit (
  IN SUNXI_GMAC  *Gmac
  );

VOID
EqosHwStop (
  IN SUNXI_GMAC  *Gmac
  );

VOID
EqosSetMacAddress (
  IN SUNXI_GMAC             *Gmac,
  IN CONST EFI_MAC_ADDRESS  *Mac
  );

VOID
EqosSetFilter (
  IN SUNXI_GMAC  *Gmac,
  IN UINT32      ReceiveFilter
  );

BOOLEAN
EqosUpdateLink (
  IN SUNXI_GMAC  *Gmac
  );

EFI_STATUS
EqosTransmit (
  IN SUNXI_GMAC  *Gmac,
  IN VOID        *Frame,
  IN UINTN       Length,
  IN VOID        *CallerBuffer
  );

VOID *
EqosReclaimTx (
  IN SUNXI_GMAC  *Gmac
  );

EFI_STATUS
EqosReceive (
  IN     SUNXI_GMAC  *Gmac,
  OUT    VOID        *Buffer,
  IN OUT UINTN       *Length
  );

EFI_STATUS
EqosPhyInit (
  IN SUNXI_GMAC  *Gmac
  );

//
// SunxiGmacSnp.c
//
VOID
SunxiGmacInitSnp (
  IN SUNXI_GMAC  *Gmac
  );

#endif
