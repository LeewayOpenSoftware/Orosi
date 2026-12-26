/*
 * PROJECT:     Orosi NTFS file system driver
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     FSCTL_FIND_FILES_BY_SID: names under a directory charged to a SID's quota owner id
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "ntfspch.h"
#include "findsid.h"

/* Each answer is a FILE_NAME_INFORMATION: the length of the name, then the name; entries are 8-aligned */
typedef struct _NTFS_FIND_BY_SID_OUTPUT
{
    ULONG FileNameLength;
    WCHAR FileName[1];
} NTFS_FIND_BY_SID_OUTPUT, *PNTFS_FIND_BY_SID_OUTPUT;

#define NTFS_FIND_SID_INPUT_HEADER sizeof(ULONG)
#define NTFS_FIND_SID_RECORD_MAX   4096
#define NTFS_FIND_SID_RECORD_MASK  0x0000FFFFFFFFFFFFULL
#define NTFS_FIND_SID_PATH_CHARS   32768
#define NTFS_FIND_SID_MAX_DEPTH    1024
#define NTFS_FIND_SID_STAGING_MAX  (64 * 1024)

/* Quota record flags kept in the defaults entry ($Q owner id 1) */
#define NTFS_QUOTA_DEFAULTS_ID            1
#define NTFS_QUOTA_FLAG_TRACKING_ENABLED  0x00000010

/* Reads one in-use file record; FALSE when the record asked for is not the one returned */
static
BOOLEAN
NtfsFindSidReadRecord(
    _In_ PNtfsMasterFileTable Mft,
    _In_ ULONGLONG FileReference,
    _Out_writes_bytes_(NTFS_FIND_SID_RECORD_MAX) PUCHAR Record,
    _Out_ PULONG RecordLength)
{
    ULONGLONG Returned;

    *RecordLength = NTFS_FIND_SID_RECORD_MAX;
    return NT_SUCCESS(NtfsMasterFileTableReadFileRecord(Mft, FileReference & NTFS_FIND_SID_RECORD_MASK, &Returned,
                                                        Record, RecordLength)) &&
           (Returned & NTFS_FIND_SID_RECORD_MASK) == (FileReference & NTFS_FIND_SID_RECORD_MASK);
}

/* Finds a resident attribute of a type and name in a record; returns its value or NULL */
static
PUCHAR
NtfsFindSidResidentValue(
    _In_ PUCHAR Record,
    _In_ ULONG RecordLength,
    _In_ ULONG Type,
    _In_opt_ PCWSTR Name,
    _Out_ PULONG ValueLength)
{
    PFileRecordHeader Header = (PFileRecordHeader)Record;
    ULONG Offset = Header->AttributeOffset, NameChars = Name ? (ULONG)wcslen(Name) : 0;

    while (Offset <= RecordLength && RecordLength - Offset >= FIELD_OFFSET(Attribute, Resident))
    {
        PAttribute Attr = (PAttribute)(Record + Offset);

        if (Attr->AttributeType == ATTR_END || Attr->Length < 0x18 || Attr->Length > RecordLength - Offset)
            break;
        if (Attr->AttributeType == Type && !Attr->IsNonResident && Attr->NameLength == NameChars &&
            (ULONG)Attr->NameOffset + NameChars * sizeof(WCHAR) <= Attr->Length &&
            (ULONG)Attr->Resident.DataOffset + Attr->Resident.DataLength <= Attr->Length &&
            (!NameChars || !_wcsnicmp((PWCHAR)((PUCHAR)Attr + Attr->NameOffset), Name, NameChars)))
        {
            *ValueLength = Attr->Resident.DataLength;
            return (PUCHAR)Attr + Attr->Resident.DataOffset;
        }
        Offset += Attr->Length;
    }
    return NULL;
}

/* Finds the entry with this key in a resident index root value; returns its data or NULL */
static
PUCHAR
NtfsFindSidIndexData(
    _In_reads_bytes_(RootLength) PUCHAR Root,
    _In_ ULONG RootLength,
    _In_reads_bytes_(KeyLength) PVOID Key,
    _In_ ULONG KeyLength,
    _Out_ PULONG DataLength)
{
    ULONG Offset, End;

    /* INDEX_ROOT: 16 bytes, then the index header, whose offsets count from itself */
    if (RootLength < 0x20)
        return NULL;
    Offset = 0x10 + *(PULONG)(Root + 0x10);
    End = min(RootLength, 0x10 + *(PULONG)(Root + 0x14));
    while (Offset < End && End - Offset >= 0x10)
    {
        PUCHAR Entry = Root + Offset;
        USHORT DataOffset = *(PUSHORT)Entry, EntryDataLength = *(PUSHORT)(Entry + 2);
        USHORT Length = *(PUSHORT)(Entry + 8), EntryKeyLength = *(PUSHORT)(Entry + 10), Flags = *(PUSHORT)(Entry + 12);

        if ((Flags & 2) || Length < 0x10 || Length > End - Offset)
            break;
        if (EntryKeyLength == KeyLength && 0x10 + KeyLength <= Length && RtlEqualMemory(Entry + 0x10, Key, KeyLength) &&
            (ULONG)DataOffset + EntryDataLength <= Length)
        {
            *DataLength = EntryDataLength;
            return Entry + DataOffset;
        }
        Offset += Length;
    }
    return NULL;
}

/*
 * Reads $Extend\$Quota into Record. Its $Q index keeps the volume's quota flags in the defaults
 * entry and its $O index maps a SID to its owner id. Entries are read from the index roots.
 */
static
BOOLEAN
NtfsFindSidReadQuota(
    _In_ PNtfsMasterFileTable Mft,
    _Out_writes_bytes_(NTFS_FIND_SID_RECORD_MAX) PUCHAR Record,
    _Out_ PULONG RecordLength)
{
    PNtfsFileRecord Quota = NULL;
    ULONGLONG Number;

    if (!NT_SUCCESS(NtfsMasterFileTableGetFileRecordFromQuery(Mft, L"\\$Extend\\$Quota", &Quota)) || !Quota)
        return FALSE;
    Number = NtfsFileRecordGetNumber(Quota);
    NtfsFileRecordDestroy(Quota);
    return NtfsFindSidReadRecord(Mft, Number, Record, RecordLength);
}

/* TRUE when the volume tracks quotas: Windows 11 answers every SID with no quota entry otherwise */
static
BOOLEAN
NtfsFindSidQuotaTracked(
    _In_ PUCHAR Record,
    _In_ ULONG RecordLength)
{
    ULONG RootLength, DataLength, Id = NTFS_QUOTA_DEFAULTS_ID;
    PUCHAR Root = NtfsFindSidResidentValue(Record, RecordLength, TypeIndexRoot, L"$Q", &RootLength);
    PUCHAR Data = Root ? NtfsFindSidIndexData(Root, RootLength, &Id, sizeof(Id), &DataLength) : NULL;

    /* The quota record: version, then flags */
    return Data && DataLength >= 8 && (*(PULONG)(Data + 4) & NTFS_QUOTA_FLAG_TRACKING_ENABLED);
}

/* Quota record flags of $Q entries and the FILE_VC_* control flags they answer as */
#define NTFS_QUOTA_FLAG_ENFORCEMENT_ENABLED 0x00000020
#define NTFS_QUOTA_FLAG_TRACKING_REQUESTED  0x00000040
#define NTFS_QUOTA_FLAG_LOG_THRESHOLD       0x00000080
#define NTFS_QUOTA_FLAG_LOG_LIMIT           0x00000100
#define NTFS_QUOTA_FLAG_OUT_OF_DATE         0x00000200

/* The defaults entry: version, flags, bytes used, change time, the default threshold and limit, exceeded time */
#define NTFS_QUOTA_DEFAULTS_CHANGE_TIME   0x10
#define NTFS_QUOTA_DEFAULTS_THRESHOLD     0x18
#define NTFS_QUOTA_DEFAULTS_LIMIT         0x20
#define NTFS_QUOTA_DEFAULTS_LENGTH        0x30
#define NTFS_QUOTA_RECORD_VERSION         2
#define NTFS_QUOTA_FLAG_DEFAULT_LIMITS    0x00000001

/* The quota flags a caller sets; the others are the volume's own state */
#define NTFS_QUOTA_FLAGS_SETTABLE (NTFS_QUOTA_FLAG_TRACKING_ENABLED | NTFS_QUOTA_FLAG_ENFORCEMENT_ENABLED | \
                                   NTFS_QUOTA_FLAG_LOG_THRESHOLD | NTFS_QUOTA_FLAG_LOG_LIMIT)

/*
 * Copies the defaults entry into Defaults. Without one, Defaults holds a record with quotas off and no
 * default limits, which is how the volume answers. Call with the metadata held.
 */
static
VOID
NtfsReadQuotaDefaults(
    _In_ PVolumeContextBlock VolCB,
    _In_ PUCHAR Record,
    _Out_writes_bytes_(NTFS_QUOTA_DEFAULTS_LENGTH) PUCHAR Defaults)
{
    ULONG RecordLength, RootLength, DataLength = 0, Id = NTFS_QUOTA_DEFAULTS_ID;
    PUCHAR Root, Data = NULL;

    RtlZeroMemory(Defaults, NTFS_QUOTA_DEFAULTS_LENGTH);
    *(PULONG)Defaults = NTFS_QUOTA_RECORD_VERSION;
    *(PULONG)(Defaults + 4) = NTFS_QUOTA_FLAG_DEFAULT_LIMITS;
    *(PLONGLONG)(Defaults + NTFS_QUOTA_DEFAULTS_THRESHOLD) = -1;
    *(PLONGLONG)(Defaults + NTFS_QUOTA_DEFAULTS_LIMIT) = -1;
    if (!NtfsFindSidReadQuota(NtfsVolumeGetMft(VolCB->DiskVolume), Record, &RecordLength))
        return;
    Root = NtfsFindSidResidentValue(Record, RecordLength, TypeIndexRoot, L"$Q", &RootLength);
    Data = Root ? NtfsFindSidIndexData(Root, RootLength, &Id, sizeof(Id), &DataLength) : NULL;
    if (Data && DataLength >= NTFS_QUOTA_DEFAULTS_LIMIT + sizeof(LONGLONG))
        RtlCopyMemory(Defaults, Data, min(DataLength, (ULONG)NTFS_QUOTA_DEFAULTS_LENGTH));
}

/* FileFsControlInformation from the quota defaults entry of $Extend\$Quota */
NTSTATUS
NtfsQueryQuotaControl(
    _In_ PDEVICE_OBJECT VolumeDeviceObject,
    _Out_ PFILE_FS_CONTROL_INFORMATION Info,
    _Inout_ PULONG Length)
{
    PVolumeContextBlock VolCB = (PVolumeContextBlock)VolumeDeviceObject->DeviceExtension;
    UCHAR Defaults[NTFS_QUOTA_DEFAULTS_LENGTH];
    PUCHAR Record;
    ULONG Flags;

    if (*Length < sizeof(FILE_FS_CONTROL_INFORMATION))
        return STATUS_INFO_LENGTH_MISMATCH;
    if (!VolCB || !VolCB->DiskVolume)
        return STATUS_INVALID_PARAMETER;
    Record = ExAllocatePoolWithTag(PagedPool, NTFS_FIND_SID_RECORD_MAX, TAG_NTFS);
    if (!Record)
        return STATUS_INSUFFICIENT_RESOURCES;

    KeEnterCriticalRegion();
    NtfsAcquireMetadata(VolCB);
    NtfsReadQuotaDefaults(VolCB, Record, Defaults);
    NtfsReleaseMetadata(VolCB);
    KeLeaveCriticalRegion();
    ExFreePoolWithTag(Record, TAG_NTFS);

    RtlZeroMemory(Info, sizeof(*Info));
    Flags = *(PULONG)(Defaults + 4);
    Info->DefaultQuotaThreshold.QuadPart = *(PLONGLONG)(Defaults + NTFS_QUOTA_DEFAULTS_THRESHOLD);
    Info->DefaultQuotaLimit.QuadPart = *(PLONGLONG)(Defaults + NTFS_QUOTA_DEFAULTS_LIMIT);
    if (Flags & NTFS_QUOTA_FLAG_TRACKING_ENABLED)
        Info->FileSystemControlFlags |= FILE_VC_QUOTA_TRACK;
    /* Enforcement shows once the quota data is current, as Windows 11 answers while it is being rebuilt */
    if ((Flags & NTFS_QUOTA_FLAG_ENFORCEMENT_ENABLED) && !(Flags & NTFS_QUOTA_FLAG_OUT_OF_DATE))
        Info->FileSystemControlFlags |= FILE_VC_QUOTA_ENFORCE;
    if (Flags & NTFS_QUOTA_FLAG_LOG_THRESHOLD)
        Info->FileSystemControlFlags |= FILE_VC_LOG_QUOTA_THRESHOLD;
    if (Flags & NTFS_QUOTA_FLAG_LOG_LIMIT)
        Info->FileSystemControlFlags |= FILE_VC_LOG_QUOTA_LIMIT;
    if (Flags & NTFS_QUOTA_FLAG_OUT_OF_DATE)
        Info->FileSystemControlFlags |= FILE_VC_QUOTAS_INCOMPLETE;
    if (Flags & NTFS_QUOTA_FLAG_TRACKING_REQUESTED)
        Info->FileSystemControlFlags |= FILE_VC_QUOTAS_REBUILDING;

    *Length -= sizeof(FILE_FS_CONTROL_INFORMATION);
    return STATUS_SUCCESS;
}

/*
 * FileFsControlInformation set: the default threshold and limit and the tracking, enforcement and
 * logging flags go into the defaults entry. Turning tracking on marks the quota data out of date
 * and asks for a rebuild, as Windows 11 reports right after such a set; charges are not counted
 * here yet, so the data stays marked out of date and a later rebuild recounts it.
 */
NTSTATUS
NtfsSetQuotaControl(
    _In_ PDEVICE_OBJECT VolumeDeviceObject,
    _In_ PFILE_OBJECT FileObject,
    _In_ PFILE_FS_CONTROL_INFORMATION Info,
    _Inout_ PULONG Length)
{
    PVolumeContextBlock VolCB = (PVolumeContextBlock)VolumeDeviceObject->DeviceExtension;
    PFileContextBlock FileCB = FileObject ? NtfsGetFileContext(FileObject) : NULL;
    UCHAR Defaults[NTFS_QUOTA_DEFAULTS_LENGTH];
    ULONG Flags, Requested = 0;
    LARGE_INTEGER Now;
    PUCHAR Record;
    NTSTATUS Status;

    if (*Length < sizeof(FILE_FS_CONTROL_INFORMATION))
        return STATUS_INFO_LENGTH_MISMATCH;
    if (!VolCB || !VolCB->DiskVolume)
        return STATUS_INVALID_PARAMETER;
    /* The quota settings belong to the volume: only a handle to the volume itself may change them, as on Windows 11 */
    if (!FileCB || !FileCB->IsVolumeOpen)
        return STATUS_ACCESS_DENIED;
    if (NtfsVolumeIsReadOnly(VolCB->DiskVolume))
        return STATUS_MEDIA_WRITE_PROTECTED;
    if (Info->FileSystemControlFlags & (FILE_VC_QUOTA_TRACK | FILE_VC_QUOTA_ENFORCE))
        Requested |= NTFS_QUOTA_FLAG_TRACKING_ENABLED;
    if (Info->FileSystemControlFlags & FILE_VC_QUOTA_ENFORCE)
        Requested |= NTFS_QUOTA_FLAG_ENFORCEMENT_ENABLED;
    if (Info->FileSystemControlFlags & FILE_VC_LOG_QUOTA_THRESHOLD)
        Requested |= NTFS_QUOTA_FLAG_LOG_THRESHOLD;
    if (Info->FileSystemControlFlags & FILE_VC_LOG_QUOTA_LIMIT)
        Requested |= NTFS_QUOTA_FLAG_LOG_LIMIT;

    Record = ExAllocatePoolWithTag(PagedPool, NTFS_FIND_SID_RECORD_MAX, TAG_NTFS);
    if (!Record)
        return STATUS_INSUFFICIENT_RESOURCES;
    KeQuerySystemTime(&Now);
    KeEnterCriticalRegion();
    NtfsAcquireMetadata(VolCB);
    NtfsReadQuotaDefaults(VolCB, Record, Defaults);
    Flags = *(PULONG)(Defaults + 4);
    if ((Requested & NTFS_QUOTA_FLAG_TRACKING_ENABLED) && !(Flags & NTFS_QUOTA_FLAG_TRACKING_ENABLED))
        Flags |= NTFS_QUOTA_FLAG_OUT_OF_DATE | NTFS_QUOTA_FLAG_TRACKING_REQUESTED;
    Flags = (Flags & ~NTFS_QUOTA_FLAGS_SETTABLE) | Requested;
    *(PULONG)(Defaults + 4) = Flags;
    *(PLONGLONG)(Defaults + NTFS_QUOTA_DEFAULTS_CHANGE_TIME) = Now.QuadPart;
    *(PLONGLONG)(Defaults + NTFS_QUOTA_DEFAULTS_THRESHOLD) = Info->DefaultQuotaThreshold.QuadPart;
    *(PLONGLONG)(Defaults + NTFS_QUOTA_DEFAULTS_LIMIT) = Info->DefaultQuotaLimit.QuadPart;
    Status = NtfsVolumeWriteQuotaDefaults(VolCB->DiskVolume, Defaults, sizeof(Defaults));
    NtfsReleaseMetadata(VolCB);
    KeLeaveCriticalRegion();
    ExFreePoolWithTag(Record, TAG_NTFS);

    /* Nothing is returned: Length is left as it came */
    return Status;
}

/* Looks the SID up in $O and returns its owner id, as Windows does before it searches */
static
BOOLEAN
NtfsFindSidLookupOwnerId(
    _In_ PUCHAR Record,
    _In_ ULONG RecordLength,
    _In_ PSID Sid,
    _Out_ PULONG OwnerId)
{
    ULONG RootLength, DataLength;
    PUCHAR Root = NtfsFindSidResidentValue(Record, RecordLength, TypeIndexRoot, L"$O", &RootLength);
    PUCHAR Data = Root ? NtfsFindSidIndexData(Root, RootLength, Sid, RtlLengthSid(Sid), &DataLength) : NULL;

    if (!Data || DataLength < sizeof(ULONG))
        return FALSE;
    *OwnerId = *(PULONG)Data;
    return TRUE;
}

/* TRUE when $STANDARD_INFORMATION of the record charges it to OwnerId */
static
BOOLEAN
NtfsFindSidChargedTo(
    _In_ PUCHAR Record,
    _In_ ULONG RecordLength,
    _In_ ULONG OwnerId)
{
    ULONG ValueLength;
    PUCHAR Standard = NtfsFindSidResidentValue(Record, RecordLength, TypeStandardInformation, NULL, &ValueLength);

    /* OwnerId sits at 0x30 in the version 3 layout; older records carry none */
    return Standard && ValueLength >= 0x34 && *(PULONG)(Standard + 0x30) == OwnerId;
}

/* Finds the long (non-DOS) name of a record: its parent and its characters */
static
BOOLEAN
NtfsFindSidLongName(
    _In_ PUCHAR Record,
    _In_ ULONG RecordLength,
    _Out_ PULONGLONG Parent,
    _Out_ PWCHAR *Name,
    _Out_ PULONG NameChars)
{
    PFileRecordHeader Header = (PFileRecordHeader)Record;
    ULONG Offset = Header->AttributeOffset;

    while (Offset <= RecordLength && RecordLength - Offset >= FIELD_OFFSET(Attribute, Resident))
    {
        PAttribute Attr = (PAttribute)(Record + Offset);
        PUCHAR Value;

        if (Attr->AttributeType == ATTR_END || Attr->Length < 0x18 || Attr->Length > RecordLength - Offset)
            break;
        Offset += Attr->Length;
        if (Attr->AttributeType != TypeFileName || Attr->IsNonResident || Attr->Resident.DataLength < 0x42 ||
            (ULONG)Attr->Resident.DataOffset + Attr->Resident.DataLength > Attr->Length)
        {
            continue;
        }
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

typedef struct _NTFS_FIND_SID_QUERY
{
    PNtfsMasterFileTable Mft;
    ULONGLONG Directory;
    PUCHAR ParentRecord;
    PWCHAR Path;
} NTFS_FIND_SID_QUERY, *PNTFS_FIND_SID_QUERY;

/*
 * Builds the path of a record relative to the directory searched, as "sub\name", by walking the
 * long names up to that directory. The directory itself has the empty path. Returns NULL when the
 * record does not lie under the directory.
 */
static
PWCHAR
NtfsFindSidRelativePath(
    _In_ PNTFS_FIND_SID_QUERY Query,
    _In_ ULONGLONG Number,
    _In_ PUCHAR Record,
    _In_ ULONG RecordLength,
    _Out_ PULONG PathChars)
{
    PWCHAR End = Query->Path + NTFS_FIND_SID_PATH_CHARS, Start = End;
    ULONGLONG Parent;
    PWCHAR Name;
    ULONG Chars, Depth;

    if (Number == Query->Directory)
    {
        *PathChars = 0;
        return End;
    }
    if (!NtfsFindSidLongName(Record, RecordLength, &Parent, &Name, &Chars))
        return NULL;
    for (Depth = 0; ; Depth++)
    {
        ULONG ParentLength;

        if ((ULONG)(Start - Query->Path) < Chars + 1)
            return NULL;
        Start -= Chars;
        RtlCopyMemory(Start, Name, Chars * sizeof(WCHAR));
        Parent &= NTFS_FIND_SID_RECORD_MASK;
        if (Parent == Query->Directory)
            break;
        /* The root ends the walk: the record lies outside the directory */
        if (Parent == _Root || Depth >= NTFS_FIND_SID_MAX_DEPTH ||
            !NtfsFindSidReadRecord(Query->Mft, Parent, Query->ParentRecord, &ParentLength) ||
            !NtfsFindSidLongName(Query->ParentRecord, ParentLength, &Parent, &Name, &Chars))
        {
            return NULL;
        }
        *--Start = L'\\';
    }
    *PathChars = (ULONG)(End - Start);
    return Start;
}

NTSTATUS
NtfsFindFilesBySid(
    _In_ PDEVICE_OBJECT VolumeDeviceObject,
    _In_ PIRP Irp,
    _In_ PIO_STACK_LOCATION IrpSp)
{
    PVolumeContextBlock VolCB = VolumeDeviceObject ? (PVolumeContextBlock)VolumeDeviceObject->DeviceExtension : NULL;
    PFileContextBlock FileCB = NtfsGetFileContext(IrpSp->FileObject);
    PVOID InputBuffer = IrpSp->Parameters.FileSystemControl.Type3InputBuffer;
    ULONG InputLength = IrpSp->Parameters.FileSystemControl.InputBufferLength;
    ULONG OutputLength = IrpSp->Parameters.FileSystemControl.OutputBufferLength;
    PUCHAR Output = Irp->UserBuffer;
    NTFS_FIND_SID_QUERY Query = { NULL };
    NtfsVolumeInformation Volume;
    PUCHAR Staged = NULL, Record = NULL;
    PSID Sid = NULL;
    ULONG Restart = 0, SidLength, RecordLength, Written = 0, Found = 0, OwnerId = 0, Capacity;
    ULONGLONG Next = 0, RecordCount = 0;
    BOOLEAN Tracked, Known, Full = FALSE;
    NTSTATUS Status = STATUS_SUCCESS;

    Irp->IoStatus.Information = 0;
    if (!VolCB || !VolCB->DiskVolume || !FileCB || FileCB->IsVolumeOpen || !FileCB->FileRec ||
        !(NtfsFileRecordGetHeader(FileCB->FileRec)->Flags & FR_IS_DIRECTORY))
    {
        return STATUS_INVALID_PARAMETER;
    }

    Record = ExAllocatePoolWithTag(PagedPool, NTFS_FIND_SID_RECORD_MAX, TAG_NTFS);
    if (!Record)
        return STATUS_INSUFFICIENT_RESOURCES;
    /* Without quota tracking every SID is answered as one without a quota entry */
    KeEnterCriticalRegion();
    NtfsAcquireMetadata(VolCB);
    Tracked = NtfsFindSidReadQuota(NtfsVolumeGetMft(VolCB->DiskVolume), Record, &RecordLength) &&
              NtfsFindSidQuotaTracked(Record, RecordLength);
    NtfsReleaseMetadata(VolCB);
    KeLeaveCriticalRegion();
    if (!Tracked)
    {
        Status = STATUS_NO_QUOTAS_FOR_ACCOUNT;
        goto Done;
    }

    /* The input: a restart flag, then a whole SID */
    if (!InputBuffer || InputLength < NTFS_FIND_SID_INPUT_HEADER + FIELD_OFFSET(SID, SubAuthority))
    {
        Status = STATUS_INVALID_USER_BUFFER;
        goto Done;
    }
    SidLength = min(InputLength - NTFS_FIND_SID_INPUT_HEADER, (ULONG)SECURITY_MAX_SID_SIZE);
    Sid = ExAllocatePoolWithTag(PagedPool, SidLength, TAG_NTFS);
    if (!Sid)
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Done;
    }
    _SEH2_TRY
    {
        if (Irp->RequestorMode != KernelMode)
            ProbeForRead(InputBuffer, InputLength, sizeof(UCHAR));
        Restart = *(PULONG)InputBuffer;
        RtlCopyMemory(Sid, (PUCHAR)InputBuffer + NTFS_FIND_SID_INPUT_HEADER, SidLength);
    }
    _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
    {
        Status = _SEH2_GetExceptionCode();
    }
    _SEH2_END;
    if (!NT_SUCCESS(Status))
        goto Done;
    if (!RtlValidSid(Sid) || RtlLengthSid(Sid) > SidLength)
    {
        Status = STATUS_INVALID_USER_BUFFER;
        goto Done;
    }

    Query.ParentRecord = ExAllocatePoolWithTag(PagedPool, NTFS_FIND_SID_RECORD_MAX, TAG_NTFS);
    Query.Path = ExAllocatePoolWithTag(PagedPool, NTFS_FIND_SID_PATH_CHARS * sizeof(WCHAR), TAG_NTFS);
    Capacity = min(OutputLength, (ULONG)NTFS_FIND_SID_STAGING_MAX);
    Staged = Capacity ? ExAllocatePoolWithTag(PagedPool, Capacity, TAG_NTFS) : NULL;
    if (!Query.ParentRecord || !Query.Path || (Capacity && !Staged))
    {
        Status = STATUS_INSUFFICIENT_RESOURCES;
        goto Done;
    }
    Query.Directory = NtfsFileRecordGetNumber(FileCB->FileRec) & NTFS_FIND_SID_RECORD_MASK;

    KeEnterCriticalRegion();
    NtfsAcquireMetadata(VolCB);
    Query.Mft = NtfsVolumeGetMft(VolCB->DiskVolume);
    /* Files are matched by the owner id the quota index gives the SID */
    Known = NtfsFindSidReadQuota(Query.Mft, Record, &RecordLength) &&
            NtfsFindSidLookupOwnerId(Record, RecordLength, Sid, &OwnerId);
    Status = NtfsVolumeQueryInformation(VolCB->DiskVolume, &Volume);
    if (!Known)
        Status = STATUS_NO_QUOTAS_FOR_ACCOUNT;
    else if (NT_SUCCESS(Status) && !Volume.BytesPerFileRecordSegment)
        Status = STATUS_INVALID_DEVICE_STATE;
    if (NT_SUCCESS(Status))
    {
        RecordCount = Volume.MftValidDataLength / Volume.BytesPerFileRecordSegment;
        /* The cursor is the next record number; it belongs to the handle */
        if (Restart || !FileCB->FindSidStarted)
        {
            FileCB->FindSidNextEntry = 0;
            FileCB->FindSidStarted = TRUE;
        }
        /* As on Windows 11, the files come in record order, the directory searched and everything under it */
        for (Next = FileCB->FindSidNextEntry; Next < RecordCount; Next++)
        {
            PFileRecordHeader Header = (PFileRecordHeader)Record;
            PNTFS_FIND_BY_SID_OUTPUT Out;
            PWCHAR Path;
            ULONG Chars, Size;

            if (!NtfsFindSidReadRecord(Query.Mft, Next, Record, &RecordLength) || RecordLength < sizeof(FileRecordHeader) ||
                !(Header->Flags & FR_IN_USE) || Header->BaseFileRecord != 0 ||
                !NtfsFindSidChargedTo(Record, RecordLength, OwnerId))
            {
                continue;
            }
            Path = NtfsFindSidRelativePath(&Query, Next, Record, RecordLength, &Chars);
            if (!Path)
                continue;
            Size = ALIGN_UP_BY(FIELD_OFFSET(NTFS_FIND_BY_SID_OUTPUT, FileName) + Chars * sizeof(WCHAR), 8);
            if (Size > Capacity - Written)
            {
                Full = TRUE;
                break;
            }
            Out = (PNTFS_FIND_BY_SID_OUTPUT)(Staged + Written);
            RtlZeroMemory(Out, Size);
            Out->FileNameLength = Chars * sizeof(WCHAR);
            RtlCopyMemory(Out->FileName, Path, Out->FileNameLength);
            Written += Size;
            Found++;
        }
        FileCB->FindSidNextEntry = (ULONG)min(Next, (ULONGLONG)MAXULONG);
    }
    NtfsReleaseMetadata(VolCB);
    KeLeaveCriticalRegion();
    if (!NT_SUCCESS(Status))
        goto Done;

    /* Not even the first match fits */
    if (Full && !Found)
    {
        Status = STATUS_BUFFER_TOO_SMALL;
        goto Done;
    }
    if (Written)
    {
        _SEH2_TRY
        {
            if (Irp->RequestorMode != KernelMode)
                ProbeForWrite(Output, Written, sizeof(UCHAR));
            RtlCopyMemory(Output, Staged, Written);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
    }
    if (NT_SUCCESS(Status))
        Irp->IoStatus.Information = Written;

Done:
    if (Query.Path)
        ExFreePoolWithTag(Query.Path, TAG_NTFS);
    if (Query.ParentRecord)
        ExFreePoolWithTag(Query.ParentRecord, TAG_NTFS);
    if (Staged)
        ExFreePoolWithTag(Staged, TAG_NTFS);
    if (Record)
        ExFreePoolWithTag(Record, TAG_NTFS);
    if (Sid)
        ExFreePoolWithTag(Sid, TAG_NTFS);
    return Status;
}
