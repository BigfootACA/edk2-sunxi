/** @file
  Check inbound DMA visibility on the idle RTL8125B on CM-A7 + Taco.
  The board uses identity PCI DMA. Deliberately bypass Map() here because
  the non-coherent DMA driver would perform cache maintenance for us.

  SPDX-License-Identifier: GPL-2.0-or-later
**/
#include <Uefi.h>
#include <Protocol/PciIo.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>

#if defined (CMA7_RTL_LINK)
#include "LinkTest.h"
#endif

#define RTL_BAR         2
#define COUNTER_LOW     0x10
#define COUNTER_HIGH    0x14
#define COUNTER_DUMP    BIT3
#define CHIP_CMD        0x37
#define CMD_ACTIVE      (BIT4 | BIT3 | BIT2)
#define CMD_RX          BIT3
#define RX_CONFIG       0x44
#define RX_ACCEPT       0x3F
#define RX_RING_LOW     0xE4
#define RX_RING_HIGH    0xE8
#define DMA_PAGES       2
#define SENTINEL        0xA5A5A5A5A5A5A5A5ULL

STATIC
EFI_STATUS
Write32 (
  IN EFI_PCI_IO_PROTOCOL  *Pci,
  IN UINTN                Offset,
  IN UINT32               Value
  )
{
  return Pci->Mem.Write (Pci, EfiPciIoWidthUint32, RTL_BAR, Offset, 1, &Value);
}

STATIC
EFI_STATUS
DumpCounters (
  IN EFI_PCI_IO_PROTOCOL  *Pci
  )
{
  EFI_PHYSICAL_ADDRESS  Address;
  EFI_STATUS            Status;
  EFI_STATUS            Restore;
  UINT64                Attributes;
  UINT64                Before;
  UINT64                After;
  volatile UINT64       *Counter;
  UINT32                Low;
  UINT32                High;
  UINT32                Request;
  UINT32                RxConfig;
  UINT32                RingHigh;
  UINT32                RingLow;
  UINT32                Check;
  UINT8                 Command;
  UINT8                 Rx;
  UINTN                 Retry;
  BOOLEAN               Pending;
  BOOLEAN               Configured;
  BOOLEAN               Unsafe;

  Status = Pci->Attributes (Pci, EfiPciIoAttributeOperationGet, 0, &Attributes);
  if (EFI_ERROR (Status) || ((Attributes & EFI_PCI_IO_ATTRIBUTE_BUS_MASTER) != 0)) {
    return EFI_ACCESS_DENIED;
  }

  Address = MAX_UINT32;
  Status  = gBS->AllocatePages (AllocateMaxAddress, EfiReservedMemoryType, DMA_PAGES, &Address);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Pending    = FALSE;
  Configured = FALSE;
  Unsafe     = FALSE;
  Status  = Pci->Attributes (Pci, EfiPciIoAttributeOperationEnable, EFI_PCI_IO_ATTRIBUTE_MEMORY, NULL);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = Pci->Mem.Read (Pci, EfiPciIoWidthUint8, RTL_BAR, CHIP_CMD, 1, &Command);
  if (EFI_ERROR (Status) || ((Command & CMD_ACTIVE) != 0)) {
    Status = EFI_NOT_READY;
    goto Done;
  }

  Status = Pci->Mem.Read (Pci, EfiPciIoWidthUint32, RTL_BAR, COUNTER_LOW, 1, &Low);
  if (EFI_ERROR (Status) || (Low != 0)) {
    Status = EFI_NOT_READY;
    goto Done;
  }

  Status = Pci->Mem.Read (Pci, EfiPciIoWidthUint32, RTL_BAR, COUNTER_HIGH, 1, &High);
  if (EFI_ERROR (Status) || (High != 0)) {
    Status = EFI_NOT_READY;
    goto Done;
  }

  Status = Pci->Mem.Read (Pci, EfiPciIoWidthUint32, RTL_BAR, RX_CONFIG, 1, &RxConfig);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = Pci->Mem.Read (Pci, EfiPciIoWidthUint32, RTL_BAR, RX_RING_HIGH, 1, &RingHigh);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = Pci->Mem.Read (Pci, EfiPciIoWidthUint32, RTL_BAR, RX_RING_LOW, 1, &RingLow);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  // Some revisions gate the tally unit on RxEnb (Linux r8169_main.c).
  // Reject every frame and leave all descriptors owned by the CPU.
  ZeroMem ((VOID *)(UINTN)(Address + EFI_PAGE_SIZE), EFI_PAGE_SIZE);
  WriteBackDataCacheRange ((VOID *)(UINTN)(Address + EFI_PAGE_SIZE), EFI_PAGE_SIZE);
  Configured = TRUE;
  Status = Write32 (Pci, RX_CONFIG, RxConfig & ~RX_ACCEPT);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = Write32 (Pci, RX_RING_HIGH, 0);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = Write32 (Pci, RX_RING_LOW, (UINT32)Address + EFI_PAGE_SIZE);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = Pci->Mem.Read (Pci, EfiPciIoWidthUint32, RTL_BAR, RX_RING_LOW, 1, &Check);
  if (EFI_ERROR (Status) || (Check != (UINT32)Address + EFI_PAGE_SIZE)) {
    Status = EFI_DEVICE_ERROR;
    goto Done;
  }

  Status = Pci->Attributes (Pci, EfiPciIoAttributeOperationEnable, EFI_PCI_IO_ATTRIBUTE_BUS_MASTER, NULL);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Rx = Command | CMD_RX;
  Status = Pci->Mem.Write (Pci, EfiPciIoWidthUint8, RTL_BAR, CHIP_CMD, 1, &Rx);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = Pci->Mem.Read (Pci, EfiPciIoWidthUint8, RTL_BAR, CHIP_CMD, 1, &Rx);
  if (EFI_ERROR (Status) || ((Rx & CMD_ACTIVE) != CMD_RX)) {
    Status = EFI_NOT_READY;
    goto Done;
  }

  Status = Write32 (Pci, COUNTER_HIGH, 0);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = Pci->Mem.Read (Pci, EfiPciIoWidthUint32, RTL_BAR, COUNTER_HIGH, 1, &High);
  if (EFI_ERROR (Status) || (High != 0)) {
    Status = EFI_DEVICE_ERROR;
    goto Done;
  }

  Status = Write32 (Pci, COUNTER_LOW, (UINT32)Address);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  // Prime a clean cache line containing the transmit packet counter.
  Counter = (volatile UINT64 *)(UINTN)Address;
  SetMem ((VOID *)Counter, EFI_PAGE_SIZE, 0xA5);
  WriteBackInvalidateDataCacheRange ((VOID *)Counter, EFI_PAGE_SIZE);
  if (*Counter != SENTINEL) {
    Status = EFI_DEVICE_ERROR;
    goto Done;
  }

  MemoryFence ();
  Request = (UINT32)Address | COUNTER_DUMP;
  Pending = TRUE;
  Status  = Pci->Mem.Write (Pci, EfiPciIoWidthUint32, RTL_BAR, COUNTER_LOW, 1, &Request);
  if (!EFI_ERROR (Status)) {
    for (Retry = 0; Retry < 10000; Retry++) {
      Status = Pci->Mem.Read (Pci, EfiPciIoWidthUint32, RTL_BAR, COUNTER_LOW, 1, &Low);
      if (EFI_ERROR (Status) || (Low == MAX_UINT32)) {
        break;
      }

      if ((Low & COUNTER_DUMP) == 0) {
        Pending = FALSE;
        break;
      }

      gBS->Stall (10);
    }
  }

  if (Pending) {
    Status = EFI_TIMEOUT;
    goto Done;
  }

  MemoryFence ();
  Before = *Counter;
  InvalidateDataCacheRange ((VOID *)Counter, EFI_PAGE_SIZE);
  After  = *Counter;
  Print (L"Tally DMA %lx: cmd=%x low=%x before=%lx after=%lx\n", Address, Rx, Low, Before, After);
  if (After == SENTINEL) {
    Print (L"No counter data. Inconclusive.\n");
  } else if (Before == SENTINEL) {
    Print (L"Stale cached data observed.\n");
  } else {
    Print (L"No stale data observed in this sample.\n");
  }

  if (After == SENTINEL) {
    Status = EFI_NO_RESPONSE;
  }

Done:
  if (Configured) {
    Rx = MAX_UINT8;
    Unsafe = EFI_ERROR (Pci->Mem.Write (Pci, EfiPciIoWidthUint8, RTL_BAR, CHIP_CMD, 1, &Command));
    Unsafe |= EFI_ERROR (Pci->Mem.Read (Pci, EfiPciIoWidthUint8, RTL_BAR, CHIP_CMD, 1, &Rx));
    Unsafe |= (Rx & CMD_ACTIVE) != 0;
    Unsafe |= EFI_ERROR (Pci->Attributes (Pci, EfiPciIoAttributeOperationDisable, EFI_PCI_IO_ATTRIBUTE_BUS_MASTER, NULL));
    if (!Unsafe && !Pending) {
      Unsafe |= EFI_ERROR (Write32 (Pci, COUNTER_LOW, 0));
      Unsafe |= EFI_ERROR (Write32 (Pci, RX_RING_HIGH, RingHigh));
      Unsafe |= EFI_ERROR (Write32 (Pci, RX_RING_LOW, RingLow));
      Unsafe |= EFI_ERROR (Write32 (Pci, RX_CONFIG, RxConfig));
    }
  }

  Restore = Pci->Attributes (Pci, EfiPciIoAttributeOperationSet, Attributes, NULL);
  if (Pending || Unsafe || EFI_ERROR (Restore)) {
    Print (L"DMA state uncertain. Keeping page reserved. Reset before booting an OS.\n");
    return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
  }

  gBS->FreePages (Address, DMA_PAGES);
  return Status;
}

EFI_STATUS
EFIAPI
RtlDmaTest (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_HANDLE           *Handles;
  UINTN                Count;
  UINTN                Index;
  EFI_STATUS           Status;
  EFI_PCI_IO_PROTOCOL  *Pci;
  UINTN                Segment;
  UINTN                Bus;
  UINTN                Device;
  UINTN                Function;
  UINT32               Header[3];

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiPciIoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (Index = 0; Index < Count; Index++) {
    Status = gBS->HandleProtocol (Handles[Index], &gEfiPciIoProtocolGuid, (VOID **)&Pci);
    if (EFI_ERROR (Status)) {
      continue;
    }

    Status = Pci->GetLocation (Pci, &Segment, &Bus, &Device, &Function);
    if (EFI_ERROR (Status) || (Segment != 0) || (Bus != 4) || (Device != 0) || (Function != 0)) {
      continue;
    }

    Status = Pci->Pci.Read (Pci, EfiPciIoWidthUint32, 0, ARRAY_SIZE (Header), Header);
    if (!EFI_ERROR (Status) && (Header[0] == 0x812510EC) && ((UINT8)Header[2] == 5)) {
      break;
    }
  }

  gBS->FreePool (Handles);
  Status = (Index < Count) ? DumpCounters (Pci) : EFI_NOT_FOUND;
  Print (L"RTL8125B 04:00.0 tally test: %r\n", Status);
#if defined (CMA7_RTL_LINK)
  if (!EFI_ERROR (Status)) {
    Status = LinkTest (Pci);
    Print (L"RTL8125B ARP: %r\n", Status);
  }
#endif
  return Status;
}
