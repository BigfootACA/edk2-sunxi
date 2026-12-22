/** @file
  "USB Storage Device": expose a whole medium to a USB host through
  USB_STORAGE_DEVICE_PROTOCOL, with HII forms (choose, then serve until
  Stop / Esc). While serving, the driver is polled from a TPL_CALLBACK
  timer in bursts of up to POLL_BUDGET_NS. Nothing is saved.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <PiDxe.h>
#include <Guid/MdeModuleHii.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DevicePathLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/HiiLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Protocol/FirmwareVolume2.h>
#include <Protocol/FormBrowser2.h>
#include <Protocol/HiiConfigAccess.h>
#include <Protocol/ScsiPassThruExt.h>
#include <Protocol/ShellParameters.h>
#include <Protocol/UsbFunctionIo.h>
#include <Protocol/UsbStorageDevice.h>

#include "UsbStorageDeviceAppHii.h"

#define MAX_ITEMS        16
#define DT_MAX_DEPTH     16
#define TEXT_MAX         160
#define POLL_PERIOD      10000                    // 1 ms (100 ns units): gap between bursts
#define POLL_IDLE_NS     300000ULL                // a burst ends after 300 us without progress
#define POLL_BUDGET_NS   100000000ULL             // or after 100 ms
//
// Event group the serving form refreshes on (EFI_IFR_REFRESH_ID): signalled
// when the state shown changes, not periodically (each refresh redraws the
// whole form, slow on a serial console).
//
#define USB_STORAGE_APP_STATUS_GUID \
  { 0x3b4f5a2e, 0x8d61, 0x4c0f, { 0x9a, 0x57, 0x2e, 0x61, 0xc4, 0x0b, 0x7d, 0x93 } }

typedef struct {
  EFI_HANDLE    Handle;
  VOID          *Protocol;
  CHAR16        *Path;
  CHAR16        *Short;                         // for the lists
  UINTN         Parent;                         // media: index in mScsi of the device it is a LUN of, MAX_UINTN if none
  UINT64        Lun;                            // its LUN there
  UINTN         Units;                          // SCSI devices: logical units, well-known ones too
} ITEM;

#pragma pack (1)
typedef struct {
  VENDOR_DEVICE_PATH          Vendor;
  EFI_DEVICE_PATH_PROTOCOL    End;
} HII_VENDOR_DEVICE_PATH;

typedef struct {
  EFI_IFR_ACTION     Action;
  EFI_IFR_REFRESH_ID    Refresh;
  EFI_IFR_END        End;
} REFRESHED_ACTION;
#pragma pack ()

extern UINT8  UsbStorageDeviceAppVfrBin[];

STATIC EFI_GUID  mFormSetGuid = USB_STORAGE_APP_FORMSET_GUID;

STATIC HII_VENDOR_DEVICE_PATH  mHiiPath = {
  {
    { HARDWARE_DEVICE_PATH, HW_VENDOR_DP, { sizeof (VENDOR_DEVICE_PATH), 0 }
    },
    USB_STORAGE_APP_FORMSET_GUID
  },
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { sizeof (EFI_DEVICE_PATH_PROTOCOL), 0 }
  }
};

STATIC USB_STORAGE_DEVICE_PROTOCOL     *mStorage;
STATIC ITEM                            mControllers[MAX_ITEMS];
STATIC UINTN                           mControllerCount;
STATIC ITEM                            mTargets[MAX_ITEMS];
STATIC UINTN                           mTargetCount;
STATIC ITEM                            mScsi[MAX_ITEMS];   // EFI_EXT_SCSI_PASS_THRU_PROTOCOL controllers (UFS)
STATIC UINTN                           mScsiCount;
STATIC EFI_HII_HANDLE                  mHiiHandle;
STATIC EFI_HANDLE                      mDriverHandle;
STATIC EFI_HII_CONFIG_ACCESS_PROTOCOL  mConfigAccess;

//
// Question values.
//
STATIC UINT8    mController;
STATIC BOOLEAN  mSelected[MAX_ITEMS] = { TRUE };   // per mTargets
STATIC BOOLEAN  mWhole[MAX_ITEMS];                 // per mScsi
STATIC BOOLEAN  mReadOnly;
STATIC BOOLEAN  mUas = TRUE;
STATIC BOOLEAN  mPassThru;

//
// Serving.
//
STATIC BOOLEAN                    mServing;
STATIC EFI_EVENT                  mPollEvent;
STATIC USB_STORAGE_DEVICE_STATUS  mStatus;
STATIC UINT32                     mFlags;
STATIC CHAR16                     mSerial[13];
STATIC USB_STORAGE_DEVICE_MEDIUM  mMedia[MAX_ITEMS];
STATIC UINTN                      mMediumCount;
STATIC EFI_STRING_ID              mMediumStrings[MAX_ITEMS];
STATIC EFI_STRING_ID              mServeStrings[3];  // controller, settings, state
STATIC EFI_GUID                   mStatusGuid = USB_STORAGE_APP_STATUS_GUID;
STATIC EFI_EVENT                  mStatusEvent;      // in the mStatusGuid group
STATIC UINT32                     mShownState;       // StateKey of what the form shows

/**
  @return The user interface name of firmware file FileGuid (a driver's
          BASE_NAME), NULL if none. Caller frees.
**/
STATIC
CHAR16 *
DriverName (
  IN EFI_GUID  *FileGuid
  )
{
  EFI_HANDLE                     *Handles;
  UINTN                          Count;
  UINTN                          Index;
  EFI_FIRMWARE_VOLUME2_PROTOCOL  *Fv;
  VOID                           *Name;
  UINTN                          Size;
  UINT32                         Authentication;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gEfiFirmwareVolume2ProtocolGuid, NULL, &Count, &Handles))) {
    return NULL;
  }

  Name = NULL;
  for (Index = 0; (Index < Count) && (Name == NULL); Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiFirmwareVolume2ProtocolGuid, (VOID **)&Fv))) {
      continue;
    }

    Size = 0;
    if (EFI_ERROR (Fv->ReadSection (Fv, FileGuid, EFI_SECTION_USER_INTERFACE, 0, &Name, &Size, &Authentication))) {
      Name = NULL;
    }
  }

  FreePool (Handles);
  return Name;
}

STATIC
UINT64
DtReadCells (
  IN CONST UINT32  *Cells,
  IN INT32         Count
  )
{
  UINT64  Value;

  Value = 0;
  while (Count-- > 0) {
    Value = LShiftU64 (Value, 32) | Fdt32ToCpu (*Cells++);
  }

  return Value;
}

/**
  Translate the first "reg" address of Ancestors[Depth] to a CPU address
  through the "ranges" of Ancestors[Depth - 1] ... Ancestors[1].

  @return FALSE if the node has no "reg", or an ancestor bus has no
          "ranges" (no CPU address), or no range covers the address.
**/
STATIC
BOOLEAN
DtTranslateReg (
  IN  CONST VOID   *Fdt,
  IN  CONST INT32  *Ancestors,
  IN  INT32        Depth,
  OUT UINT64       *Address
  )
{
  CONST UINT32  *Prop;
  INT32         Len;
  INT32         Ac;
  INT32         Sc;
  INT32         ParentAc;
  INT32         Stride;
  INT32         Level;
  INT32         Entry;
  UINT64        ChildBase;
  UINT64        Size;
  BOOLEAN       Found;

  Prop = FdtGetProp (Fdt, Ancestors[Depth], "reg", &Len);
  Ac   = FdtAddressCells (Fdt, Ancestors[Depth - 1]);
  if ((Prop == NULL) || (Ac < 1) || (Ac > 2) || (Len < Ac * (INT32)sizeof (UINT32))) {
    return FALSE;
  }

  *Address = DtReadCells (Prop, Ac);
  for (Level = Depth - 1; Level >= 1; Level--) {
    Prop = FdtGetProp (Fdt, Ancestors[Level], "ranges", &Len);
    if (Prop == NULL) {
      return FALSE;
    }

    if (Len == 0) {
      continue;                         // identity mapping
    }

    Ac       = FdtAddressCells (Fdt, Ancestors[Level]);
    Sc       = FdtSizeCells (Fdt, Ancestors[Level]);
    ParentAc = FdtAddressCells (Fdt, Ancestors[Level - 1]);
    if ((Ac < 1) || (Ac > 2) || (Sc < 0) || (Sc > 2) || (ParentAc < 1) || (ParentAc > 2)) {
      return FALSE;
    }

    Stride = Ac + ParentAc + Sc;
    Found  = FALSE;
    for (Entry = 0; (Entry + Stride) * (INT32)sizeof (UINT32) <= Len; Entry += Stride) {
      ChildBase = DtReadCells (Prop + Entry, Ac);
      Size      = DtReadCells (Prop + Entry + Ac + ParentAc, Sc);
      if ((*Address >= ChildBase) && (*Address - ChildBase < Size)) {
        *Address = DtReadCells (Prop + Entry + Ac, ParentAc) + (*Address - ChildBase);
        Found    = TRUE;
        break;
      }
    }

    if (!Found) {
      return FALSE;
    }
  }

  return TRUE;
}

/**
  @return The name of the available device tree node whose first "reg"
          range starts at Base (e.g. "xhci2-controller@6a00000"), NULL if
          none.
**/
STATIC
CONST CHAR8 *
DtNodeName (
  IN UINT64  Base
  )
{
  CONST VOID  *Fdt;
  INT32       Node;
  INT32       Depth;
  UINT64      RegBase;
  INT32       Ancestors[DT_MAX_DEPTH];

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    return NULL;
  }

  //
  // One pass in document order. The ancestors of the current node are kept
  // on a stack, so that "reg" is translated without FdtParentOffset() (a
  // scan from the root per call); subtrees under a bus without "ranges"
  // (I2C, SPI, ...) have no CPU addresses and are skipped quietly.
  //
  Ancestors[0] = 0;
  Depth        = 0;
  for (Node = FdtNextNode (Fdt, 0, &Depth); Node >= 0; Node = FdtNextNode (Fdt, Node, &Depth)) {
    if ((Depth < 1) || (Depth >= DT_MAX_DEPTH)) {
      continue;
    }

    Ancestors[Depth] = Node;
    if (DtTranslateReg (Fdt, Ancestors, Depth, &RegBase) && (RegBase == Base) &&
        FdtHelperIsAvailable (Fdt, Node))
    {
      return FdtGetName ((VOID *)Fdt, Node, NULL);
    }
  }

  return NULL;
}

/**
  @return The last node of DevicePath as text; for a VenHw node carrying a
          64-bit MMIO base (controller paths), the driver (the vendor GUID
          is its file) and device tree node, e.g. "DwUsb3Dxe:
          xhci2-controller@6a00000"; NULL if none. Caller frees.
**/
STATIC
CHAR16 *
ShortName (
  IN EFI_DEVICE_PATH  *DevicePath OPTIONAL
  )
{
  EFI_DEVICE_PATH  *Node;
  EFI_DEVICE_PATH  *Last;
  UINT64           Base;
  CHAR16           *Driver;
  CONST CHAR8      *DtName;
  CHAR16           *Text;

  if (DevicePath == NULL) {
    return NULL;
  }

  Last = NULL;
  for (Node = DevicePath; !IsDevicePathEnd (Node); Node = NextDevicePathNode (Node)) {
    Last = Node;
  }

  if (Last == NULL) {
    return NULL;
  }

  //
  // VenHw (driver file GUID, base): controller drivers' own paths;
  // VenHw (device type GUID, base, resource type): non-discoverable
  // devices (UFS), no driver name then.
  //
  if ((DevicePathType (Last) == HARDWARE_DEVICE_PATH) && (DevicePathSubType (Last) == HW_VENDOR_DP) &&
      (DevicePathNodeLength (Last) >= sizeof (VENDOR_DEVICE_PATH) + sizeof (UINT64)) &&
      (DevicePathNodeLength (Last) <= sizeof (VENDOR_DEVICE_PATH) + sizeof (UINT64) + 1))
  {
    Base   = ReadUnaligned64 ((UINT64 *)((VENDOR_DEVICE_PATH *)Last + 1));
    Driver = DriverName (&((VENDOR_DEVICE_PATH *)Last)->Guid);
    DtName = DtNodeName (Base);
    if ((DtName != NULL) && (Driver == NULL)) {
      Text = CatSPrint (NULL, L"%a", DtName);
    } else if (DtName != NULL) {
      Text = CatSPrint (NULL, L"%s: %a", Driver, DtName);
    } else {
      Text = CatSPrint (NULL, L"%s: 0x%lx", (Driver != NULL) ? Driver : L"?", Base);
    }

    if (Driver != NULL) {
      FreePool (Driver);
    }

    return Text;
  }

  return ConvertDeviceNodeToText (Last, FALSE, FALSE);
}

/**
  Handles with Protocol (BlockIo: whole media only), with their device
  path text.
**/
STATIC
UINTN
FindItems (
  IN  EFI_GUID  *Protocol,
  OUT ITEM      *Items
  )
{
  EFI_HANDLE             *Handles;
  UINTN                  HandleCount;
  UINTN                  Index;
  UINTN                  Count;
  VOID                   *Interface;
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  EFI_DEVICE_PATH        *DevicePath;

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, Protocol, NULL, &HandleCount, &Handles))) {
    return 0;
  }

  Count = 0;
  for (Index = 0; (Index < HandleCount) && (Count < MAX_ITEMS); Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], Protocol, &Interface))) {
      continue;
    }

    if (Protocol == &gEfiBlockIoProtocolGuid) {
      BlockIo = Interface;
      if (BlockIo->Media->LogicalPartition || !BlockIo->Media->MediaPresent ||
          (BlockIo->Media->BlockSize == 0) || (BlockIo->Media->LastBlock == 0))
      {
        continue;                                // also UFS well-known LUNs (no capacity)
      }
    }

    DevicePath            = DevicePathFromHandle (Handles[Index]);
    ZeroMem (&Items[Count], sizeof (Items[Count]));
    Items[Count].Parent   = MAX_UINTN;
    Items[Count].Handle   = Handles[Index];
    Items[Count].Protocol = Interface;
    Items[Count].Path     = (DevicePath != NULL) ? ConvertDevicePathToText (DevicePath, FALSE, FALSE) : NULL;
    Items[Count].Short    = ShortName (DevicePath);
    Count++;
  }

  FreePool (Handles);
  return Count;
}

STATIC
VOID
FreeItems (
  IN ITEM   *Items,
  IN UINTN  Count
  )
{
  UINTN  Index;

  for (Index = 0; Index < Count; Index++) {
    if (Items[Index].Path != NULL) {
      FreePool (Items[Index].Path);
    }

    if (Items[Index].Short != NULL) {
      FreePool (Items[Index].Short);
    }
  }
}

/**
  The tree: which media are LUNs of which SCSI controller (the medium's
  device path is the controller's plus one node its EFI_EXT_SCSI_PASS_THRU
  maps to a target and LUN), and how many units each controller has.
**/
STATIC
VOID
LinkTree (
  VOID
  )
{
  UINTN                            Scsi;
  UINTN                            Index;
  EFI_EXT_SCSI_PASS_THRU_PROTOCOL  *PassThru;
  EFI_DEVICE_PATH                  *ControllerPath;
  EFI_DEVICE_PATH                  *MediumPath;
  UINTN                            Size;
  UINT8                            TargetBuffer[TARGET_MAX_BYTES];
  UINT8                            *Target;
  UINT64                           Lun;

  for (Scsi = 0; Scsi < mScsiCount; Scsi++) {
    PassThru = mScsi[Scsi].Protocol;
    SetMem (TargetBuffer, sizeof (TargetBuffer), 0xFF);
    Target = TargetBuffer;
    Lun    = 0;
    while (!EFI_ERROR (PassThru->GetNextTargetLun (PassThru, &Target, &Lun))) {
      mScsi[Scsi].Units++;
    }

    ControllerPath = DevicePathFromHandle (mScsi[Scsi].Handle);
    if (ControllerPath == NULL) {
      continue;
    }

    Size = GetDevicePathSize (ControllerPath) - END_DEVICE_PATH_LENGTH;
    for (Index = 0; Index < mTargetCount; Index++) {
      MediumPath = DevicePathFromHandle (mTargets[Index].Handle);
      if ((MediumPath == NULL) || (GetDevicePathSize (MediumPath) <= Size + END_DEVICE_PATH_LENGTH) ||
          (CompareMem (MediumPath, ControllerPath, Size) != 0))
      {
        continue;
      }

      Target = TargetBuffer;
      if (!EFI_ERROR (PassThru->GetTargetLun (PassThru, (EFI_DEVICE_PATH *)((UINT8 *)MediumPath + Size), &Target, &Lun))) {
        mTargets[Index].Parent = Scsi;
        mTargets[Index].Lun    = Lun;
      }
    }
  }
}

STATIC
CONST CHAR16 *
PathText (
  IN ITEM  *Item
  )
{
  return (Item->Path != NULL) ? Item->Path : L"(no device path)";
}

STATIC
UINT64
MiB (
  IN UINT64  Bytes
  )
{
  return RShiftU64 (Bytes, 20);
}

STATIC
CONST CHAR16 *
StateText (
  IN USB_STORAGE_DEVICE_STATUS  *Status
  )
{
  if (!Status->Attached) {
    return L"waiting for the host";
  }

  if (Status->Ejected) {
    return L"ejected by the host";
  }

  switch (Status->Transport) {
    case UsbStorageTransportBot:
      return L"active (Bulk-Only Transport)";
    case UsbStorageTransportUas:
      return L"active (USB Attached SCSI)";
    default:
      return L"connected";
  }
}

/**
  @return String ID of Text: Id updated, or a new string if Id is 0.
**/
STATIC
EFI_STRING_ID
SetText (
  IN EFI_STRING_ID  Id,
  IN CONST CHAR16   *Text
  )
{
  return HiiSetString (mHiiHandle, Id, (EFI_STRING)Text, NULL);
}

/**
  Append formatted text to the pool string *String (NULL: start one).
**/
STATIC
VOID
Append (
  IN OUT CHAR16        **String,
  IN     CONST CHAR16  *Format,
  ...
  )
{
  VA_LIST  Marker;
  CHAR16   Line[TEXT_MAX];
  CHAR16   *Joined;

  VA_START (Marker, Format);
  UnicodeVSPrint (Line, sizeof (Line), Format, Marker);
  VA_END (Marker);
  Joined = CatSPrint (*String, L"%s", Line);
  if (*String != NULL) {
    FreePool (*String);
  }

  *String = Joined;
}

/**
  Opcode handles holding the start and end labels of a form's dynamic part.
**/
STATIC
BOOLEAN
CreateLabels (
  IN  UINT16  Start,
  IN  UINT16  End,
  OUT VOID    **StartHandle,
  OUT VOID    **EndHandle
  )
{
  EFI_IFR_GUID_LABEL  *Label;

  *StartHandle = HiiAllocateOpCodeHandle ();
  *EndHandle   = HiiAllocateOpCodeHandle ();
  if ((*StartHandle == NULL) || (*EndHandle == NULL)) {
    return FALSE;
  }

  Label               = (EFI_IFR_GUID_LABEL *)HiiCreateGuidOpCode (*StartHandle, &gEfiIfrTianoGuid, NULL, sizeof (EFI_IFR_GUID_LABEL));
  Label->ExtendOpCode = EFI_IFR_EXTEND_OP_LABEL;
  Label->Number       = Start;
  Label               = (EFI_IFR_GUID_LABEL *)HiiCreateGuidOpCode (*EndHandle, &gEfiIfrTianoGuid, NULL, sizeof (EFI_IFR_GUID_LABEL));
  Label->ExtendOpCode = EFI_IFR_EXTEND_OP_LABEL;
  Label->Number       = End;
  return TRUE;
}

STATIC
VOID
FreeLabels (
  IN VOID  *StartHandle,
  IN VOID  *EndHandle
  )
{
  if (StartHandle != NULL) {
    HiiFreeOpCodeHandle (StartHandle);
  }

  if (EndHandle != NULL) {
    HiiFreeOpCodeHandle (EndHandle);
  }
}

/**
  Check box of medium Index: "LUN<n> <size>" indented under its SCSI
  device, "<size> <node>" at the top level otherwise.
**/
STATIC
VOID
AddMediumBox (
  IN VOID   *Start,
  IN UINTN  Index
  )
{
  EFI_BLOCK_IO_PROTOCOL  *BlockIo;
  CHAR16                 Text[TEXT_MAX];
  CHAR16                 *Help;
  UINT64                 Size;

  BlockIo = mTargets[Index].Protocol;
  Size    = MiB (MultU64x32 (BlockIo->Media->LastBlock + 1, BlockIo->Media->BlockSize));
  if (mTargets[Index].Parent != MAX_UINTN) {
    //
    // SAM peripheral addressing (UFS: LUN in byte 1).
    //
    UnicodeSPrint (Text, sizeof (Text), L"    LUN%u: %lu MiB%s", (UINT8)RShiftU64 (mTargets[Index].Lun, 8), Size, BlockIo->Media->ReadOnly ? L" RO" : L"");
  } else {
    UnicodeSPrint (
      Text,
      sizeof (Text),
      L"%lu MiB %s%s",
      Size,
      (mTargets[Index].Short != NULL) ? mTargets[Index].Short : L"",
      BlockIo->Media->ReadOnly ? L" RO" : L""
      );
  }

  Help = HiiGetString (mHiiHandle, STRING_TOKEN (STR_MEDIUM_HELP), NULL);
  Append (
    &Help,
    L"\n%u-byte blocks%s%s: %s",
    BlockIo->Media->BlockSize,
    BlockIo->Media->RemovableMedia ? L", removable" : L"",
    BlockIo->Media->ReadOnly ? L", read-only" : L"",
    PathText (&mTargets[Index])
    );
  HiiCreateCheckBoxOpCode (
    Start,
    (EFI_QUESTION_ID)(QID_MEDIUM_BASE + Index),
    0,
    0,
    SetText (0, Text),
    SetText (0, (Help != NULL) ? Help : L""),
    EFI_IFR_FLAG_CALLBACK,
    0,
    NULL
    );
  if (Help != NULL) {
    FreePool (Help);
  }
}

/**
  Main form: the controllers (one-of), the media tree (check boxes), the
  options, Start.
**/
STATIC
VOID
BuildMainForm (
  VOID
  )
{
  VOID           *Start;
  VOID           *End;
  VOID           *Options;
  UINTN          Index;
  UINTN          Scsi;
  CHAR16         Text[TEXT_MAX];
  CHAR16         *Help;
  EFI_STRING_ID  HelpId;

  if (!CreateLabels (LABEL_MAIN_START, LABEL_MAIN_END, &Start, &End)) {
    FreeLabels (Start, End);
    return;
  }

  if ((mStorage == NULL) || (mControllerCount == 0) || ((mTargetCount == 0) && (mScsiCount == 0))) {
    HiiCreateTextOpCode (
      Start,
      (mStorage == NULL) ? STRING_TOKEN (STR_NO_DRIVER) :
      (mControllerCount == 0) ? STRING_TOKEN (STR_NO_CONTROLLER) : STRING_TOKEN (STR_NO_MEDIUM),
      STRING_TOKEN (STR_EMPTY),
      0
      );
    HiiUpdateForm (mHiiHandle, &mFormSetGuid, FORM_MAIN, Start, End);
    FreeLabels (Start, End);
    return;
  }

  Help    = HiiGetString (mHiiHandle, STRING_TOKEN (STR_CONTROLLER_HELP), NULL);
  Options = HiiAllocateOpCodeHandle ();
  for (Index = 0; (Options != NULL) && (Index < mControllerCount); Index++) {
    UnicodeSPrint (Text, sizeof (Text), L"%c. %s", (CHAR16)(L'a' + Index), (mControllers[Index].Short != NULL) ? mControllers[Index].Short : L"?");
    Append (&Help, L"\n%c. %s", (CHAR16)(L'a' + Index), PathText (&mControllers[Index]));
    HiiCreateOneOfOptionOpCode (Options, SetText (0, Text), (Index == 0) ? EFI_IFR_OPTION_DEFAULT : 0, EFI_IFR_TYPE_NUM_SIZE_8, Index);
  }

  HelpId = SetText (0, (Help != NULL) ? Help : L"");
  if (Help != NULL) {
    FreePool (Help);
  }

  if (Options != NULL) {
    HiiCreateOneOfOpCode (
      Start,
      QID_CONTROLLER,
      0,
      0,
      STRING_TOKEN (STR_CONTROLLER),
      HelpId,
      EFI_IFR_FLAG_CALLBACK,
      EFI_IFR_NUMERIC_SIZE_1,
      Options,
      NULL
      );
    HiiFreeOpCodeHandle (Options);
  }

  //
  // The media tree, levels by indentation: each SCSI device (UFS) as a
  // whole, its LUNs under it; then the other media (SD, eMMC, ...).
  //
  HiiCreateSubTitleOpCode (Start, STRING_TOKEN (STR_EMPTY), 0, 0, 0);
  HiiCreateSubTitleOpCode (Start, STRING_TOKEN (STR_MEDIA), 0, 0, 0);
  for (Scsi = 0; Scsi < mScsiCount; Scsi++) {
    UnicodeSPrint (
      Text,
      sizeof (Text),
      L"Whole %s (%u LUNs incl. RPMB, full SCSI pass-through)",
      (mScsi[Scsi].Short != NULL) ? mScsi[Scsi].Short : L"SCSI device",
      mScsi[Scsi].Units
      );
    Help = HiiGetString (mHiiHandle, STRING_TOKEN (STR_WHOLE_HELP), NULL);
    Append (&Help, L"\n%s", PathText (&mScsi[Scsi]));
    HiiCreateCheckBoxOpCode (Start, (EFI_QUESTION_ID)(QID_WHOLE_BASE + Scsi), 0, 0, SetText (0, Text), SetText (0, (Help != NULL) ? Help : L""), EFI_IFR_FLAG_CALLBACK, 0, NULL);
    if (Help != NULL) {
      FreePool (Help);
    }

    for (Index = 0; Index < mTargetCount; Index++) {
      if (mTargets[Index].Parent == Scsi) {
        AddMediumBox (Start, Index);
      }
    }
  }

  for (Index = 0; Index < mTargetCount; Index++) {
    if (mTargets[Index].Parent == MAX_UINTN) {
      AddMediumBox (Start, Index);
    }
  }

  HiiCreateSubTitleOpCode (Start, STRING_TOKEN (STR_EMPTY), 0, 0, 0);
  HiiCreateCheckBoxOpCode (Start, QID_READ_ONLY, 0, 0, STRING_TOKEN (STR_READ_ONLY), STRING_TOKEN (STR_READ_ONLY_HELP), EFI_IFR_FLAG_CALLBACK, 0, NULL);
  HiiCreateCheckBoxOpCode (Start, QID_UAS, 0, 0, STRING_TOKEN (STR_UAS), STRING_TOKEN (STR_UAS_HELP), EFI_IFR_FLAG_CALLBACK, 0, NULL);
  HiiCreateCheckBoxOpCode (Start, QID_PASS_THRU, 0, 0, STRING_TOKEN (STR_PASS_THRU), STRING_TOKEN (STR_PASS_THRU_HELP), EFI_IFR_FLAG_CALLBACK, 0, NULL);
  HiiCreateSubTitleOpCode (Start, STRING_TOKEN (STR_EMPTY), 0, 0, 0);
  HiiCreateGotoOpCode (Start, FORM_SERVE, STRING_TOKEN (STR_START), STRING_TOKEN (STR_START_HELP), EFI_IFR_FLAG_CALLBACK, QID_START);

  HiiUpdateForm (mHiiHandle, &mFormSetGuid, FORM_MAIN, Start, End);
  FreeLabels (Start, End);
}

/**
  Serving form text: what is exposed and the driver's status.
**/
STATIC
VOID
UpdateServeStrings (
  VOID
  )
{
  CHAR16  Text[TEXT_MAX];

  UnicodeSPrint (Text, sizeof (Text), L"Controller: %s", PathText (&mControllers[mController]));
  mServeStrings[0] = SetText (mServeStrings[0], Text);
  UnicodeSPrint (
    Text,
    sizeof (Text),
    L"Serial %s, %s, UAS %s, SCSI pass-through %s",
    mSerial,
    mReadOnly ? L"read-only" : L"read-write",
    ((mFlags & USB_STORAGE_DEVICE_NO_UAS) != 0) ? L"off" : L"on",
    mPassThru ? L"on" : L"off"
    );
  mServeStrings[1] = SetText (mServeStrings[1], Text);
  UnicodeSPrint (Text, sizeof (Text), L"State: %s", StateText (&mStatus));
  mServeStrings[2] = SetText (mServeStrings[2], Text);
}

/**
  @return What StateText shows, as a number to compare.
**/
STATIC
UINT32
StateKey (
  IN USB_STORAGE_DEVICE_STATUS  *Status
  )
{
  return (Status->Attached ? BIT8 : 0) | (Status->Ejected ? BIT9 : 0) | (UINT8)Status->Transport;
}

/**
  Serving form: the status text, Stop. Stop carries a refresh event group:
  when the state changes PollNotify signals it, and the RETRIEVE callback
  of Stop updates the text (strings only: an HiiUpdateForm there makes the
  browser reparse the form set, which retrieves Stop again, without end).
**/
STATIC
VOID
BuildServeForm (
  VOID
  )
{
  VOID              *Start;
  VOID              *End;
  UINTN             Index;
  REFRESHED_ACTION  Stop;

  if (!CreateLabels (LABEL_SERVE_START, LABEL_SERVE_END, &Start, &End)) {
    FreeLabels (Start, End);
    return;
  }

  //
  // Subtitles, not text: not selectable, Stop keeps the highlight.
  //
  for (Index = 0; Index < mMediumCount; Index++) {
    HiiCreateSubTitleOpCode (Start, mMediumStrings[Index], 0, 0, 0);
  }

  UpdateServeStrings ();
  for (Index = 0; Index < ARRAY_SIZE (mServeStrings); Index++) {
    HiiCreateSubTitleOpCode (Start, mServeStrings[Index], 0, 0, 0);
    if (Index != 0) {
      HiiCreateSubTitleOpCode (Start, STRING_TOKEN (STR_EMPTY), 0, 0, 0);
    }
  }

  ZeroMem (&Stop, sizeof (Stop));
  Stop.Action.Header.OpCode              = EFI_IFR_ACTION_OP;
  Stop.Action.Header.Length              = sizeof (EFI_IFR_ACTION);
  Stop.Action.Header.Scope               = 1;
  Stop.Action.Question.Header.Prompt     = STRING_TOKEN (STR_STOP);
  Stop.Action.Question.Header.Help       = STRING_TOKEN (STR_STOP_HELP);
  Stop.Action.Question.QuestionId        = QID_STOP;
  Stop.Action.Question.VarStoreInfo.VarOffset = 0xFFFF;
  Stop.Action.Question.Flags             = EFI_IFR_FLAG_CALLBACK;
  Stop.Refresh.Header.OpCode             = EFI_IFR_REFRESH_ID_OP;
  Stop.Refresh.Header.Length             = sizeof (EFI_IFR_REFRESH_ID);
  CopyGuid (&Stop.Refresh.RefreshEventGroupId, &mStatusGuid);
  Stop.End.Header.OpCode                 = EFI_IFR_END_OP;
  Stop.End.Header.Length                 = sizeof (EFI_IFR_END);
  HiiCreateRawOpCodes (Start, (UINT8 *)&Stop, sizeof (Stop));

  HiiUpdateForm (mHiiHandle, &mFormSetGuid, FORM_SERVE, Start, End);
  FreeLabels (Start, End);
}

/**
  Poll the driver while commands keep coming, then let the browser run
  for a tick.
**/
STATIC
VOID
EFIAPI
PollNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  UINT64  Begin;
  UINT64  Last;
  UINT64  Now;
  UINT64  Mark;
  UINT64  Progress;

  if (!mServing) {
    return;
  }

  Begin = GetPerformanceCounter ();
  Last  = Begin;
  Mark  = MAX_UINT64;
  for ( ; ;) {
    mStorage->Poll (mStorage, &mStatus);
    Now      = GetPerformanceCounter ();
    Progress = mStatus.Commands + mStatus.BytesRead + mStatus.BytesWritten;
    if (Progress != Mark) {
      Mark = Progress;
      Last = Now;
    }

    if ((GetTimeInNanoSecond (Now - Last) > POLL_IDLE_NS) || (GetTimeInNanoSecond (Now - Begin) > POLL_BUDGET_NS)) {
      break;
    }
  }

  if (StateKey (&mStatus) != mShownState) {
    mShownState = StateKey (&mStatus);
    gBS->SignalEvent (mStatusEvent);             // the browser refreshes the serving form
  }

  gBS->SetTimer (mPollEvent, TimerRelative, POLL_PERIOD);
}

STATIC
EFI_STATUS
StartServing (
  VOID
  )
{
  UINTN            Scsi;
  UINTN            Index;
  UINTN            Lun;
  UINT32           MediumFlags;
  UINT32           Crc;
  UINT32           PathCrc;
  EFI_DEVICE_PATH  *DevicePath;
  CHAR16           Text[TEXT_MAX];
  EFI_STATUS       Status;

  if ((mStorage == NULL) || (mController >= mControllerCount)) {
    return EFI_NOT_FOUND;
  }

  //
  // The checked media in the tree's order: a whole device stands for
  // its LUNs. The serving form lists the LUNs they become.
  //
  MediumFlags  = (mReadOnly ? USB_STORAGE_DEVICE_READ_ONLY : 0) | (mPassThru ? USB_STORAGE_DEVICE_SCSI_PASS_THRU : 0);
  mMediumCount = 0;
  Lun          = 0;
  Crc          = 0;
  for (Scsi = 0; Scsi <= mScsiCount; Scsi++) {
    if ((Scsi < mScsiCount) && mWhole[Scsi]) {
      if (mMediumCount == ARRAY_SIZE (mMedia)) {
        continue;
      }

      mMedia[mMediumCount].Handle = mScsi[Scsi].Handle;
      mMedia[mMediumCount].Flags  = MediumFlags | USB_STORAGE_DEVICE_WHOLE_DEVICE;
      UnicodeSPrint (Text, sizeof (Text), L"LUN %u-%u: whole %s", Lun, Lun + mScsi[Scsi].Units - 1, PathText (&mScsi[Scsi]));
      Lun += mScsi[Scsi].Units;
    } else {
      for (Index = 0; Index < mTargetCount; Index++) {
        if (!mSelected[Index] || (mTargets[Index].Parent != ((Scsi < mScsiCount) ? Scsi : MAX_UINTN)) ||
            (mMediumCount == ARRAY_SIZE (mMedia)))
        {
          continue;
        }

        mMedia[mMediumCount].Handle = mTargets[Index].Handle;
        mMedia[mMediumCount].Flags  = MediumFlags;
        UnicodeSPrint (Text, sizeof (Text), L"LUN %u: %s", Lun++, PathText (&mTargets[Index]));
        mMediumStrings[mMediumCount] = SetText (mMediumStrings[mMediumCount], Text);
        DevicePath                   = DevicePathFromHandle (mTargets[Index].Handle);
        if (DevicePath != NULL) {
          gBS->CalculateCrc32 (DevicePath, GetDevicePathSize (DevicePath), &PathCrc);
          Crc ^= PathCrc + (UINT32)mMediumCount;
        }

        mMediumCount++;
      }

      continue;
    }

    DevicePath = DevicePathFromHandle (mScsi[Scsi].Handle);
    if (DevicePath != NULL) {
      gBS->CalculateCrc32 (DevicePath, GetDevicePathSize (DevicePath), &PathCrc);
      Crc ^= PathCrc + (UINT32)mMediumCount;
    }

    mMediumStrings[mMediumCount] = SetText (mMediumStrings[mMediumCount], Text);
    mMediumCount++;
  }

  if (mMediumCount == 0) {
    return EFI_NOT_READY;
  }

  //
  // USB serial number: 12 hex digits from what is exposed.
  //
  UnicodeSPrint (mSerial, sizeof (mSerial), L"%04X%08X", (UINT16)Lun, Crc);
  mFlags = mUas ? 0 : USB_STORAGE_DEVICE_NO_UAS;
  Status = mStorage->Start (mStorage, mControllers[mController].Protocol, mMediumCount, mMedia, mFlags, mSerial);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  ZeroMem (&mStatus, sizeof (mStatus));
  mShownState = StateKey (&mStatus);
  mServing = TRUE;
  gBS->SetTimer (mPollEvent, TimerRelative, POLL_PERIOD);
  return EFI_SUCCESS;
}

STATIC
VOID
StopServing (
  VOID
  )
{
  EFI_TPL  OldTpl;

  if (!mServing) {
    return;
  }

  OldTpl   = gBS->RaiseTPL (TPL_CALLBACK);         // no poll burst from here on
  mServing = FALSE;
  gBS->SetTimer (mPollEvent, TimerCancel, 0);
  gBS->RestoreTPL (OldTpl);
  mStorage->Stop (mStorage);
}

STATIC
EFI_STATUS
EFIAPI
ExtractConfig (
  IN  CONST EFI_HII_CONFIG_ACCESS_PROTOCOL  *This,
  IN  CONST EFI_STRING                      Request,
  OUT EFI_STRING                            *Progress,
  OUT EFI_STRING                            *Results
  )
{
  if ((Progress == NULL) || (Results == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  *Progress = Request;
  return EFI_NOT_FOUND;                           // no storage
}

STATIC
EFI_STATUS
EFIAPI
RouteConfig (
  IN  CONST EFI_HII_CONFIG_ACCESS_PROTOCOL  *This,
  IN  CONST EFI_STRING                      Configuration,
  OUT EFI_STRING                            *Progress
  )
{
  if ((Configuration == NULL) || (Progress == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  *Progress = Configuration;
  return EFI_NOT_FOUND;
}

STATIC
EFI_STATUS
EFIAPI
Callback (
  IN     CONST EFI_HII_CONFIG_ACCESS_PROTOCOL  *This,
  IN     EFI_BROWSER_ACTION                    Action,
  IN     EFI_QUESTION_ID                       QuestionId,
  IN     UINT8                                 Type,
  IN OUT EFI_IFR_TYPE_VALUE                    *Value,
  OUT    EFI_BROWSER_ACTION_REQUEST            *ActionRequest
  )
{
  EFI_STATUS     Status;
  EFI_INPUT_KEY  Key;
  CHAR16         Text[TEXT_MAX];

  switch (Action) {
    case EFI_BROWSER_ACTION_FORM_OPEN:
      return EFI_SUCCESS;

    case EFI_BROWSER_ACTION_FORM_CLOSE:
      if (QuestionId == QID_STOP) {
        StopServing ();                           // Stop, or Esc out of the serving form
      }

      return EFI_SUCCESS;

    case EFI_BROWSER_ACTION_RETRIEVE:
      if (Value == NULL) {
        return EFI_SUCCESS;
      }

      if ((QuestionId >= QID_MEDIUM_BASE) && (QuestionId < QID_MEDIUM_BASE + MAX_ITEMS)) {
        Value->b = mSelected[QuestionId - QID_MEDIUM_BASE];
        return EFI_SUCCESS;
      }

      if ((QuestionId >= QID_WHOLE_BASE) && (QuestionId < QID_WHOLE_BASE + MAX_ITEMS)) {
        Value->b = mWhole[QuestionId - QID_WHOLE_BASE];
        return EFI_SUCCESS;
      }

      switch (QuestionId) {
        case QID_CONTROLLER:
          Value->u8 = mController;
          break;
        case QID_READ_ONLY:
          Value->b = mReadOnly;
          break;
        case QID_UAS:
          Value->b = mUas;
          break;
        case QID_PASS_THRU:
          Value->b = mPassThru;
          break;
        case QID_STOP:
          if (mServing) {
            UpdateServeStrings ();                // refresh interval
          }

          break;
        default:
          break;
      }

      return EFI_SUCCESS;

    case EFI_BROWSER_ACTION_CHANGING:
      if (QuestionId == QID_START) {
        Status = StartServing ();
        if (EFI_ERROR (Status)) {
          if (Status == EFI_NOT_READY) {
            StrCpyS (Text, ARRAY_SIZE (Text), L"Check at least one medium.");
          } else {
            UnicodeSPrint (Text, sizeof (Text), L"Cannot start the USB storage device: %r", Status);
          }

          CreatePopUp (EFI_LIGHTGRAY | EFI_BACKGROUND_BLUE, &Key, Text, L"Press any key", NULL);
          return EFI_DEVICE_ERROR;                // stay on the main form
        }

        BuildServeForm ();
        return EFI_SUCCESS;
      }

      if (Value == NULL) {
        return EFI_SUCCESS;
      }

      if ((QuestionId >= QID_MEDIUM_BASE) && (QuestionId < QID_MEDIUM_BASE + MAX_ITEMS)) {
        mSelected[QuestionId - QID_MEDIUM_BASE] = Value->b;
        return EFI_SUCCESS;
      }

      if ((QuestionId >= QID_WHOLE_BASE) && (QuestionId < QID_WHOLE_BASE + MAX_ITEMS)) {
        mWhole[QuestionId - QID_WHOLE_BASE] = Value->b;
        return EFI_SUCCESS;
      }

      switch (QuestionId) {
        case QID_CONTROLLER:
          mController = Value->u8;
          break;
        case QID_READ_ONLY:
          mReadOnly = Value->b;
          break;
        case QID_UAS:
          mUas = Value->b;
          break;
        case QID_PASS_THRU:
          mPassThru = Value->b;
          break;
        default:
          break;
      }

      return EFI_SUCCESS;

    case EFI_BROWSER_ACTION_CHANGED:
      if ((QuestionId == QID_STOP) && (ActionRequest != NULL)) {
        *ActionRequest = EFI_BROWSER_ACTION_REQUEST_FORM_DISCARD_EXIT;   // back to the main form (FORM_CLOSE stops)
      }

      return EFI_SUCCESS;

    default:
      return EFI_UNSUPPORTED;
  }
}

/**
  Print the items the command line options refer to.
**/
STATIC
VOID
ListItems (
  VOID
  )
{
  UINTN  Index;

  Print (L"Controllers (-c):\n");
  for (Index = 0; Index < mControllerCount; Index++) {
    Print (L"  %c  %s\n", (CHAR16)(L'a' + Index), PathText (&mControllers[Index]));
  }

  Print (L"Whole SCSI devices (-w):\n");
  for (Index = 0; Index < mScsiCount; Index++) {
    Print (L"  %u  %s (%u LUNs)\n", Index, PathText (&mScsi[Index]), mScsi[Index].Units);
  }

  Print (L"Media (-l):\n");
  for (Index = 0; Index < mTargetCount; Index++) {
    Print (L"  %u  %s\n", Index, PathText (&mTargets[Index]));
  }
}

/**
  Command line mode, for scripts: the options pick what the form would,
  serving starts at once and lasts until a key is pressed.

    UsbStorageDeviceApp [-c X] [-w N]... [-l N]... [-ro] [-bot] [-pt]
    UsbStorageDeviceApp -list

  "UsbStorage: serving" and "UsbStorage: stopped" mark start and end.
**/
STATIC
EFI_STATUS
CommandLine (
  IN UINTN   Argc,
  IN CHAR16  **Argv
  )
{
  UINTN       Arg;
  UINTN       Index;
  UINTN       Value;
  BOOLEAN     Picked;
  EFI_STATUS  Status;

  ZeroMem (mSelected, sizeof (mSelected));
  Picked = FALSE;
  for (Arg = 1; Arg < Argc; Arg++) {
    if (StrCmp (Argv[Arg], L"-list") == 0) {
      ListItems ();
      return EFI_SUCCESS;
    } else if (StrCmp (Argv[Arg], L"-ro") == 0) {
      mReadOnly = TRUE;
    } else if (StrCmp (Argv[Arg], L"-bot") == 0) {
      mUas = FALSE;
    } else if (StrCmp (Argv[Arg], L"-pt") == 0) {
      mPassThru = TRUE;
    } else if ((StrCmp (Argv[Arg], L"-c") == 0) && (Arg + 1 < Argc) &&
               (Argv[Arg + 1][0] >= L'a') && ((UINTN)(Argv[Arg + 1][0] - L'a') < mControllerCount))
    {
      mController = (UINT8)(Argv[++Arg][0] - L'a');
    } else if (((StrCmp (Argv[Arg], L"-w") == 0) || (StrCmp (Argv[Arg], L"-l") == 0)) && (Arg + 1 < Argc)) {
      Value = StrDecimalToUintn (Argv[Arg + 1]);
      if (Argv[Arg][1] == L'w') {
        if (Value >= mScsiCount) {
          break;
        }

        mWhole[Value] = TRUE;
      } else {
        if (Value >= mTargetCount) {
          break;
        }

        mSelected[Value] = TRUE;
      }

      Picked = TRUE;
      Arg++;
    } else {
      break;
    }
  }

  if ((Arg < Argc) || !Picked) {
    Print (L"usage: UsbStorageDeviceApp [-c X] [-w N]... [-l N]... [-ro] [-bot] [-pt] | -list\n");
    ListItems ();
    return EFI_INVALID_PARAMETER;
  }

  Status = StartServing ();
  if (EFI_ERROR (Status)) {
    Print (L"UsbStorage: cannot start: %r\n", Status);
    return Status;
  }

  Print (L"UsbStorage: serving on %s, %s, %s\n", PathText (&mControllers[mController]), mReadOnly ? L"read-only" : L"read-write", mUas ? L"UAS" : L"BOT");
  for (Index = 0; Index < mMediumCount; Index++) {
    Print (L"  %s\n", HiiGetString (mHiiHandle, mMediumStrings[Index], NULL));
  }

  Print (L"Press any key to stop.\n");
  gST->ConIn->Reset (gST->ConIn, FALSE);
  gBS->WaitForEvent (1, &gST->ConIn->WaitForKey, &Index);
  StopServing ();
  Print (
    L"UsbStorage: stopped; %u commands, %lu MiB read, %lu MiB written\n",
    mStatus.Commands,
    RShiftU64 (mStatus.BytesRead, 20),
    RShiftU64 (mStatus.BytesWritten, 20)
    );
  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
UsbStorageDeviceAppEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_FORM_BROWSER2_PROTOCOL     *FormBrowser;
  EFI_BROWSER_ACTION_REQUEST     ActionRequest;
  EFI_SHELL_PARAMETERS_PROTOCOL  *Parameters;
  EFI_STATUS                     Status;

  if (EFI_ERROR (gBS->HandleProtocol (ImageHandle, &gEfiShellParametersProtocolGuid, (VOID **)&Parameters))) {
    Parameters = NULL;
  }

  //
  // The boot manager arms a 5 minute watchdog for a boot option; serving a
  // host lasts as long as the user wants.
  //
  gBS->SetWatchdogTimer (0, 0, 0, NULL);

  Status = gBS->LocateProtocol (&gEfiFormBrowser2ProtocolGuid, NULL, (VOID **)&FormBrowser);
  if (EFI_ERROR (Status)) {
    Print (L"No form browser: %r\n", Status);
    return Status;
  }

  if (EFI_ERROR (gBS->LocateProtocol (&gUsbStorageDeviceProtocolGuid, NULL, (VOID **)&mStorage))) {
    mStorage = NULL;
  }

  mControllerCount = FindItems (&gEfiUsbFunctionIoProtocolGuid, mControllers);
  mTargetCount     = FindItems (&gEfiBlockIoProtocolGuid, mTargets);
  mScsiCount       = FindItems (&gEfiExtScsiPassThruProtocolGuid, mScsi);
  LinkTree ();

  Status = gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, EfiEventEmptyFunction, NULL, &mStatusGuid, &mStatusEvent);
  if (EFI_ERROR (Status)) {
    goto FreeItems;
  }

  Status = gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, PollNotify, NULL, &mPollEvent);
  if (EFI_ERROR (Status)) {
    gBS->CloseEvent (mStatusEvent);
    goto FreeItems;
  }

  mConfigAccess.ExtractConfig = ExtractConfig;
  mConfigAccess.RouteConfig   = RouteConfig;
  mConfigAccess.Callback      = Callback;
  mDriverHandle               = NULL;
  Status                      = gBS->InstallMultipleProtocolInterfaces (
                                       &mDriverHandle,
                                       &gEfiDevicePathProtocolGuid,
                                       &mHiiPath,
                                       &gEfiHiiConfigAccessProtocolGuid,
                                       &mConfigAccess,
                                       NULL
                                       );
  if (EFI_ERROR (Status)) {
    goto CloseEvent;
  }

  mHiiHandle = HiiAddPackages (&mFormSetGuid, mDriverHandle, UsbStorageDeviceAppStrings, UsbStorageDeviceAppVfrBin, NULL);
  if (mHiiHandle == NULL) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Uninstall;
  }

  if ((Parameters != NULL) && (Parameters->Argc > 1)) {
    Status = CommandLine (Parameters->Argc, Parameters->Argv);
  } else {
    BuildMainForm ();
    Status = FormBrowser->SendForm (FormBrowser, &mHiiHandle, 1, &mFormSetGuid, FORM_MAIN, NULL, &ActionRequest);
  }

  StopServing ();

  HiiRemovePackages (mHiiHandle);
Uninstall:
  gBS->UninstallMultipleProtocolInterfaces (
         mDriverHandle,
         &gEfiDevicePathProtocolGuid,
         &mHiiPath,
         &gEfiHiiConfigAccessProtocolGuid,
         &mConfigAccess,
         NULL
         );
CloseEvent:
  gBS->CloseEvent (mPollEvent);
  gBS->CloseEvent (mStatusEvent);
FreeItems:
  FreeItems (mScsi, mScsiCount);
  FreeItems (mTargets, mTargetCount);
  FreeItems (mControllers, mControllerCount);
  return Status;
}
