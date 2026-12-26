/*
 * PROJECT:     Orosi NTFS file system driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     FSCTL_QUERY_FILE_LAYOUT
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "ntfspch.h"
#include "layout.h"

#define NDEBUG
#include <debug.h>

/* Names of the attribute types, as $AttrDef and Windows spell them */
static
PCWSTR
NtfsLayoutTypeName(
    _In_ ULONG Type)
{
    switch (Type)
    {
        case TypeStandardInformation: return L"$STANDARD_INFORMATION";
        case TypeAttributeList: return L"$ATTRIBUTE_LIST";
        case TypeFileName: return L"$FILE_NAME";
        case TypeObjectId: return L"$OBJECT_ID";
        case TypeSecurityDescriptor: return L"$SECURITY_DESCRIPTOR";
        case TypeVolumeName: return L"$VOLUME_NAME";
        case TypeVolumeInformation: return L"$VOLUME_INFORMATION";
        case TypeData: return L"$DATA";
        case TypeIndexRoot: return L"$INDEX_ROOT";
        case TypeIndexAllocation: return L"$INDEX_ALLOCATION";
        case TypeBitmap: return L"$BITMAP";
        case TypeReparsePoint: return L"$REPARSE_POINT";
        case TypeEAInformation: return L"$EA_INFORMATION";
        case TypeEA: return L"$EA";
        case TypeLoggedUtilityStream: return L"$LOGGED_UTILITY_STREAM";
        default: return NULL;
    }
}

/* The metadata files whose streams Windows 11 reports as immovable */
static
BOOLEAN
NtfsLayoutImmovable(
    _In_ ULONGLONG FileReference)
{
    switch (FileReference & NTFS_LAYOUT_RECORD_MASK)
    {
        case _MFTMirr:
        case _LogFile:
        case _Volume:
        case _Bitmap:
        case _Boot:
        case _BadClus:
            return TRUE;
        default:
            return FALSE;
    }
}

typedef struct _NTFS_LAYOUT_WRITER
{
    PUCHAR Buffer;
    ULONG Capacity;
    ULONG Used;
    BOOLEAN Overflow;
} NTFS_LAYOUT_WRITER, *PNTFS_LAYOUT_WRITER;

/* Reserves an 8-aligned, zeroed piece of the output, or marks the writer full */
static
PVOID
NtfsLayoutReserve(
    _Inout_ PNTFS_LAYOUT_WRITER Writer,
    _In_ ULONG Length)
{
    ULONG Start = ALIGN_UP_BY(Writer->Used, 8);
    PVOID Piece;

    if (Writer->Overflow || Start > Writer->Capacity || Length > Writer->Capacity - Start)
    {
        Writer->Overflow = TRUE;
        return NULL;
    }
    Piece = Writer->Buffer + Start;
    RtlZeroMemory(Piece, Length);
    Writer->Used = Start + Length;
    return Piece;
}

/* Counts the runs of a mapping pairs array, stopping at the end of the attribute */
static
ULONG
NtfsLayoutCountRuns(
    _In_reads_bytes_(Length) PUCHAR Runs,
    _In_ ULONG Length)
{
    ULONG Offset = 0, Count = 0;

    while (Offset < Length && Runs[Offset] != 0)
    {
        ULONG Size = 1 + (Runs[Offset] & 0x0F) + (Runs[Offset] >> 4);

        /* A length or offset wider than 8 bytes is corrupt mapping pairs: the runs end there */
        if ((Runs[Offset] & 0x0F) > 8 || (Runs[Offset] >> 4) > 8 || Size > Length - Offset)
            break;
        Offset += Size;
        Count++;
    }
    return Count;
}

static
LONGLONG
NtfsLayoutReadSigned(
    _In_reads_bytes_(Bytes) PUCHAR Data,
    _In_ ULONG Bytes)
{
    LONGLONG Value = 0;
    ULONG i;

    for (i = 0; i < Bytes; i++)
        Value |= (LONGLONG)Data[i] << (8 * i);
    if (Bytes && Bytes < 8 && (Data[Bytes - 1] & 0x80))
        Value |= -1LL << (8 * Bytes);
    return Value;
}

/* Emits the extents of one nonresident attribute segment as a retrieval pointers buffer */
static
ULONG
NtfsLayoutWriteExtents(
    _Inout_ PNTFS_LAYOUT_WRITER Writer,
    _In_ PAttribute Attr,
    _In_ ULONG BytesPerCluster)
{
    PUCHAR Runs = (PUCHAR)Attr + Attr->NonResident.DataRunsOffset;
    ULONG RunsLength = Attr->Length - Attr->NonResident.DataRunsOffset;
    ULONG Count = NtfsLayoutCountRuns(Runs, RunsLength);
    PNTFS_STREAM_EXTENT_ENTRY Entry;
    ULONG Offset = 0, i, Start;
    LONGLONG Vcn = (LONGLONG)Attr->NonResident.FirstVCN, Lcn = 0;

    Entry = NtfsLayoutReserve(Writer, FIELD_OFFSET(NTFS_STREAM_EXTENT_ENTRY, Extents) +
                                      max(Count, 1) * sizeof(Entry->Extents[0]));
    if (!Entry)
        return 0;
    Start = (ULONG)((PUCHAR)Entry - Writer->Buffer);
    Entry->Flags = STREAM_EXTENT_ENTRY_AS_RETRIEVAL_POINTERS;
    /* The base segment holds every run only when it maps the whole allocation */
    if (Attr->NonResident.FirstVCN == 0 && BytesPerCluster &&
        (Attr->NonResident.LastVCN + 1) * BytesPerCluster >= Attr->NonResident.AllocatedSize)
    {
        Entry->Flags |= STREAM_EXTENT_ENTRY_ALL_EXTENTS;
    }
    Entry->ExtentCount = Count;
    Entry->StartingVcn = Vcn;
    for (i = 0; i < Count; i++)
    {
        ULONG LengthBytes = Runs[Offset] & 0x0F, LcnBytes = Runs[Offset] >> 4;
        LONGLONG Clusters = NtfsLayoutReadSigned(&Runs[Offset + 1], LengthBytes);

        Vcn += Clusters;
        Entry->Extents[i].NextVcn = Vcn;
        if (LcnBytes)
        {
            Lcn += NtfsLayoutReadSigned(&Runs[Offset + 1 + LengthBytes], LcnBytes);
            Entry->Extents[i].Lcn = Lcn;
        }
        else
        {
            /* A run without a cluster is sparse */
            Entry->Extents[i].Lcn = -1;
        }
        Offset += 1 + LengthBytes + LcnBytes;
    }
    return Start;
}

/* True when the attribute record lies inside the file record */
static
BOOLEAN
NtfsLayoutAttributeValid(
    _In_ PUCHAR Record,
    _In_ ULONG RecordLength,
    _In_ ULONG Offset)
{
    PAttribute Attr;

    if (Offset > RecordLength || RecordLength - Offset < FIELD_OFFSET(Attribute, Resident))
        return FALSE;
    Attr = (PAttribute)(Record + Offset);
    if (Attr->AttributeType == ATTR_END)
        return TRUE;
    if (Attr->Length < 0x18 || Attr->Length > RecordLength - Offset)
        return FALSE;
    if (Attr->NameLength && (ULONG)Attr->NameOffset + Attr->NameLength * sizeof(WCHAR) > Attr->Length)
        return FALSE;
    if (Attr->IsNonResident)
        return Attr->Length >= 0x40 && Attr->NonResident.DataRunsOffset <= Attr->Length;
    return (ULONG)Attr->Resident.DataOffset + Attr->Resident.DataLength <= Attr->Length;
}

typedef struct _NTFS_LAYOUT_QUERY
{
    ULONG Flags;
    ULONG BytesPerCluster;
    PNtfsMasterFileTable Mft;
    /* Scratch for full paths: a parent record and the path, built from its end */
    PUCHAR ParentRecord;
    PWCHAR Path;
} NTFS_LAYOUT_QUERY, *PNTFS_LAYOUT_QUERY;

/* Finds the long (non-DOS) name of a record: its parent and its characters */
static
BOOLEAN
NtfsLayoutFindLongName(
    _In_ PUCHAR Record,
    _In_ ULONG RecordLength,
    _Out_ PULONGLONG Parent,
    _Out_ PWCHAR *Name,
    _Out_ PULONG NameChars)
{
    PFileRecordHeader Header = (PFileRecordHeader)Record;
    ULONG Offset;

    for (Offset = Header->AttributeOffset;
         NtfsLayoutAttributeValid(Record, RecordLength, Offset);
         Offset += ((PAttribute)(Record + Offset))->Length)
    {
        PAttribute Attr = (PAttribute)(Record + Offset);
        PUCHAR Value;

        if (Attr->AttributeType == ATTR_END)
            break;
        if (Attr->AttributeType != TypeFileName || Attr->IsNonResident || Attr->Resident.DataLength < 0x42)
            continue;
        Value = (PUCHAR)Attr + Attr->Resident.DataOffset;
        if (Value[0x41] == NAME_TYPE_DOS || 0x42 + Value[0x40] * sizeof(WCHAR) > Attr->Resident.DataLength)
            continue;
        *Parent = *(PULONGLONG)Value;
        *Name = (PWCHAR)(Value + 0x42);
        *NameChars = Value[0x40];
        return TRUE;
    }
    return FALSE;
}

/*
 * Builds "\dir\...\name" for a name whose parent is given, by walking the parents' long
 * names up to the root. Returns the start of the path inside Query->Path, or NULL.
 */
static
PWCHAR
NtfsLayoutBuildPath(
    _In_ PNTFS_LAYOUT_QUERY Query,
    _In_ ULONGLONG Parent,
    _In_reads_(NameChars) PWCHAR Name,
    _In_ ULONG NameChars,
    _Out_ PULONG PathChars)
{
    PWCHAR End = Query->Path + NTFS_LAYOUT_PATH_CHARS, Start = End;
    ULONG Depth;

    if (NameChars + 1 > NTFS_LAYOUT_PATH_CHARS)
        return NULL;
    Start -= NameChars;
    RtlCopyMemory(Start, Name, NameChars * sizeof(WCHAR));
    *--Start = L'\\';
    for (Depth = 0; (Parent & NTFS_LAYOUT_RECORD_MASK) != _Root; Depth++)
    {
        ULONGLONG Returned, Next;
        ULONG RecordLength = NTFS_LAYOUT_RECORD_MAX, Chars;
        PWCHAR Component;

        if (Depth >= NTFS_LAYOUT_MAX_DEPTH ||
            !NT_SUCCESS(NtfsMasterFileTableReadFileRecord(Query->Mft, Parent & NTFS_LAYOUT_RECORD_MASK, &Returned,
                                                           Query->ParentRecord, &RecordLength)) ||
            (Returned & NTFS_LAYOUT_RECORD_MASK) != (Parent & NTFS_LAYOUT_RECORD_MASK) ||
            !NtfsLayoutFindLongName(Query->ParentRecord, RecordLength, &Next, &Component, &Chars) ||
            (ULONG)(Start - Query->Path) < Chars + 1)
        {
            return NULL;
        }
        Start -= Chars;
        RtlCopyMemory(Start, Component, Chars * sizeof(WCHAR));
        *--Start = L'\\';
        Parent = Next;
    }
    *PathChars = (ULONG)(End - Start);
    return Start;
}

/* Writes one file entry with its names, extra information and streams; FALSE when it does not fit */
static
BOOLEAN
NtfsLayoutWriteFile(
    _Inout_ PNTFS_LAYOUT_WRITER Writer,
    _In_ PNTFS_LAYOUT_QUERY Query,
    _In_ PUCHAR Record,
    _In_ ULONG RecordLength,
    _In_ ULONGLONG FileReference)
{
    PFileRecordHeader Header = (PFileRecordHeader)Record;
    PNTFS_FILE_LAYOUT_ENTRY File;
    ULONG FileStart, Offset, Phase, PreviousName = 0, PreviousStream = 0;

    File = NtfsLayoutReserve(Writer, sizeof(*File));
    if (!File)
        return FALSE;
    FileStart = (ULONG)((PUCHAR)File - Writer->Buffer);
    File->Version = FILE_LAYOUT_ENTRY_VERSION;
    File->FileReferenceNumber = FileReference;
    if (Header->Flags & FR_IS_DIRECTORY)
        File->FileAttributes |= FILE_ATTRIBUTE_DIRECTORY;

    /* As on Windows 11: the names, then the extra information, then the streams */
    for (Phase = 0; Phase < 3; Phase++)
    {
        for (Offset = Header->AttributeOffset;
             NtfsLayoutAttributeValid(Record, RecordLength, Offset);
             Offset += ((PAttribute)(Record + Offset))->Length)
        {
            PAttribute Attr = (PAttribute)(Record + Offset);
            PUCHAR Value = Attr->IsNonResident ? NULL : (PUCHAR)Attr + Attr->Resident.DataOffset;
            ULONG ValueLength = Attr->IsNonResident ? 0 : Attr->Resident.DataLength;

            if (Attr->AttributeType == ATTR_END)
                break;

            if (Phase == 0 && Attr->AttributeType == TypeStandardInformation && ValueLength >= 0x30)
                File->FileAttributes |= *(PULONG)(Value + 0x20) & ~FILE_ATTRIBUTE_DIRECTORY;

            if (Phase == 1 && Attr->AttributeType == TypeStandardInformation && ValueLength >= 0x30)
            {
                if ((Query->Flags & QUERY_FILE_LAYOUT_INCLUDE_EXTRA_INFO) && !File->ExtraInfoOffset)
                {
                    PNTFS_FILE_LAYOUT_INFO_ENTRY Info = NtfsLayoutReserve(Writer, sizeof(*Info));
                    File = (PNTFS_FILE_LAYOUT_ENTRY)(Writer->Buffer + FileStart);
                    if (!Info)
                        return FALSE;
                    RtlCopyMemory(&Info->BasicInformation.CreationTime, Value, 4 * sizeof(LONGLONG));
                    Info->BasicInformation.FileAttributes = *(PULONG)(Value + 0x20);
                    if (ValueLength >= 0x48)
                    {
                        Info->OwnerId = *(PULONG)(Value + 0x30);
                        Info->SecurityId = *(PULONG)(Value + 0x34);
                        Info->Usn = *(PLONGLONG)(Value + 0x40);
                    }
                    File->ExtraInfoOffset = (ULONG)((PUCHAR)Info - (PUCHAR)File);
                    File->ExtraInfoLength = NTFS_FILE_LAYOUT_INFO_LENGTH;
                }
            }

            if (Phase == 0 && Attr->AttributeType == TypeFileName && (Query->Flags & QUERY_FILE_LAYOUT_INCLUDE_NAMES) && ValueLength >= 0x42)
            {
                ULONG NameChars = Value[0x40];
                UCHAR Space = Value[0x41];
                PNTFS_FILE_LAYOUT_NAME_ENTRY Name;
                PWCHAR Text = (PWCHAR)(Value + 0x42);

                if (0x42 + NameChars * sizeof(WCHAR) > ValueLength)
                    continue;
                /* As on Windows 11, a name that is only the short name stays bare under full paths */
                if ((Query->Flags & QUERY_FILE_LAYOUT_INCLUDE_FULL_PATH_IN_NAMES) && Space != NAME_TYPE_DOS)
                {
                    ULONG PathChars;
                    PWCHAR Path;

                    /* The root directory is its own parent and is named by a lone separator */
                    if ((FileReference & NTFS_LAYOUT_RECORD_MASK) == _Root)
                    {
                        Path = Query->Path;
                        Path[0] = L'\\';
                        PathChars = 1;
                    }
                    else
                    {
                        Path = NtfsLayoutBuildPath(Query, *(PULONGLONG)Value, Text, NameChars, &PathChars);
                    }
                    if (Path)
                    {
                        Text = Path;
                        NameChars = PathChars;
                    }
                }
                Name = NtfsLayoutReserve(Writer, FIELD_OFFSET(NTFS_FILE_LAYOUT_NAME_ENTRY, FileName) + NameChars * sizeof(WCHAR));
                File = (PNTFS_FILE_LAYOUT_ENTRY)(Writer->Buffer + FileStart);
                if (!Name)
                    return FALSE;
                if (Space == NAME_TYPE_WIN32 || Space == NAME_TYPE_WIN32_AND_DOS)
                    Name->Flags |= FILE_LAYOUT_NAME_ENTRY_PRIMARY;
                if (Space == NAME_TYPE_DOS || Space == NAME_TYPE_WIN32_AND_DOS)
                    Name->Flags |= FILE_LAYOUT_NAME_ENTRY_DOS;
                Name->ParentFileReferenceNumber = *(PULONGLONG)Value;
                Name->FileNameLength = NameChars * sizeof(WCHAR);
                RtlCopyMemory(Name->FileName, Text, NameChars * sizeof(WCHAR));
                if (PreviousName)
                    ((PNTFS_FILE_LAYOUT_NAME_ENTRY)(Writer->Buffer + PreviousName))->NextNameOffset =
                        (ULONG)((PUCHAR)Name - (Writer->Buffer + PreviousName));
                else
                    File->FirstNameOffset = (ULONG)((PUCHAR)Name - (PUCHAR)File);
                PreviousName = (ULONG)((PUCHAR)Name - Writer->Buffer);
            }

            if (Phase == 2 && (Query->Flags & QUERY_FILE_LAYOUT_INCLUDE_STREAMS))
            {
                PCWSTR TypeName = NtfsLayoutTypeName(Attr->AttributeType);
                BOOLEAN Allocated = Attr->IsNonResident && Attr->NonResident.AllocatedSize != 0;
                BOOLEAN NoClusters = !Allocated ||
                                     ((Attr->Flags & (0x00FF | 0x8000)) && Attr->Length >= 0x48 &&
                                      Attr->NonResident.DataRunsOffset >= 0x48 && Attr->NonResident.CompressedDataSize == 0);
                BOOLEAN DefaultStream;
                ULONG TypeChars, IdChars;
                PNTFS_STREAM_LAYOUT_ENTRY Stream;
                ULONG StreamStart;

                /* Only the segment that starts the attribute describes the stream */
                if (!TypeName || (Attr->IsNonResident && Attr->NonResident.FirstVCN != 0))
                    continue;
                if (NoClusters && !(Query->Flags & QUERY_FILE_LAYOUT_INCLUDE_STREAMS_WITH_NO_CLUSTERS_ALLOCATED))
                    continue;
                TypeChars = (ULONG)wcslen(TypeName);
                /* As on Windows 11, the file's main stream (the unnamed data, the $I30 index allocation) has no identifier */
                DefaultStream = (Attr->AttributeType == TypeData && Attr->NameLength == 0) ||
                                (Attr->AttributeType == TypeIndexAllocation && Attr->NameLength == 4 &&
                                 RtlCompareMemory((PUCHAR)Attr + Attr->NameOffset, L"$I30", 4 * sizeof(WCHAR)) == 4 * sizeof(WCHAR));
                IdChars = DefaultStream ? 0 : 1 + Attr->NameLength + 1 + TypeChars;
                Stream = NtfsLayoutReserve(Writer, FIELD_OFFSET(NTFS_STREAM_LAYOUT_ENTRY, StreamIdentifier) + IdChars * sizeof(WCHAR));
                File = (PNTFS_FILE_LAYOUT_ENTRY)(Writer->Buffer + FileStart);
                if (!Stream)
                    return FALSE;
                StreamStart = (ULONG)((PUCHAR)Stream - Writer->Buffer);
                Stream->Version = STREAM_LAYOUT_ENTRY_VERSION;
                Stream->AttributeTypeCode = Attr->AttributeType;
                /* As on Windows 11, the attribute's flags come as file attributes: compressed 0x800, sparse 0x200 */
                if (Attr->Flags & 0x00FF)
                    Stream->AttributeFlags |= FILE_ATTRIBUTE_COMPRESSED;
                if (Attr->Flags & 0x4000)
                    Stream->AttributeFlags |= FILE_ATTRIBUTE_ENCRYPTED;
                if (Attr->Flags & 0x8000)
                    Stream->AttributeFlags |= FILE_ATTRIBUTE_SPARSE_FILE;
                if (Attr->IsNonResident)
                {
                    Stream->AllocationSize = (LONGLONG)Attr->NonResident.AllocatedSize;
                    Stream->EndOfFile = (LONGLONG)Attr->NonResident.DataSize;
                }
                else
                {
                    Stream->Flags |= STREAM_LAYOUT_ENTRY_RESIDENT;
                    Stream->AllocationSize = ALIGN_UP_BY(ValueLength, 8);
                    Stream->EndOfFile = ValueLength;
                }
                if (NoClusters)
                    Stream->Flags |= STREAM_LAYOUT_ENTRY_NO_CLUSTERS_ALLOCATED;
                if (NtfsLayoutImmovable(FileReference))
                    Stream->Flags |= STREAM_LAYOUT_ENTRY_IMMOVABLE;
                /* ":name:$TYPE", the name empty for an unnamed attribute */
                Stream->StreamIdentifierLength = IdChars * sizeof(WCHAR);
                if (!DefaultStream)
                {
                    Stream->StreamIdentifier[0] = L':';
                    RtlCopyMemory(&Stream->StreamIdentifier[1], (PUCHAR)Attr + Attr->NameOffset, Attr->NameLength * sizeof(WCHAR));
                    Stream->StreamIdentifier[1 + Attr->NameLength] = L':';
                    RtlCopyMemory(&Stream->StreamIdentifier[2 + Attr->NameLength], TypeName, TypeChars * sizeof(WCHAR));
                }
                /* As on Windows 11, a data stream carries its valid data length only when the data selection is asked too */
                if (Attr->AttributeType == TypeData &&
                    (Query->Flags & QUERY_FILE_LAYOUT_INCLUDE_STREAM_INFORMATION) &&
                    (Query->Flags & QUERY_FILE_LAYOUT_INCLUDE_STREAM_INFORMATION_FOR_DATA_ATTRIBUTE))
                {
                    PNTFS_STREAM_INFORMATION_ENTRY Info = NtfsLayoutReserve(Writer, sizeof(*Info));
                    File = (PNTFS_FILE_LAYOUT_ENTRY)(Writer->Buffer + FileStart);
                    if (!Info)
                        return FALSE;
                    Stream = (PNTFS_STREAM_LAYOUT_ENTRY)(Writer->Buffer + StreamStart);
                    Info->Version = NTFS_STREAM_INFORMATION_VERSION;
                    Info->DataStream.Length = sizeof(*Info);
                    Info->DataStream.Vdl = Attr->IsNonResident ? Attr->NonResident.InitalizedDataSize : ValueLength;
                    Stream->Flags |= STREAM_LAYOUT_ENTRY_HAS_INFORMATION;
                    Stream->StreamInformationOffset = (ULONG)((PUCHAR)Info - (PUCHAR)Stream);
                }

                if (Allocated && (Query->Flags & QUERY_FILE_LAYOUT_INCLUDE_EXTENTS))
                {
                    ULONG ExtentStart = NtfsLayoutWriteExtents(Writer, Attr, Query->BytesPerCluster);
                    if (!ExtentStart)
                        return FALSE;
                    ((PNTFS_STREAM_LAYOUT_ENTRY)(Writer->Buffer + StreamStart))->ExtentInformationOffset = ExtentStart - StreamStart;
                }
                File = (PNTFS_FILE_LAYOUT_ENTRY)(Writer->Buffer + FileStart);
                if (PreviousStream)
                    ((PNTFS_STREAM_LAYOUT_ENTRY)(Writer->Buffer + PreviousStream))->NextStreamOffset = StreamStart - PreviousStream;
                else
                    File->FirstStreamOffset = StreamStart - FileStart;
                PreviousStream = StreamStart;
            }
        }
    }
    /* Each entry ends 8-aligned, the last one too */
    NtfsLayoutReserve(Writer, 0);
    return !Writer->Overflow;
}

/* The next record number a FILEID filter admits at or after Next, or MAXULONGLONG */
static
ULONGLONG
NtfsLayoutNextInFilter(
    _In_ PNTFS_FILE_REFERENCE_RANGE Ranges,
    _In_ ULONG RangeCount,
    _In_ ULONGLONG Next)
{
    ULONGLONG Best = MAXULONGLONG;
    ULONG i;

    if (!RangeCount)
        return Next;
    for (i = 0; i < RangeCount; i++)
    {
        ULONGLONG First = Ranges[i].StartingFileReferenceNumber & NTFS_LAYOUT_RECORD_MASK;
        ULONGLONG Last = Ranges[i].EndingFileReferenceNumber & NTFS_LAYOUT_RECORD_MASK;

        if (Last < Next || First > Last)
            continue;
        Best = min(Best, max(First, Next));
    }
    return Best;
}

NTSTATUS
NtfsQueryFileLayout(
    _In_ PDEVICE_OBJECT VolumeDeviceObject,
    _Inout_ PIRP Irp,
    _In_ PIO_STACK_LOCATION IrpSp)
{
    PVolumeContextBlock VolCB = VolumeDeviceObject ? (PVolumeContextBlock)VolumeDeviceObject->DeviceExtension : NULL;
    PFileContextBlock FileCB = NtfsGetFileContext(IrpSp->FileObject);
    PVOID InputBuffer = IrpSp->Parameters.FileSystemControl.Type3InputBuffer;
    ULONG InputLength = IrpSp->Parameters.FileSystemControl.InputBufferLength;
    ULONG OutputLength = IrpSp->Parameters.FileSystemControl.OutputBufferLength;
    PUCHAR Output = Irp->UserBuffer;
    NTFS_QUERY_FILE_LAYOUT_INPUT Input;
    PNTFS_FILE_REFERENCE_RANGE Ranges = NULL;
    NTFS_LAYOUT_WRITER Writer = { NULL, 0, 0, FALSE };
    NTFS_LAYOUT_QUERY Query = { 0 };
    NtfsVolumeInformation Volume;
    PNTFS_QUERY_FILE_LAYOUT_OUTPUT Header;
    PNtfsMasterFileTable Mft;
    PUCHAR Record = NULL;
    ULONGLONG Next = 0, RecordCount = 0;
    ULONG Count = 0, PreviousFile = 0, RangeCount = 0;
    NTSTATUS Status = STATUS_SUCCESS;

    Irp->IoStatus.Information = 0;
    if (!VolCB || !VolCB->DiskVolume || !FileCB)
        return STATUS_INVALID_PARAMETER;
    /* As on Windows 11, the scan is asked of the volume; a directory, the root too, is refused */
    if (!FileCB->IsVolumeOpen)
        return STATUS_INVALID_PARAMETER;
    /* The scan names every file on the volume: it needs data access to the volume or the manage volume privilege */
    if (!(FileCB->DesiredAccess & (FILE_READ_DATA | FILE_WRITE_DATA)) && !FileCB->ManageVolumeAccess)
        return STATUS_ACCESS_DENIED;
    if (!InputBuffer || InputLength < FIELD_OFFSET(NTFS_QUERY_FILE_LAYOUT_INPUT, Filter))
        return STATUS_INVALID_PARAMETER;
    if (!Output || !OutputLength)
        return STATUS_INVALID_PARAMETER;
    if (OutputLength < sizeof(NTFS_QUERY_FILE_LAYOUT_OUTPUT))
        return STATUS_BUFFER_TOO_SMALL;

    _SEH2_TRY
    {
        if (Irp->RequestorMode != KernelMode)
            ProbeForRead(InputBuffer, InputLength, sizeof(UCHAR));
        RtlCopyMemory(&Input, InputBuffer, FIELD_OFFSET(NTFS_QUERY_FILE_LAYOUT_INPUT, Filter));
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;
    if (!NT_SUCCESS(Status))
        return Status;

    /* Windows 11 ignores flag bits it does not know */
    if (Input.FilterType == QUERY_FILE_LAYOUT_FILTER_TYPE_FILEID && Input.FilterEntryCount)
    {
        ULONG Bytes;

        if (Input.FilterEntryCount > NTFS_LAYOUT_MAX_RANGES)
            return STATUS_INVALID_PARAMETER;
        Bytes = Input.FilterEntryCount * sizeof(NTFS_FILE_REFERENCE_RANGE);
        if (InputLength - FIELD_OFFSET(NTFS_QUERY_FILE_LAYOUT_INPUT, Filter) < Bytes)
            return STATUS_INVALID_PARAMETER;
        Ranges = ExAllocatePoolWithTag(PagedPool, Bytes, TAG_NTFS);
        if (!Ranges)
            return STATUS_INSUFFICIENT_RESOURCES;
        _SEH2_TRY
        {
            RtlCopyMemory(Ranges, (PUCHAR)InputBuffer + FIELD_OFFSET(NTFS_QUERY_FILE_LAYOUT_INPUT, Filter), Bytes);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
        if (!NT_SUCCESS(Status))
            goto Done;
        RangeCount = Input.FilterEntryCount;
    }
    else if (Input.FilterType != QUERY_FILE_LAYOUT_FILTER_TYPE_NONE)
    {
        /* Cluster and storage reserve filters are not answered yet */
        return Input.FilterType < QUERY_FILE_LAYOUT_NUM_FILTER_TYPES ? STATUS_NOT_SUPPORTED : STATUS_INVALID_PARAMETER;
    }

    Query.Flags = Input.Flags;
    if (Query.Flags & QUERY_FILE_LAYOUT_INCLUDE_FULL_PATH_IN_NAMES)
    {
        Query.ParentRecord = ExAllocatePoolWithTag(PagedPool, NTFS_LAYOUT_RECORD_MAX, TAG_NTFS);
        Query.Path = ExAllocatePoolWithTag(PagedPool, NTFS_LAYOUT_PATH_CHARS * sizeof(WCHAR), TAG_NTFS);
        if (!Query.ParentRecord || !Query.Path)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
            goto Done;
        }
    }
    Writer.Capacity = min(OutputLength, (ULONG)NTFS_LAYOUT_STAGING_MAX);
    Writer.Buffer = ExAllocatePoolWithTag(PagedPool, Writer.Capacity, TAG_NTFS);
    Record = ExAllocatePoolWithTag(PagedPool, NTFS_LAYOUT_RECORD_MAX, TAG_NTFS);
    if (!Writer.Buffer || !Record)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Done;
    }
    Header = NtfsLayoutReserve(&Writer, sizeof(*Header));

    KeEnterCriticalRegion();
    NtfsAcquireMetadata(VolCB);
    Status = NtfsVolumeQueryInformation(VolCB->DiskVolume, &Volume);
    Mft = NtfsVolumeGetMft(VolCB->DiskVolume);
    if (NT_SUCCESS(Status) && (!Mft || !Volume.BytesPerFileRecordSegment))
        Status = STATUS_INVALID_DEVICE_STATE;
    if (NT_SUCCESS(Status))
    {
        Query.BytesPerCluster = Volume.BytesPerCluster;
        Query.Mft = Mft;
        RecordCount = Volume.MftValidDataLength / Volume.BytesPerFileRecordSegment;
        /* The cursor belongs to the handle; a restart or a first call starts over */
        if ((Input.Flags & QUERY_FILE_LAYOUT_RESTART) || !FileCB->LayoutStarted)
        {
            FileCB->LayoutNextRecord = 0;
            FileCB->LayoutStarted = TRUE;
        }
        for (Next = NtfsLayoutNextInFilter(Ranges, RangeCount, FileCB->LayoutNextRecord);
             Next < RecordCount;
             Next = NtfsLayoutNextInFilter(Ranges, RangeCount, Next + 1))
        {
            ULONGLONG Returned;
            ULONG RecordLength = NTFS_LAYOUT_RECORD_MAX;
            PFileRecordHeader RecordHeader;
            ULONG Mark;
            NTSTATUS ReadStatus;

            ReadStatus = NtfsMasterFileTableReadFileRecord(Mft, Next, &Returned, Record, &RecordLength);
            /* The read answers with the nearest in-use record at or below the one asked */
            if (!NT_SUCCESS(ReadStatus) || (Returned & NTFS_LAYOUT_RECORD_MASK) != Next)
                continue;
            RecordHeader = (PFileRecordHeader)Record;
            if (RecordLength < sizeof(FileRecordHeader) || !(RecordHeader->Flags & FR_IN_USE) ||
                RecordHeader->BaseFileRecord != 0)
            {
                continue;
            }
            Mark = Writer.Used;
            if (!NtfsLayoutWriteFile(&Writer, &Query, Record, RecordLength,
                                     Next | ((ULONGLONG)RecordHeader->SequenceNumber << 48)))
            {
                Writer.Used = Mark;
                Writer.Overflow = FALSE;
                break;
            }
            Mark = ALIGN_UP_BY(Mark, 8);
            if (PreviousFile)
                ((PNTFS_FILE_LAYOUT_ENTRY)(Writer.Buffer + PreviousFile))->NextFileOffset = Mark - PreviousFile;
            else
                Header->FirstFileOffset = Mark;
            PreviousFile = Mark;
            Count++;
        }
        FileCB->LayoutNextRecord = Next;
    }
    NtfsReleaseMetadata(VolCB);
    KeLeaveCriticalRegion();
    if (!NT_SUCCESS(Status))
        goto Done;

    if (Count == 0)
    {
        /* Nothing left, or not even one file fits */
        Status = (Next >= RecordCount) ? STATUS_END_OF_FILE : STATUS_BUFFER_TOO_SMALL;
        goto Done;
    }
    Header->FileEntryCount = Count;
    Header->Flags = QUERY_FILE_LAYOUT_SINGLE_INSTANCED;

    _SEH2_TRY
    {
        if (Irp->RequestorMode != KernelMode)
            ProbeForWrite(Output, Writer.Used, sizeof(UCHAR));
        RtlCopyMemory(Output, Writer.Buffer, Writer.Used);
        Irp->IoStatus.Information = Writer.Used;
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;

Done:
    if (Query.Path)
        ExFreePoolWithTag(Query.Path, TAG_NTFS);
    if (Query.ParentRecord)
        ExFreePoolWithTag(Query.ParentRecord, TAG_NTFS);
    if (Record)
        ExFreePoolWithTag(Record, TAG_NTFS);
    if (Writer.Buffer)
        ExFreePoolWithTag(Writer.Buffer, TAG_NTFS);
    if (Ranges)
        ExFreePoolWithTag(Ranges, TAG_NTFS);
    return Status;
}
