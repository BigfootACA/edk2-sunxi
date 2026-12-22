/** @file
  EFI_SIMPLE_NETWORK_PROTOCOL over the DWC EQoS core.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "DwcEqos.h"

#define LINK_POLL_INTERVAL  32     // GetStatus calls between PHY polls while up

STATIC
EFI_STATUS
CheckStarted (
  IN SUNXI_GMAC  *Gmac,
  IN BOOLEAN     NeedInitialized
  )
{
  switch (Gmac->Mode.State) {
    case EfiSimpleNetworkInitialized:
      return EFI_SUCCESS;
    case EfiSimpleNetworkStarted:
      return NeedInitialized ? EFI_DEVICE_ERROR : EFI_SUCCESS;
    default:
      return EFI_NOT_STARTED;
  }
}

STATIC
EFI_STATUS
EFIAPI
SnpStart (
  IN EFI_SIMPLE_NETWORK_PROTOCOL  *This
  )
{
  SUNXI_GMAC  *Gmac;

  if (This == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Gmac = SUNXI_GMAC_FROM_SNP (This);
  if (Gmac->Mode.State != EfiSimpleNetworkStopped) {
    return EFI_ALREADY_STARTED;
  }

  Gmac->Mode.State = EfiSimpleNetworkStarted;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
SnpStop (
  IN EFI_SIMPLE_NETWORK_PROTOCOL  *This
  )
{
  SUNXI_GMAC  *Gmac;

  if (This == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Gmac = SUNXI_GMAC_FROM_SNP (This);
  if (Gmac->Mode.State == EfiSimpleNetworkStopped) {
    return EFI_NOT_STARTED;
  }

  EqosHwStop (Gmac);
  Gmac->Mode.State = EfiSimpleNetworkStopped;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
SnpInitialize (
  IN EFI_SIMPLE_NETWORK_PROTOCOL  *This,
  IN UINTN                        ExtraRxBufferSize OPTIONAL,
  IN UINTN                        ExtraTxBufferSize OPTIONAL
  )
{
  SUNXI_GMAC  *Gmac;
  EFI_STATUS  Status;

  if (This == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Gmac = SUNXI_GMAC_FROM_SNP (This);
  if (Gmac->Mode.State == EfiSimpleNetworkStopped) {
    return EFI_NOT_STARTED;
  }

  if (Gmac->Mode.State == EfiSimpleNetworkInitialized) {
    return EFI_SUCCESS;
  }

  Status = EqosHwInit (Gmac);
  if (EFI_ERROR (Status)) {
    return EFI_DEVICE_ERROR;
  }

  Gmac->Mode.MediaPresent = (Gmac->Speed != 0);
  Gmac->Mode.State        = EfiSimpleNetworkInitialized;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
SnpReset (
  IN EFI_SIMPLE_NETWORK_PROTOCOL  *This,
  IN BOOLEAN                      ExtendedVerification
  )
{
  SUNXI_GMAC  *Gmac;
  EFI_STATUS  Status;

  if (This == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Gmac   = SUNXI_GMAC_FROM_SNP (This);
  Status = CheckStarted (Gmac, TRUE);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  EqosHwStop (Gmac);
  return EFI_ERROR (EqosHwInit (Gmac)) ? EFI_DEVICE_ERROR : EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
SnpShutdown (
  IN EFI_SIMPLE_NETWORK_PROTOCOL  *This
  )
{
  SUNXI_GMAC  *Gmac;
  EFI_STATUS  Status;

  if (This == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Gmac   = SUNXI_GMAC_FROM_SNP (This);
  Status = CheckStarted (Gmac, TRUE);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  EqosHwStop (Gmac);
  Gmac->Mode.State = EfiSimpleNetworkStarted;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
SnpReceiveFilters (
  IN EFI_SIMPLE_NETWORK_PROTOCOL  *This,
  IN UINT32                       Enable,
  IN UINT32                       Disable,
  IN BOOLEAN                      ResetMCastFilter,
  IN UINTN                        MCastFilterCnt OPTIONAL,
  IN EFI_MAC_ADDRESS              *MCastFilter OPTIONAL
  )
{
  SUNXI_GMAC  *Gmac;
  EFI_STATUS  Status;
  UINT32      Filter;

  if (This == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Gmac   = SUNXI_GMAC_FROM_SNP (This);
  Status = CheckStarted (Gmac, TRUE);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if ((((Enable | Disable) & ~Gmac->Mode.ReceiveFilterMask) != 0) ||
      (!ResetMCastFilter && (MCastFilterCnt > Gmac->Mode.MaxMCastFilterCount)) ||
      (!ResetMCastFilter && (MCastFilterCnt != 0) && (MCastFilter == NULL)))
  {
    return EFI_INVALID_PARAMETER;
  }

  Filter = (Gmac->Mode.ReceiveFilterSetting | Enable) & ~Disable;
  if (ResetMCastFilter) {
    Gmac->Mode.MCastFilterCount = 0;
  } else if (MCastFilterCnt != 0) {
    Gmac->Mode.MCastFilterCount = (UINT32)MCastFilterCnt;
    CopyMem (Gmac->Mode.MCastFilter, MCastFilter, MCastFilterCnt * sizeof (EFI_MAC_ADDRESS));
  }

  //
  // No hash filter programmed: any multicast list passes all multicast.
  //
  if (Gmac->Mode.MCastFilterCount != 0) {
    Filter |= EFI_SIMPLE_NETWORK_RECEIVE_MULTICAST;
  }

  Gmac->Mode.ReceiveFilterSetting = Filter;
  EqosSetFilter (Gmac, Filter);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
SnpStationAddress (
  IN EFI_SIMPLE_NETWORK_PROTOCOL  *This,
  IN BOOLEAN                      Reset,
  IN EFI_MAC_ADDRESS              *New OPTIONAL
  )
{
  SUNXI_GMAC  *Gmac;
  EFI_STATUS  Status;

  if (This == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Gmac   = SUNXI_GMAC_FROM_SNP (This);
  Status = CheckStarted (Gmac, TRUE);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (Reset) {
    CopyMem (&Gmac->Mode.CurrentAddress, &Gmac->Mode.PermanentAddress, sizeof (EFI_MAC_ADDRESS));
  } else {
    if ((New == NULL) || ((New->Addr[0] & 1) != 0)) {
      return EFI_INVALID_PARAMETER;
    }

    CopyMem (&Gmac->Mode.CurrentAddress, New, sizeof (EFI_MAC_ADDRESS));
  }

  EqosSetMacAddress (Gmac, &Gmac->Mode.CurrentAddress);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
SnpStatistics (
  IN EFI_SIMPLE_NETWORK_PROTOCOL  *This,
  IN BOOLEAN                      Reset,
  IN OUT UINTN                    *StatisticsSize OPTIONAL,
  OUT EFI_NETWORK_STATISTICS      *StatisticsTable OPTIONAL
  )
{
  return EFI_UNSUPPORTED;
}

STATIC
EFI_STATUS
EFIAPI
SnpMCastIpToMac (
  IN EFI_SIMPLE_NETWORK_PROTOCOL  *This,
  IN BOOLEAN                      IPv6,
  IN EFI_IP_ADDRESS               *IP,
  OUT EFI_MAC_ADDRESS             *MAC
  )
{
  if ((This == NULL) || (IP == NULL) || (MAC == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (MAC, sizeof (*MAC));
  if (IPv6) {
    MAC->Addr[0] = 0x33;
    MAC->Addr[1] = 0x33;
    CopyMem (&MAC->Addr[2], &IP->v6.Addr[12], 4);
  } else {
    if ((IP->v4.Addr[0] & 0xF0) != 0xE0) {
      return EFI_INVALID_PARAMETER;
    }

    MAC->Addr[0] = 0x01;
    MAC->Addr[1] = 0x00;
    MAC->Addr[2] = 0x5E;
    MAC->Addr[3] = IP->v4.Addr[1] & 0x7F;
    MAC->Addr[4] = IP->v4.Addr[2];
    MAC->Addr[5] = IP->v4.Addr[3];
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
SnpNvData (
  IN EFI_SIMPLE_NETWORK_PROTOCOL  *This,
  IN BOOLEAN                      ReadWrite,
  IN UINTN                        Offset,
  IN UINTN                        BufferSize,
  IN OUT VOID                     *Buffer
  )
{
  return EFI_UNSUPPORTED;
}

STATIC
EFI_STATUS
EFIAPI
SnpGetStatus (
  IN EFI_SIMPLE_NETWORK_PROTOCOL  *This,
  OUT UINT32                      *InterruptStatus OPTIONAL,
  OUT VOID                        **TxBuf OPTIONAL
  )
{
  SUNXI_GMAC  *Gmac;
  EFI_STATUS  Status;
  UINT32      DmaStatus;

  if (This == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Gmac   = SUNXI_GMAC_FROM_SNP (This);
  Status = CheckStarted (Gmac, TRUE);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if ((Gmac->Speed == 0) || (++Gmac->LinkPollCount >= LINK_POLL_INTERVAL)) {
    Gmac->LinkPollCount     = 0;
    Gmac->Mode.MediaPresent = EqosUpdateLink (Gmac);
  }

  if (InterruptStatus != NULL) {
    DmaStatus = MmioRead32 (Gmac->Base + EQOS_DMA_CH0_STATUS);
    MmioWrite32 (Gmac->Base + EQOS_DMA_CH0_STATUS, DmaStatus);
    *InterruptStatus = 0;
    if ((DmaStatus & EQOS_DMA_CH_STATUS_RI) != 0) {
      *InterruptStatus |= EFI_SIMPLE_NETWORK_RECEIVE_INTERRUPT;
    }

    if ((DmaStatus & EQOS_DMA_CH_STATUS_TI) != 0) {
      *InterruptStatus |= EFI_SIMPLE_NETWORK_TRANSMIT_INTERRUPT;
    }
  }

  if (TxBuf != NULL) {
    *TxBuf = EqosReclaimTx (Gmac);
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
SnpTransmit (
  IN EFI_SIMPLE_NETWORK_PROTOCOL  *This,
  IN UINTN                        HeaderSize,
  IN UINTN                        BufferSize,
  IN VOID                         *Buffer,
  IN EFI_MAC_ADDRESS              *SrcAddr OPTIONAL,
  IN EFI_MAC_ADDRESS              *DestAddr OPTIONAL,
  IN UINT16                       *Protocol OPTIONAL
  )
{
  SUNXI_GMAC  *Gmac;
  EFI_STATUS  Status;
  UINT8       *Frame;

  if ((This == NULL) || (Buffer == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  Gmac   = SUNXI_GMAC_FROM_SNP (This);
  Status = CheckStarted (Gmac, TRUE);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (HeaderSize != 0) {
    if ((HeaderSize != Gmac->Mode.MediaHeaderSize) || (DestAddr == NULL) || (Protocol == NULL) ||
        (BufferSize < HeaderSize))
    {
      return EFI_INVALID_PARAMETER;
    }

    Frame = Buffer;
    CopyMem (&Frame[0], DestAddr, NET_ETHER_ADDR_LEN);
    CopyMem (&Frame[6], (SrcAddr != NULL) ? SrcAddr : &Gmac->Mode.CurrentAddress, NET_ETHER_ADDR_LEN);
    Frame[12] = (UINT8)(*Protocol >> 8);
    Frame[13] = (UINT8)*Protocol;
  }

  if (BufferSize < Gmac->Mode.MediaHeaderSize) {
    return EFI_BUFFER_TOO_SMALL;
  }

  if (!Gmac->Mode.MediaPresent) {
    return EFI_NOT_READY;
  }

  return EqosTransmit (Gmac, Buffer, BufferSize, Buffer);
}

STATIC
EFI_STATUS
EFIAPI
SnpReceive (
  IN EFI_SIMPLE_NETWORK_PROTOCOL  *This,
  OUT UINTN                       *HeaderSize OPTIONAL,
  IN OUT UINTN                    *BufferSize,
  OUT VOID                        *Buffer,
  OUT EFI_MAC_ADDRESS             *SrcAddr OPTIONAL,
  OUT EFI_MAC_ADDRESS             *DestAddr OPTIONAL,
  OUT UINT16                      *Protocol OPTIONAL
  )
{
  SUNXI_GMAC  *Gmac;
  EFI_STATUS  Status;
  UINT8       *Frame;

  if ((This == NULL) || (BufferSize == NULL) || (Buffer == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  Gmac   = SUNXI_GMAC_FROM_SNP (This);
  Status = CheckStarted (Gmac, TRUE);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = EqosReceive (Gmac, Buffer, BufferSize);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Frame = Buffer;
  if (HeaderSize != NULL) {
    *HeaderSize = Gmac->Mode.MediaHeaderSize;
  }

  if (DestAddr != NULL) {
    ZeroMem (DestAddr, sizeof (*DestAddr));
    CopyMem (DestAddr, &Frame[0], NET_ETHER_ADDR_LEN);
  }

  if (SrcAddr != NULL) {
    ZeroMem (SrcAddr, sizeof (*SrcAddr));
    CopyMem (SrcAddr, &Frame[6], NET_ETHER_ADDR_LEN);
  }

  if (Protocol != NULL) {
    *Protocol = (UINT16)((Frame[12] << 8) | Frame[13]);
  }

  return EFI_SUCCESS;
}

VOID
SunxiGmacInitSnp (
  IN SUNXI_GMAC  *Gmac
  )
{
  EFI_SIMPLE_NETWORK_MODE  *Mode;

  Mode                        = &Gmac->Mode;
  Mode->State                 = EfiSimpleNetworkStopped;
  Mode->HwAddressSize         = NET_ETHER_ADDR_LEN;
  Mode->MediaHeaderSize       = 14;
  Mode->MaxPacketSize         = 1500;
  Mode->NvRamSize             = 0;
  Mode->NvRamAccessSize       = 0;
  Mode->ReceiveFilterMask     = EFI_SIMPLE_NETWORK_RECEIVE_UNICAST |
                                EFI_SIMPLE_NETWORK_RECEIVE_MULTICAST |
                                EFI_SIMPLE_NETWORK_RECEIVE_BROADCAST |
                                EFI_SIMPLE_NETWORK_RECEIVE_PROMISCUOUS |
                                EFI_SIMPLE_NETWORK_RECEIVE_PROMISCUOUS_MULTICAST;
  Mode->ReceiveFilterSetting  = EFI_SIMPLE_NETWORK_RECEIVE_UNICAST | EFI_SIMPLE_NETWORK_RECEIVE_BROADCAST;
  Mode->MaxMCastFilterCount   = MAX_MCAST_FILTER_CNT;
  Mode->MCastFilterCount      = 0;
  Mode->IfType                = NET_IFTYPE_ETHERNET;
  Mode->MacAddressChangeable  = TRUE;
  Mode->MultipleTxSupported   = TRUE;
  Mode->MediaPresentSupported = TRUE;
  Mode->MediaPresent          = FALSE;
  CopyMem (&Mode->PermanentAddress, &Mode->CurrentAddress, sizeof (EFI_MAC_ADDRESS));
  SetMem (&Mode->BroadcastAddress, NET_ETHER_ADDR_LEN, 0xFF);

  Gmac->Snp.Revision       = EFI_SIMPLE_NETWORK_PROTOCOL_REVISION;
  Gmac->Snp.Start          = SnpStart;
  Gmac->Snp.Stop           = SnpStop;
  Gmac->Snp.Initialize     = SnpInitialize;
  Gmac->Snp.Reset          = SnpReset;
  Gmac->Snp.Shutdown       = SnpShutdown;
  Gmac->Snp.ReceiveFilters = SnpReceiveFilters;
  Gmac->Snp.StationAddress = SnpStationAddress;
  Gmac->Snp.Statistics     = SnpStatistics;
  Gmac->Snp.MCastIpToMac   = SnpMCastIpToMac;
  Gmac->Snp.NvData         = SnpNvData;
  Gmac->Snp.GetStatus      = SnpGetStatus;
  Gmac->Snp.Transmit       = SnpTransmit;
  Gmac->Snp.Receive        = SnpReceive;
  Gmac->Snp.Mode           = Mode;
}
