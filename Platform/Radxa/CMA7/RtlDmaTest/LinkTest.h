// SPDX-License-Identifier: GPL-2.0-or-later
#include <Library/IoLib.h>
typedef UINT8 RT_U8;
typedef UINT16 RT_U16;
typedef UINT32 RT_U32;
typedef UINT64 RT_U64;
#define RtRead8(n,off) MmioRead8 ((UINTN)(n)->regs + (off))
#define RtWrite8(n,off,v) MmioWrite8 ((UINTN)(n)->regs + (off), (v))
#define RtWrite16(n,off,v) MmioWrite16 ((UINTN)(n)->regs + (off), (v))
#define RtWrite32(n,off,v) MmioWrite32 ((UINTN)(n)->regs + (off), (v))
#define RtClean(p,len) WriteBackInvalidateDataCacheRange ((p),(len))
#define RtInvalidate(p,len) InvalidateDataCacheRange ((p),ALIGN_VALUE ((len),64))
#define RtWait(us) gBS->Stall (us)
#define RtPhysical(p) ((UINTN)(p))
#include "../../../../../windows-sunxi/drivers/debug/sunxi_kdnet_rtl8125/rtl8125.h"

// Use the Taco lab host as the peer for one ARP probe (RFC 5227).
STATIC EFI_STATUS LinkTest (EFI_PCI_IO_PROTOCOL *Pci)
{
  EFI_PHYSICAL_ADDRESS  Address = MAX_UINT32;
  UINT64                Attr;
  RT_NIC                Nic;
  UINT32                Bar[2];
  UINT8                 Frame[1536];
  UINT8                 Query[42] = {
    255,255,255,255,255,255, 0,0,0,0,0,0, 8,6,
    0,1,8,0,6,4,0,1, 0,0,0,0,0,0, 0,0,0,0, 0,0,0,0,0,0, 192,168,0,80
  };
  UINTN                 I;
  UINT32                Size;
  EFI_STATUS            Status;
  BOOLEAN               Stopped = TRUE;

  if (EFI_ERROR (Pci->Pci.Read (Pci, EfiPciIoWidthUint32, 0x18, 2, Bar)) ||
      ((Bar[0] & ~15u) != 0x22300000) || (Bar[1] != 0)) {
    return EFI_UNSUPPORTED;
  }

  if (EFI_ERROR (Pci->Attributes (Pci, EfiPciIoAttributeOperationGet, 0, &Attr)) ||
      (Attr & EFI_PCI_IO_ATTRIBUTE_BUS_MASTER)) {
    return EFI_ACCESS_DENIED;
  }

  Status = gBS->AllocatePages (AllocateMaxAddress, EfiReservedMemoryType, RT_SIZE / 4096, &Address);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = Pci->Attributes (Pci, EfiPciIoAttributeOperationEnable,
                            EFI_PCI_IO_ATTRIBUTE_BUS_MASTER | EFI_PCI_IO_ATTRIBUTE_MEMORY, NULL);
  if (!EFI_ERROR (Status)) {
    Status = EFI_DEVICE_ERROR;
    if (RtStart (&Nic, (UINT8 *)(UINTN)(Bar[0] & ~15u), (UINT8 *)(UINTN)Address)) {
      for (I = 0; I < 6; ++I) {
        Query[6 + I] = Query[22 + I] = RtRead8 (&Nic, I);
      }

      for (I = 0; I < 6000 && !(RtRead8 (&Nic, 0x6c) & RT_LINK); ++I) {
        RtWait (1000);
      }

      Print (L"RTL link=%x ring=%lx mac=%02x:%02x:%02x:%02x:%02x:%02x\n",
             RtRead8 (&Nic, 0x6c), Address, Query[6], Query[7], Query[8], Query[9], Query[10], Query[11]);
      Status = EFI_TIMEOUT;
      for (I = 0; I < 30000; I++) {
        if ((I % 10000 == 0) && !RtSend (&Nic, Query, sizeof (Query))) {
          Print (L"TX timeout\n");
          break;
        }

        Size = RtReceive (&Nic, Frame);
        if (Size >= 42 && Frame[12] == 8 && Frame[13] == 6 && Frame[20] == 0 && Frame[21] == 2 &&
            CompareMem (Frame + 28, Query + 38, 4) == 0 && CompareMem (Frame + 32, Query + 6, 6) == 0 &&
            CompareMem (Frame, Query + 6, 6) == 0) {
          Status = EFI_SUCCESS;
          break;
        }

        RtWait (100);
      }

      Print (L"RTL tx=%u rx=%u\n", Nic.nextTx, Nic.nextRx);
    }

    Stopped = RtStop (&Nic);
  }

  if (EFI_ERROR (Pci->Attributes (Pci, EfiPciIoAttributeOperationSet, Attr, NULL)) || !Stopped) {
    Print (L"Reset required before OS boot\n");
    return EFI_DEVICE_ERROR;
  }

  gBS->FreePages (Address, RT_SIZE / 4096);
  return Status;
}
