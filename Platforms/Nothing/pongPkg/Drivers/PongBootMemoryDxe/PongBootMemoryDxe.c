/** @file
  Publish the Pong bootloader initrd's tagged FAT payload as a read-only disk.

  Android v4 can concatenate the vendor ramdisk before the boot ramdisk.
  Scan the bounded x0/HOB initrd for PONGFAT1 or UniXNU's UNXNFAT1.
  As in Sheng's UniXNURamDiskDxe, read compressed FAT in independent
  chunks. Pong copies the encoded input to its owned pages before publishing.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#include <Uefi.h>
#include <Guid/Fdt.h>
#include <Guid/EventGroup.h>
#include <Library/ArmMmuLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtLib.h>
#include <Library/HobLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/Decompress.h>
#include <Protocol/DevicePath.h>
#include "PongInitrd.h"

STATIC UINT8 *mRamBase;
STATIC EFI_BLOCK_IO_MEDIA mMedia;
STATIC VOID *mEntryFdt;
STATIC EFI_DECOMPRESS_PROTOCOL *mDecompress;
STATIC UINTN mLogicalBytes;
STATIC UINT8 *mChunkCache;
STATIC VOID *mScratch;
STATIC UINT32 mScratchBytes;
STATIC UINT32 mCachedChunk = MAX_UINT32;

// A bootloader-owned buffer need not be covered by the firmware's static map.
// AT reports a translation fault without dereferencing an unmapped pointer.
STATIC EFI_STATUS MakeReadable (UINT64 Address, UINTN Size) {
  UINT64 Base, End, Page, El, Par;
  if (Address < SIZE_1MB || Size == 0 || Size > PONG_FAT_MAX_INITRD ||
      Address >= LShiftU64 (1, 48) || Size > LShiftU64 (1, 48) - Address) { return EFI_INVALID_PARAMETER; }
  Base = Address & ~((UINT64)EFI_PAGE_SIZE - 1);
  End = ALIGN_VALUE (Address + Size, EFI_PAGE_SIZE);
  __asm__ volatile ("mrs %0, CurrentEL" : "=r" (El));
  for (Page = Base; Page < End; Page += EFI_PAGE_SIZE) {
    if (El == 4) { __asm__ volatile ("at s1e1r, %1; isb; mrs %0, par_el1" : "=r" (Par) : "r" (Page) : "memory"); }
    else if (El == 8) { __asm__ volatile ("at s1e2r, %1; isb; mrs %0, par_el1" : "=r" (Par) : "r" (Page) : "memory"); }
    else { return EFI_UNSUPPORTED; }
    if ((Par & 1) != 0) { return ArmSetMemoryAttributes (Base, End - Base, EFI_MEMORY_WB | EFI_MEMORY_XP, 0); }
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI Reset (EFI_BLOCK_IO_PROTOCOL *This, BOOLEAN Extended) { return EFI_SUCCESS; }
STATIC EFI_STATUS EFIAPI Flush (EFI_BLOCK_IO_PROTOCOL *This) { return EFI_SUCCESS; }
STATIC EFI_STATUS EFIAPI Write (EFI_BLOCK_IO_PROTOCOL *This, UINT32 MediaId, EFI_LBA Lba, UINTN Size, VOID *Buffer) {
  return EFI_WRITE_PROTECTED;
}

STATIC EFI_STATUS ReadPackedChunk (UINT32 Index) {
  EFI_STATUS Status;
  CONST UINT8 *Entry, *Source;
  UINT32 Length, DestinationBytes, ScratchBytes, Expected;
  VOID *Scratch;
  if (Index == mCachedChunk) { return EFI_SUCCESS; }
  // Publish validates the entire table before it copies the compressed source.
  Entry = mRamBase + PONG_PACKED_FAT_HEADER_BYTES + Index * 8;
  Source = mRamBase + ReadUnaligned32 ((CONST UINT32 *)Entry);
  Length = ReadUnaligned32 ((CONST UINT32 *)(Entry + 4));
  Expected = (UINT32)MIN (PONG_PACKED_FAT_CHUNK_BYTES,
                          mLogicalBytes - (UINTN)Index * PONG_PACKED_FAT_CHUNK_BYTES);
  Status = mDecompress->GetInfo (mDecompress, (VOID *)Source, Length, &DestinationBytes, &ScratchBytes);
  if (EFI_ERROR (Status) || DestinationBytes != Expected) { return EFI_COMPROMISED_DATA; }
  if (ScratchBytes > mScratchBytes) {
    Status = gBS->AllocatePool (EfiBootServicesData, ScratchBytes, &Scratch);
    if (EFI_ERROR (Status)) { return Status; }
    if (mScratch != NULL) { gBS->FreePool (mScratch); }
    mScratch = Scratch;
    mScratchBytes = ScratchBytes;
  }
  mCachedChunk = MAX_UINT32;
  Status = mDecompress->Decompress (mDecompress, (VOID *)Source, Length, mChunkCache,
                                   DestinationBytes, mScratch, ScratchBytes);
  if (!EFI_ERROR (Status)) { mCachedChunk = Index; }
  return Status;
}

STATIC EFI_STATUS EFIAPI Read (EFI_BLOCK_IO_PROTOCOL *This, UINT32 MediaId, EFI_LBA Lba, UINTN Size, VOID *Buffer) {
  UINTN Position, Offset, Count;
  UINT8 *Output;
  EFI_STATUS Status;
  if (MediaId != mMedia.MediaId) { return EFI_MEDIA_CHANGED; }
  if (Size == 0) { return EFI_SUCCESS; }
  if (Buffer == NULL) { return EFI_INVALID_PARAMETER; }
  if (Size % 512 != 0) { return EFI_BAD_BUFFER_SIZE; }
  if (Lba > mMedia.LastBlock || Size / 512 > mMedia.LastBlock + 1 - Lba) { return EFI_INVALID_PARAMETER; }
  if (mDecompress == NULL) {
    CopyMem (Buffer, mRamBase + Lba * 512, Size);
    return EFI_SUCCESS;
  }
  Position = (UINTN)Lba * 512;
  Output = Buffer;
  while (Size != 0) {
    Offset = Position % PONG_PACKED_FAT_CHUNK_BYTES;
    Count = MIN (Size, PONG_PACKED_FAT_CHUNK_BYTES - Offset);
    Status = ReadPackedChunk ((UINT32)(Position / PONG_PACKED_FAT_CHUNK_BYTES));
    if (EFI_ERROR (Status)) { return Status; }
    CopyMem (Output, mChunkCache + Offset, Count);
    Size -= Count;
    Position += Count;
    Output += Count;
  }
  return EFI_SUCCESS;
}
STATIC EFI_BLOCK_IO_PROTOCOL mBlock = {
  EFI_BLOCK_IO_PROTOCOL_REVISION, &mMedia, Reset, Read, Write, Flush
};
#pragma pack(1)
STATIC struct {
  VENDOR_DEVICE_PATH Vendor;
  EFI_DEVICE_PATH_PROTOCOL End;
} mPath = {
  {{HARDWARE_DEVICE_PATH, HW_VENDOR_DP, {sizeof (VENDOR_DEVICE_PATH), 0}},
   {0x7B27B767, 0x94A4, 0x4A47, {0x99, 0xDD, 0x28, 0x1F, 0x7C, 0x60, 0x4F, 0xAA}}},
  {END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, {sizeof (EFI_DEVICE_PATH_PROTOCOL), 0}}
};
#pragma pack()

STATIC BOOLEAN InitrdRange (VOID *Fdt, UINT64 *Start, UINT64 *End) {
  INT32 Node, ASize, BSize;
  CONST VOID *A, *B;
  Node = FdtPathOffset (Fdt, "/chosen");
  if (Node < 0) { return FALSE; }
  A = FdtGetProp (Fdt, Node, "linux,initrd-start", &ASize);
  B = FdtGetProp (Fdt, Node, "linux,initrd-end", &BSize);
  if (A == NULL || B == NULL || (ASize != 4 && ASize != 8) || (BSize != 4 && BSize != 8)) { return FALSE; }
  *Start = ASize == 8 ? Fdt64ToCpu (ReadUnaligned64 (A)) : Fdt32ToCpu (ReadUnaligned32 (A));
  *End = BSize == 8 ? Fdt64ToCpu (ReadUnaligned64 (B)) : Fdt32ToCpu (ReadUnaligned32 (B));
  return *Start != 0 && *End > *Start && *End <= MAX_UINTN && *End - *Start <= PONG_FAT_MAX_INITRD;
}

STATIC BOOLEAN ValidFatHeader (CONST UINT8 *Fat, UINTN LogicalBytes) {
  UINT32 Sectors;
  if (Fat[510] != 0x55 || Fat[511] != 0xAA || ReadUnaligned16 ((CONST UINT16 *)(Fat + 11)) != 512) {
    return FALSE;
  }
  Sectors = ReadUnaligned16 ((CONST UINT16 *)(Fat + 19));
  if (Sectors == 0) { Sectors = ReadUnaligned32 ((CONST UINT32 *)(Fat + 32)); }
  return Sectors == LogicalBytes / 512;
}

STATIC BOOLEAN PackedExtent (CONST UINT8 *Header, UINTN Available, UINTN *Encoded, UINTN *Logical) {
  CONST UINT8 *Entry;
  UINT64 Size;
  UINT32 Count, Index, Offset, Length;
  UINTN Next;
  if (Available < PONG_PACKED_FAT_HEADER_BYTES) { return FALSE; }
  Size = ReadUnaligned64 ((CONST UINT64 *)(Header + 8));
  Count = ReadUnaligned32 ((CONST UINT32 *)(Header + 20));
  if (Size == 0 || Size > PONG_PACKED_FAT_MAX_LOGICAL || Size % 512 != 0 ||
      ReadUnaligned32 ((CONST UINT32 *)(Header + 16)) != PONG_PACKED_FAT_CHUNK_BYTES ||
      Count != (Size + PONG_PACKED_FAT_CHUNK_BYTES - 1) / PONG_PACKED_FAT_CHUNK_BYTES) { return FALSE; }
  Next = PONG_PACKED_FAT_HEADER_BYTES + Count * 8;
  if (Next > Available) { return FALSE; }
  for (Index = 0; Index < Count; ++Index) {
    Entry = Header + PONG_PACKED_FAT_HEADER_BYTES + Index * 8;
    Offset = ReadUnaligned32 ((CONST UINT32 *)Entry);
    Length = ReadUnaligned32 ((CONST UINT32 *)(Entry + 4));
    if (Offset != Next || Offset > Available || Length < 8 || Length > Available - Offset) { return FALSE; }
    Next = ALIGN_VALUE ((UINTN)Offset + Length, 8);
  }
  if (Next > Available) { return FALSE; }
  *Encoded = Next;
  *Logical = (UINTN)Size;
  return TRUE;
}

STATIC EFI_STATUS PublishDisk (CONST UINT8 *Source, UINTN Encoded, UINTN Logical, BOOLEAN Packed) {
  EFI_STATUS Status;
  EFI_PHYSICAL_ADDRESS Copy = 0;
  EFI_HANDLE Handle = NULL;
  Status = gBS->AllocatePages (AllocateAnyPages, EfiReservedMemoryType, EFI_SIZE_TO_PAGES (Encoded), &Copy);
  if (EFI_ERROR (Status)) { return Status; }
  mRamBase = (UINT8 *)(UINTN)Copy;
  CopyMem (mRamBase, Source, Encoded);
  mLogicalBytes = Logical;
  if (Packed) {
    Status = gBS->LocateProtocol (&gEfiDecompressProtocolGuid, NULL, (VOID **)&mDecompress);
    if (!EFI_ERROR (Status)) {
      Status = gBS->AllocatePool (EfiBootServicesData, PONG_PACKED_FAT_CHUNK_BYTES, (VOID **)&mChunkCache);
    }
    if (!EFI_ERROR (Status)) { Status = ReadPackedChunk (0); }
    if (!EFI_ERROR (Status) && !ValidFatHeader (mChunkCache, Logical)) { Status = EFI_COMPROMISED_DATA; }
    if (EFI_ERROR (Status)) { goto Failed; }
  }
  mMedia.MediaId = 1;
  mMedia.MediaPresent = TRUE;
  mMedia.ReadOnly = TRUE;
  mMedia.BlockSize = 512;
  mMedia.IoAlign = 1;
  mMedia.LastBlock = Logical / 512 - 1;
  Status = gBS->InstallMultipleProtocolInterfaces (&Handle, &gEfiDevicePathProtocolGuid, &mPath,
                                                   &gEfiBlockIoProtocolGuid, &mBlock, NULL);
  if (!EFI_ERROR (Status)) { return EFI_SUCCESS; }
Failed:
  if (mScratch != NULL) { gBS->FreePool (mScratch); mScratch = NULL; }
  if (mChunkCache != NULL) { gBS->FreePool (mChunkCache); mChunkCache = NULL; }
  mScratchBytes = 0;
  mCachedChunk = MAX_UINT32;
  mDecompress = NULL;
  gBS->FreePages (Copy, EFI_SIZE_TO_PAGES (Encoded));
  mRamBase = NULL;
  return Status;
}

STATIC EFI_STATUS Publish (UINT64 Start, UINT64 End) {
  CONST UINT8 *Bytes, *Header, *Fat;
  UINTN Span, Index, FatBytes, Encoded, Logical;
  UINT64 Size;
  UINT32 Crc;
  EFI_STATUS Status;
  Bytes = (CONST UINT8 *)(UINTN)Start;
  Span = (UINTN)(End - Start);
  if (Span < 8) { return EFI_NOT_FOUND; }
  for (Index = 0; Index <= Span - 8; ++Index) {
    Header = Bytes + Index;
    if (Header[0] == 'U' && CompareMem (Header, PONG_PACKED_FAT_MAGIC, 8) == 0 &&
        PackedExtent (Header, Span - Index, &Encoded, &Logical)) {
      Status = PublishDisk (Header, Encoded, Logical, TRUE);
      DEBUG ((DEBUG_ERROR, "PONGMEM: packed FAT at initrd+0x%lx, %lu -> %lu bytes, %r\n",
              (UINT64)Index, (UINT64)Encoded, (UINT64)Logical, Status));
      return Status;
    }
    if (Header[0] != 'P' || Span - Index < PONG_FAT_HEADER_BYTES + 512 ||
        CompareMem (Header, PONG_FAT_MAGIC, 8) != 0) { continue; }
    if (ReadUnaligned32 ((CONST UINT32 *)(Header + 8)) != 1 ||
        ReadUnaligned32 ((CONST UINT32 *)(Header + 12)) != PONG_FAT_HEADER_BYTES) { continue; }
    Size = ReadUnaligned64 ((CONST UINT64 *)(Header + 16));
    if (Size < 512 || Size % 512 != 0 || Size > Span - Index - PONG_FAT_HEADER_BYTES) { continue; }
    FatBytes = (UINTN)Size;
    Fat = Header + PONG_FAT_HEADER_BYTES;
    if (!ValidFatHeader (Fat, FatBytes)) { continue; }
    Status = gBS->CalculateCrc32 ((VOID *)Fat, FatBytes, &Crc);
    if (EFI_ERROR (Status) || Crc != ReadUnaligned32 ((CONST UINT32 *)(Header + 24))) { continue; }
    Status = PublishDisk (Fat, FatBytes, FatBytes, FALSE);
    // UniXNU connects controllers at application TPL before discovering config.
    DEBUG ((DEBUG_ERROR, "PONGMEM: FAT at initrd+0x%lx, %lu bytes, %r\n", (UINT64)Index, Size, Status));
    return Status;
  }
  return EFI_NOT_FOUND;
}

STATIC EFI_STATUS ProcessFdt (VOID *Fdt, BOOLEAN Show) {
  UINT64 Start, End;
  EFI_STATUS Status;
  if (Show) { Print (L"\r\nPONG INITRD: FDT at 0x%lx\r\n", (UINT64)(UINTN)Fdt); }
  Status = MakeReadable ((UINT64)(UINTN)Fdt, 40);
  if (EFI_ERROR (Status)) { return Status; }
  if (FdtCheckHeader (Fdt) != 0 || FdtTotalSize (Fdt) > SIZE_2MB) { return EFI_COMPROMISED_DATA; }
  Status = MakeReadable ((UINT64)(UINTN)Fdt, FdtTotalSize (Fdt));
  if (EFI_ERROR (Status)) { return Status; }
  if (!InitrdRange (Fdt, &Start, &End)) { return EFI_NOT_FOUND; }
  if (Show) { Print (L"PONG INITRD: source 0x%lx-0x%lx\r\n", Start, End); }
  Status = MakeReadable (Start, (UINTN)(End - Start));
  if (EFI_ERROR (Status)) { return Status; }
  return Publish (Start, End);
}

STATIC VOID EFIAPI ReadyToBoot (EFI_EVENT Event, VOID *Context) {
  EFI_STATUS Status;
  gBS->CloseEvent (Event);
  Status = ProcessFdt (mEntryFdt, TRUE);
  Print (L"PONG INITRD: %r\r\n", Status);
}

EFI_STATUS EFIAPI PongBootMemoryEntry (EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable) {
  EFI_HOB_GUID_TYPE *Hob;
  VOID *Fdt;
  UINT64 Address;
  EFI_EVENT Event;
  EFI_STATUS Status;
  Fdt = NULL;
  Hob = GetFirstGuidHob (&gSiliciumEntryArgHobGuid);
  if (Hob != NULL && GET_GUID_HOB_DATA_SIZE (Hob) >= sizeof (Address)) {
    CopyMem (&Address, GET_GUID_HOB_DATA (Hob), sizeof (Address));
    if (Address != 0 && Address <= MAX_UINTN && (Address & 3) == 0) {
      mEntryFdt = (VOID *)(UINTN)Address;
      return gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, ReadyToBoot, NULL, &gEfiEventReadyToBootGuid, &Event);
    }
  }
  // Standard configuration-table fallback also permits testing this exact DXE in QEMU.
  if (Fdt == NULL) { EfiGetSystemConfigurationTable (&gFdtTableGuid, &Fdt); }
  Status = Fdt == NULL ? EFI_NOT_FOUND : ProcessFdt (Fdt, FALSE);
  DEBUG ((DEBUG_ERROR, "PONGMEM: initrd: %r\n", Status));
  // A missing diagnostic payload must not break normal firmware boot.
  return EFI_SUCCESS;
}
