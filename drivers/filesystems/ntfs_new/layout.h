/*
 * PROJECT:     Orosi NTFS file system driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     FSCTL_QUERY_FILE_LAYOUT structures and limits
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#pragma once

/* Layouts as documented for winioctl.h; private names so any SDK builds */
#ifndef FSCTL_QUERY_FILE_LAYOUT
#define FSCTL_QUERY_FILE_LAYOUT CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 157, METHOD_NEITHER, FILE_ANY_ACCESS)
#endif

#define QUERY_FILE_LAYOUT_RESTART                                    0x00000001
#define QUERY_FILE_LAYOUT_INCLUDE_NAMES                              0x00000002
#define QUERY_FILE_LAYOUT_INCLUDE_STREAMS                            0x00000004
#define QUERY_FILE_LAYOUT_INCLUDE_EXTENTS                            0x00000008
#define QUERY_FILE_LAYOUT_INCLUDE_EXTRA_INFO                         0x00000010
#define QUERY_FILE_LAYOUT_INCLUDE_STREAMS_WITH_NO_CLUSTERS_ALLOCATED 0x00000020
#define QUERY_FILE_LAYOUT_INCLUDE_FULL_PATH_IN_NAMES                 0x00000040
#define QUERY_FILE_LAYOUT_INCLUDE_STREAM_INFORMATION                 0x00000080
#define QUERY_FILE_LAYOUT_INCLUDE_STREAM_INFORMATION_FOR_DATA_ATTRIBUTE 0x00002000

/* Output flag: every file is reported once */
#define QUERY_FILE_LAYOUT_SINGLE_INSTANCED 0x00000001

#define QUERY_FILE_LAYOUT_FILTER_TYPE_NONE     0
#define QUERY_FILE_LAYOUT_FILTER_TYPE_CLUSTERS 1
#define QUERY_FILE_LAYOUT_FILTER_TYPE_FILEID   2
#define QUERY_FILE_LAYOUT_NUM_FILTER_TYPES     4

#define FILE_LAYOUT_ENTRY_VERSION       0x1
#define STREAM_LAYOUT_ENTRY_VERSION     0x1

#define FILE_LAYOUT_NAME_ENTRY_PRIMARY  0x00000001
#define FILE_LAYOUT_NAME_ENTRY_DOS      0x00000002

#define STREAM_LAYOUT_ENTRY_IMMOVABLE             0x00000001
#define STREAM_LAYOUT_ENTRY_RESIDENT              0x00000004
#define STREAM_LAYOUT_ENTRY_NO_CLUSTERS_ALLOCATED 0x00000008
#define STREAM_LAYOUT_ENTRY_HAS_INFORMATION       0x00000010

#define STREAM_EXTENT_ENTRY_AS_RETRIEVAL_POINTERS 0x00000001
#define STREAM_EXTENT_ENTRY_ALL_EXTENTS           0x00000002

typedef struct _NTFS_FILE_REFERENCE_RANGE
{
    ULONGLONG StartingFileReferenceNumber;
    ULONGLONG EndingFileReferenceNumber;
} NTFS_FILE_REFERENCE_RANGE, *PNTFS_FILE_REFERENCE_RANGE;

typedef struct _NTFS_QUERY_FILE_LAYOUT_INPUT
{
    ULONG FilterEntryCount;
    ULONG Flags;
    ULONG FilterType;
    ULONG Reserved;
    NTFS_FILE_REFERENCE_RANGE Filter[1];
} NTFS_QUERY_FILE_LAYOUT_INPUT, *PNTFS_QUERY_FILE_LAYOUT_INPUT;

typedef struct _NTFS_QUERY_FILE_LAYOUT_OUTPUT
{
    ULONG FileEntryCount;
    ULONG FirstFileOffset;
    ULONG Flags;
    ULONG Reserved;
} NTFS_QUERY_FILE_LAYOUT_OUTPUT, *PNTFS_QUERY_FILE_LAYOUT_OUTPUT;

typedef struct _NTFS_FILE_LAYOUT_ENTRY
{
    ULONG Version;
    ULONG NextFileOffset;
    ULONG Flags;
    ULONG FileAttributes;
    ULONGLONG FileReferenceNumber;
    ULONG FirstNameOffset;
    ULONG FirstStreamOffset;
    ULONG ExtraInfoOffset;
    ULONG ExtraInfoLength;
} NTFS_FILE_LAYOUT_ENTRY, *PNTFS_FILE_LAYOUT_ENTRY;

typedef struct _NTFS_FILE_LAYOUT_NAME_ENTRY
{
    ULONG NextNameOffset;
    ULONG Flags;
    ULONGLONG ParentFileReferenceNumber;
    ULONG FileNameLength;
    ULONG Reserved;
    WCHAR FileName[1];
} NTFS_FILE_LAYOUT_NAME_ENTRY, *PNTFS_FILE_LAYOUT_NAME_ENTRY;

typedef struct _NTFS_FILE_LAYOUT_INFO_ENTRY
{
    struct
    {
        LONGLONG CreationTime;
        LONGLONG LastAccessTime;
        LONGLONG LastWriteTime;
        LONGLONG ChangeTime;
        ULONG FileAttributes;
    } BasicInformation;
    ULONG OwnerId;
    ULONG SecurityId;
    LONGLONG Usn;
    ULONG StorageReserveId;
} NTFS_FILE_LAYOUT_INFO_ENTRY, *PNTFS_FILE_LAYOUT_INFO_ENTRY;

/* The length reported for it ends at its last member, without the tail padding */
#define NTFS_FILE_LAYOUT_INFO_LENGTH (FIELD_OFFSET(NTFS_FILE_LAYOUT_INFO_ENTRY, StorageReserveId) + sizeof(ULONG))

typedef struct _NTFS_STREAM_LAYOUT_ENTRY
{
    ULONG Version;
    ULONG NextStreamOffset;
    ULONG Flags;
    ULONG ExtentInformationOffset;
    LONGLONG AllocationSize;
    LONGLONG EndOfFile;
    ULONG StreamInformationOffset;
    ULONG AttributeTypeCode;
    ULONG AttributeFlags;
    ULONG StreamIdentifierLength;
    WCHAR StreamIdentifier[1];
} NTFS_STREAM_LAYOUT_ENTRY, *PNTFS_STREAM_LAYOUT_ENTRY;

/* STREAM_INFORMATION_ENTRY with its data stream member; Length counts the whole entry */
#define NTFS_STREAM_INFORMATION_VERSION 1
typedef struct _NTFS_STREAM_INFORMATION_ENTRY
{
    ULONG Version;
    ULONG Flags;
    struct
    {
        USHORT Length;
        USHORT Flags;
        ULONG Reserved;
        ULONGLONG Vdl;
    } DataStream;
} NTFS_STREAM_INFORMATION_ENTRY, *PNTFS_STREAM_INFORMATION_ENTRY;

/* STREAM_EXTENT_ENTRY carrying a RETRIEVAL_POINTERS_BUFFER, which is 8-aligned */
typedef struct _NTFS_STREAM_EXTENT_ENTRY
{
    ULONG Flags;
    ULONG Padding;
    ULONG ExtentCount;
    ULONG Padding2;
    LONGLONG StartingVcn;
    struct
    {
        LONGLONG NextVcn;
        LONGLONG Lcn;
    } Extents[1];
} NTFS_STREAM_EXTENT_ENTRY, *PNTFS_STREAM_EXTENT_ENTRY;

#define NTFS_LAYOUT_RECORD_MASK  0x0000FFFFFFFFFFFFULL
#define NTFS_LAYOUT_RECORD_MAX   4096
#define NTFS_LAYOUT_STAGING_MAX  (1024 * 1024)
#define NTFS_LAYOUT_MAX_RANGES   1024
#define NTFS_LAYOUT_PATH_CHARS   32768
#define NTFS_LAYOUT_MAX_DEPTH    1024

NTSTATUS
NtfsQueryFileLayout(
    _In_ PDEVICE_OBJECT VolumeDeviceObject,
    _Inout_ PIRP Irp,
    _In_ PIO_STACK_LOCATION IrpSp);
