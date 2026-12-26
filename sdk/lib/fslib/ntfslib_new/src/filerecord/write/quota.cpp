/*
 * PROJECT:     Orosi NTFS library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     The quota defaults entry of the volume's $Quota index
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "ntfslib_new.h"
#include "ntfslib_new_internal.h"

/* The defaults entry carries owner id 1 and a quota record without a SID */
#define NTFS_QUOTA_DEFAULTS_OWNER_ID   1
#define NTFS_QUOTA_DEFAULTS_DATA_LENGTH 48
#define NTFS_QUOTA_DEFAULTS_ENTRY_LENGTH \
    ALIGN_UP_BY(FIELD_OFFSET(IndexEntry, IndexStream) + sizeof(ULONG) + NTFS_QUOTA_DEFAULTS_DATA_LENGTH, \
                sizeof(ULONGLONG))

NTSTATUS
NtfsWriteQuotaDefaults(
    _In_ PVolume DiskVolume,
    _In_reads_bytes_(DataLength) const VOID* Data,
    _In_ ULONG DataLength)
{
    UCHAR EntryData[NTFS_QUOTA_DEFAULTS_ENTRY_LENGTH];
    PIndexEntry Entry = reinterpret_cast<PIndexEntry>(EntryData);
    WCHAR Path[] = L"\\$Extend\\$Quota";
    PFileRecord IndexFile = NULL;
    ULONG KeyValue = NTFS_QUOTA_DEFAULTS_OWNER_ID;
    IndexSearchKey Key;
    NTSTATUS Status;

    if (!DiskVolume || !DiskVolume->MFT || !Data || DataLength != NTFS_QUOTA_DEFAULTS_DATA_LENGTH)
        return STATUS_INVALID_PARAMETER;
    Status = DiskVolume->MFT->GetFileRecordFromQuery(Path, &IndexFile);
    if (Status == STATUS_OBJECT_NAME_NOT_FOUND || Status == STATUS_OBJECT_PATH_NOT_FOUND ||
        Status == STATUS_NOT_FOUND)
    {
        return STATUS_VOLUME_NOT_UPGRADED;
    }
    if (!NT_SUCCESS(Status))
        return Status;

    Key.CollationRule = ATTRDEF_COLLATION_ULONG;
    Key.Name = NULL;
    Key.Value = reinterpret_cast<PUCHAR>(&KeyValue);
    Key.ValueLength = sizeof(KeyValue);

    RtlZeroMemory(EntryData, sizeof(EntryData));
    Entry->Data.ViewIndex.DataOffset = (USHORT)(FIELD_OFFSET(IndexEntry, IndexStream) + sizeof(ULONG));
    Entry->Data.ViewIndex.DataLength = (USHORT)DataLength;
    Entry->EntryLength = (UINT16)sizeof(EntryData);
    Entry->StreamLength = (UINT16)sizeof(ULONG);
    RtlCopyMemory(Entry->IndexStream, &KeyValue, sizeof(KeyValue));
    RtlCopyMemory(EntryData + Entry->Data.ViewIndex.DataOffset, Data, DataLength);

    /* The entry is replaced whole: the old one goes, wherever the index keeps it, then the new one is added */
    {
        Directory QuotaIndex(DiskVolume);

        Status = QuotaIndex.RemoveIndexEntry(IndexFile, L"$Q", 0, &Key, 0);
        if (NT_SUCCESS(Status) || Status == STATUS_NOT_FOUND)
            Status = QuotaIndex.AddIndexEntry(IndexFile, L"$Q", 0, &Key, Entry, sizeof(EntryData));
    }

    delete IndexFile;
    return Status;
}
