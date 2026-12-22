/** @file
  Interface between a SoC glue driver and the generic Inventra USB core
  (Drivers/InventraUsbDxe). The glue brings the controller up, tells the
  core whether it is the peripheral now (IsPeripheral) and gives the
  register offsets its integration moved.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef INVENTRA_USB_DEVICE_H_
#define INVENTRA_USB_DEVICE_H_

#define MUSB_DEVICE_PROTOCOL_GUID \
  { 0x9f14d253, 0xe5e5, 0x4dab, { 0x94, 0xfb, 0xa6, 0xca, 0x9e, 0xf6, 0xa1, 0xb9 } }

typedef struct _MUSB_DEVICE_PROTOCOL MUSB_DEVICE_PROTOCOL;

//
// Register offsets from BaseAddress. Common registers, then the indexed
// endpoint registers (the endpoint selected in Index), then the FIFOs.
//
typedef struct {
  UINT16    FAddr;          // 8 bit
  UINT16    Power;          // 8 bit
  UINT16    IntrTx;         // 16 bit, read clears
  UINT16    IntrRx;         // 16 bit, read clears
  UINT16    IntrTxE;        // 16 bit
  UINT16    IntrRxE;        // 16 bit
  UINT16    IntrUsb;        // 8 bit, read clears
  UINT16    IntrUsbE;       // 8 bit
  UINT16    Frame;          // 16 bit
  UINT16    Index;          // 8 bit
  UINT16    TestMode;       // 8 bit
  UINT16    DevCtl;         // 8 bit
  UINT16    TxMaxP;         // 16 bit, indexed
  UINT16    TxCsr;          // 16 bit, indexed (CSR0 for endpoint 0)
  UINT16    RxMaxP;         // 16 bit, indexed
  UINT16    RxCsr;          // 16 bit, indexed
  UINT16    RxCount;        // 16 bit, indexed (COUNT0 for endpoint 0)
  UINT16    TxFifoSz;       // 8 bit, indexed
  UINT16    RxFifoSz;       // 8 bit, indexed
  UINT16    TxFifoAdd;      // 16 bit, indexed
  UINT16    RxFifoAdd;      // 16 bit, indexed
  UINT16    Fifo0;          // FIFO of endpoint n: Fifo0 + n * FifoStride
  UINT16    FifoStride;
} MUSB_REGISTER_MAP;

//
// Integration quirks.
//
#define MUSB_QUIRK_NO_USB_DEVICE  BIT0    // not the USB_DEVICE_PROTOCOL port of the platform
#define MUSB_QUIRK_W1C_INTERRUPTS BIT1    // IntrUsb/IntrTx/IntrRx are write-1-to-clear (Allwinner), not read-clear
#define MUSB_QUIRK_SUNXI_INNER_DMA BIT2   // Allwinner "inner DMA" at BaseAddress + 0x500 (16 channels, 35-bit
                                          // addresses, word aligned): bulk transfers of whole max packets by DMA

/**
  @return TRUE when the port is in the peripheral role, its PHY routed to
          the MUSB. Polled by the core; NULL: always.
**/
typedef
BOOLEAN
(EFIAPI *MUSB_IS_PERIPHERAL)(
  IN MUSB_DEVICE_PROTOCOL  *This
  );

struct _MUSB_DEVICE_PROTOCOL {
  UINT32                     Revision;      // MUSB_DEVICE_PROTOCOL_REVISION
  EFI_PHYSICAL_ADDRESS       BaseAddress;
  CONST MUSB_REGISTER_MAP    *Registers;    // NULL: the Mentor layout
  UINT32                     FifoRamSize;   // bytes of endpoint FIFO RAM
  UINT32                     Endpoints;     // endpoints, endpoint 0 included
  UINT64                     Quirks;        // MUSB_QUIRK_*
  MUSB_IS_PERIPHERAL         IsPeripheral;  // optional (dual role)
};

#define MUSB_DEVICE_PROTOCOL_REVISION  0x00010000

extern EFI_GUID  gInventraUsbDeviceProtocolGuid;

#endif // INVENTRA_USB_DEVICE_H_
