/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     NTFS filesystem driver
 * COPYRIGHT:   Copyright 2024 Carl Bialorucki <carl.bialorucki@reactos.org>
 *              Copyright 2024 Justin Miller <justin.miller@reactos.org>
 */

#include <ntifs.h>

// attributes.h needs to be included before this one.
#pragma pack(push, 1)
#pragma pack(pop)

#define GetDisposition(x) ((x >> 24) & 0xFF)
#define GetCreateOptions(x) (x & 0xFFFFFF)

typedef struct NtfsVolume NtfsVolume;
typedef NtfsVolume* PNtfsVolume;

typedef struct NtfsFileRecord NtfsFileRecord;
typedef NtfsFileRecord* PNtfsFileRecord;

typedef struct NtfsDirectory NtfsDirectory;
typedef NtfsDirectory* PNtfsDirectory;

typedef struct _VolumeContextBlock
{
    PNtfsVolume DiskVolume;
    PDEVICE_OBJECT StorageDevice;
    /* The volume's VPB, as handed to the mount request. It belongs to the
     * real volume device; StorageDevice may be a filter attached above it
     * and then carries a VPB of its own (or none). */
    PVPB Vpb;
    PFILE_OBJECT StreamFileObject;
    ERESOURCE MetadataResource;
    EX_PUSH_LOCK MetadataGate;
#if DBG || defined(NTFS_LOCK_STATS)
    /* Outermost owner of MetadataResource: when it got the lock, and where. */
    LONGLONG MetadataGrantTicks;
    ULONG MetadataOwnerSite;
#endif
    FAST_MUTEX VolumeStateMutex;
    SHARE_ACCESS VolumeShareAccess;
    LONG OpenHandleCount;
    /* File objects that carry a context on this volume, with or without a
     * handle: an image section keeps its file object after the handle
     * closes. Counted under VolumeStateMutex; a dismounted volume is
     * released when it reaches zero (NtfsReleaseDismountedVolume). */
    LONG FileObjectCount;
    LONG VolumeHandleCount;
    /* Handles in OpenHandleCount that do not hold off a boot-time lock (see
     * NtfsIsBootExecuteWindow); counted under VolumeStateMutex. */
    LONG BootLockNeutralHandleCount;
    /* A paging file has been opened on this volume: BootExecute is over. */
    BOOLEAN PagingFileSeen;
    PFILE_OBJECT VolumeLockOwner;
    PFILE_OBJECT ShrinkOwner;
    ULONGLONG ShrinkVolumeSectors;
    BOOLEAN Dismounting;
    BOOLEAN Dismounted;
    /* Dismounted in the BootExecute window: autochk repaired the boot volume and restarts. */
    BOOLEAN BootRepairDismount;
    FAST_MUTEX StreamListMutex;
    LIST_ENTRY StreamList;
    LIST_ENTRY StreamHash[256];
    LIST_ENTRY LinkHash[256];
    PNOTIFY_SYNC NotifySync;
    LIST_ENTRY NotifyList;
    TUNNEL Tunnel;
    ULONG BytesPerSector;

    /* Paths already known not to exist, most recently used first. */
    FAST_MUTEX MissingNameMutex;
    LIST_ENTRY MissingNameList;
    LIST_ENTRY MissingNameHash[256];
    ULONG MissingNameCount;

    /* Parsed file records kept past their last handle, most recent first. */
    FAST_MUTEX RecordCacheMutex;
    LIST_ENTRY RecordCacheList;
    LIST_ENTRY RecordCacheHash[256];
    LIST_ENTRY RecordIdentityHash[256];
    ULONG RecordCacheCount;

    /*
     * One stable parent record for repeated leaf lookups in a directory.
     * Lookups take the record out of the slot under CachedLookupParentMutex,
     * use it alone, and put it back (create.c), so two lookups never share
     * it and none destroys it under another. Paths that create, rename or
     * delete still use it in place: they hold the metadata lock exclusive.
     */
    FAST_MUTEX CachedLookupParentMutex;
    PNtfsFileRecord CachedLookupParent;
    LONG CachedLookupParentGeneration;
    USHORT CachedLookupParentPathLength;
    WCHAR CachedLookupParentPath[128];

    /*
     * One loaded directory tree kept for reuse. Building the in-memory
     * B-tree is nearly the whole cost of listing a directory, and the tree
     * only goes stale when something in the volume changes; the generation
     * number says when.
     */
    FAST_MUTEX DirCacheMutex;
    PNtfsDirectory CachedDir;
    LONG CachedDirGeneration;
    USHORT CachedDirPathLength;
    BOOLEAN CachedDirBusy;
    WCHAR CachedDirPath[128];
    LONG DirGeneration;

    /* Context blocks kept with their resources still initialized. */
    FAST_MUTEX IdleFcbMutex;
    LIST_ENTRY IdleFcbList;
    /* FSCTL_READ_USN_JOURNAL requests waiting for records (usn.c) */
    IO_CSQ UsnWaitCsq;
    LIST_ENTRY UsnWaitList;
    KSPIN_LOCK UsnWaitLock;
    PDEVICE_OBJECT UsnDeviceObject;
    LONG UsnWakeQueued;
    KTIMER UsnWaitTimer;
    KDPC UsnWaitTimerDpc;
    BOOLEAN UsnWaitTimerArmed;
    BOOLEAN UsnShuttingDown;            /* set under UsnWaitLock by NtfsUsnShutdownVolume */
    EX_RUNDOWN_REF UsnRundown;          /* held by each wake worker and by a queuing read */
    LONG UsnDeadlineWaiters;            /* queued reads with a Timeout */
    LONG UsnCleanupSeq;                 /* bumped by each cleanup that cancels waiters */
    ULONG IdleFcbCount;

    /* Linkage on the global mounted-volume list (ntfsinit.c), walked by
     * NtfsFsdShutdown to flush each volume's cached data at system shutdown.
     * Protected by NtfsGlobalVolumeListResource, never by a per-volume lock. */
    LIST_ENTRY GlobalListEntry;
    BOOLEAN OnGlobalList;
    FAST_MUTEX TxfMutex;
    LIST_ENTRY TxfTransactions;
    LONG TxfActiveCount;
    ULONG TxfNextId;
    EX_PUSH_LOCK TxfStagingLock;
    BOOLEAN TxfStagingReady;
    UNICODE_STRING TxfDeviceName;
    LONG TxfRecoveryPending;
    PETHREAD TxfRecoveryThread;
} VolumeContextBlock, *PVolumeContextBlock;

#define NTFS_MAX_MISSING_NAMES 256
#define NTFS_MISSING_NAME_BUCKETS RTL_NUMBER_OF_FIELD(VolumeContextBlock, MissingNameHash)
#define NTFS_MAX_CACHED_RECORDS 512
#define NTFS_RECORD_CACHE_BUCKETS RTL_NUMBER_OF_FIELD(VolumeContextBlock, RecordCacheHash)
#define NTFS_STREAM_HASH_BUCKETS RTL_NUMBER_OF_FIELD(VolumeContextBlock, StreamHash)
#define NTFS_LINK_HASH_BUCKETS RTL_NUMBER_OF_FIELD(VolumeContextBlock, LinkHash)
#define NTFS_MAX_IDLE_FCBS 64
#define NTFS_INLINE_FILE_NAME_CHARS 128

/* Everything from FileRec onwards describes one open and is reset on reuse;
 * the header, resources and mutex above it stay initialized. */
#define NTFS_FCB_PER_OPEN_OFFSET FIELD_OFFSET(FileContextBlock, FileRec)

typedef struct _NtfsCachedRecord
{
    LIST_ENTRY Link;
    LIST_ENTRY HashLink;
    LIST_ENTRY IdentityLink;
    ULONGLONG FileReference;
    ULONG Hash;
    USHORT Length;
    LONG InUse;
    BOOLEAN Evicted;
    PNtfsFileRecord Record;
    WCHAR Name[1];
} NtfsCachedRecord, *PNtfsCachedRecord;

typedef struct _NtfsMissingName
{
    LIST_ENTRY Link;
    LIST_ENTRY HashLink;
    ULONG Hash;
    ULONG LeafHash;
    USHORT Length;
    USHORT LeafStart;
    WCHAR Name[1];
} NtfsMissingName, *PNtfsMissingName;

/* Case-insensitive, matching the default NTFS name comparison. */
FORCEINLINE
ULONG
NtfsHashName(_In_reads_(Length) PCWSTR Name, _In_ USHORT Length)
{
    ULONG Hash = 2166136261u;
    USHORT Index;

    for (Index = 0; Index < Length; Index++)
    {
        Hash ^= (ULONG)RtlUpcaseUnicodeChar(Name[Index]);
        Hash *= 16777619u;
    }
    return Hash;
}

BOOLEAN
NtfsIsNameKnownMissing(_In_ PVolumeContextBlock VolCB,
                       _In_reads_(Length) PCWSTR Name,
                       _In_ USHORT Length);

VOID
NtfsRecordNameMissing(_In_ PVolumeContextBlock VolCB,
                      _In_reads_(Length) PCWSTR Name,
                      _In_ USHORT Length);

VOID
NtfsForgetMissingName(_In_ PVolumeContextBlock VolCB,
                      _In_reads_(Length) PCWSTR Name,
                      _In_ USHORT Length);

VOID
NtfsForgetAllMissingNames(_In_ PVolumeContextBlock VolCB);

NTSTATUS
NtfsFlushVolume(_In_ PVolumeContextBlock VolCB,
                _In_ BOOLEAN Purge);

VOID
NtfsRegisterVolumeForShutdown(_In_ PVolumeContextBlock VolCB);

VOID
NtfsUnregisterVolumeForShutdown(_In_ PVolumeContextBlock VolCB);

VOID
NtfsReleaseDismountedVolume(_In_ PDEVICE_OBJECT VolumeDeviceObject);

VOID
NtfsReleaseDismountedVolumeFromClose(_In_ PDEVICE_OBJECT VolumeDeviceObject);

/* Frees every cached record not in use; returns how many were in use. */
ULONG
NtfsPurgeRecordCache(_In_ PVolumeContextBlock VolCB);

VOID
NtfsTxfReleaseVolumeName(_Inout_ PVolumeContextBlock VolCB);

PNtfsCachedRecord
NtfsAcquireCachedRecord(_In_ PVolumeContextBlock VolCB,
                        _In_reads_(Length) PCWSTR Name,
                        _In_ USHORT Length);

PNtfsCachedRecord
NtfsCacheRecord(_In_ PVolumeContextBlock VolCB,
                _In_reads_(Length) PCWSTR Name,
                _In_ USHORT Length,
                _In_ PNtfsFileRecord Record);

VOID
NtfsReleaseCachedRecord(_In_ PVolumeContextBlock VolCB,
                        _In_ PNtfsCachedRecord Entry);

VOID
NtfsEvictCachedRecord(_In_ PVolumeContextBlock VolCB,
                      _In_reads_(Length) PCWSTR Name,
                      _In_ USHORT Length,
                      _In_ BOOLEAN RecordAlreadyFreed);

VOID
NtfsEvictCachedRecordsUnder(_In_ PVolumeContextBlock VolCB,
                            _In_reads_(Length) PCWSTR Directory,
                            _In_ USHORT Length);

PWCHAR
NtfsCopyCachedRecordName(_In_ PVolumeContextBlock VolCB,
                         _In_ ULONGLONG FileReference,
                         _Out_ PUSHORT Length);

/*
 * The library keeps the disk it reads through in one process-global slot, so
 * every mount probe overwrites it. Re-point it at this volume before touching
 * the library, otherwise requests are served from the last device probed.
 */
FORCEINLINE
VOID
NtfsBindVolumeDisk(_In_ PVolumeContextBlock VolCB)
{
    if (VolCB && VolCB->StorageDevice && VolCB->BytesPerSector)
        NtfsDiskInitializeKm(VolCB->StorageDevice, VolCB->BytesPerSector);
}

typedef struct _NTFS_NATIVE_SCB
{
    UCHAR Unused0[sizeof(PVOID) == 8 ? 0x1e0 : 0x148];
    LIST_ENTRY CcbList;
    UCHAR Unused1[(sizeof(PVOID) == 8 ? 0x280 : 0x1b0) -
                  (sizeof(PVOID) == 8 ? 0x1e0 : 0x148) - sizeof(LIST_ENTRY)];
    LIST_ENTRY ChildLcbList;
    UCHAR Unused2[(sizeof(PVOID) == 8 ? 0x308 : 0x1fc) -
                  (sizeof(PVOID) == 8 ? 0x280 : 0x1b0) - sizeof(LIST_ENTRY)];
} NTFS_NATIVE_SCB, *PNTFS_NATIVE_SCB;

typedef struct _NTFS_NATIVE_LCB
{
    UCHAR Unused0[8];
    LIST_ENTRY ParentEntry;
    PNTFS_NATIVE_SCB ParentScb;
    UCHAR Unused1[(sizeof(PVOID) == 8 ? 0x48 : 0x30) -
                  8 - sizeof(LIST_ENTRY) - sizeof(PVOID)];
    UNICODE_STRING FileName;
    UCHAR Unused2[(sizeof(PVOID) == 8 ? 0x78 : 0x48) -
                  (sizeof(PVOID) == 8 ? 0x48 : 0x30) - sizeof(UNICODE_STRING)];
    LIST_ENTRY CcbList;
    UCHAR Unused3[(sizeof(PVOID) == 8 ? 0xbc : 0x84) -
                  (sizeof(PVOID) == 8 ? 0x78 : 0x48) - sizeof(LIST_ENTRY)];
    ULONG CleanupCount;
    UCHAR Unused4[(sizeof(PVOID) == 8 ? 0xd8 : 0xa0) -
                  (sizeof(PVOID) == 8 ? 0xbc : 0x84) - sizeof(ULONG)];
} NTFS_NATIVE_LCB, *PNTFS_NATIVE_LCB;

typedef struct _NTFS_NATIVE_CCB
{
    UCHAR Unused0[sizeof(PVOID) == 8 ? 0x10 : 0x0c];
    UNICODE_STRING FileName;
    UCHAR Unused1[8];
    LIST_ENTRY StreamEntry;
    LIST_ENTRY LcbEntry;
    PNTFS_NATIVE_LCB Lcb;
    UCHAR Unused2[(sizeof(PVOID) == 8 ? 0x70 : 0x48) -
                  (sizeof(PVOID) == 8 ? 0x48 : 0x2c) - sizeof(PVOID)];
    PFILE_OBJECT FileObject;
    UCHAR Unused3[(sizeof(PVOID) == 8 ? 0x88 : 0x58) -
                  (sizeof(PVOID) == 8 ? 0x70 : 0x48) - sizeof(PVOID)];
} NTFS_NATIVE_CCB, *PNTFS_NATIVE_CCB;

C_ASSERT(FIELD_OFFSET(NTFS_NATIVE_SCB, CcbList) == (sizeof(PVOID) == 8 ? 0x1e0 : 0x148));
C_ASSERT(FIELD_OFFSET(NTFS_NATIVE_SCB, ChildLcbList) == (sizeof(PVOID) == 8 ? 0x280 : 0x1b0));
C_ASSERT(sizeof(NTFS_NATIVE_SCB) == (sizeof(PVOID) == 8 ? 0x308 : 0x1fc));
C_ASSERT(FIELD_OFFSET(NTFS_NATIVE_LCB, ParentEntry) == 8);
C_ASSERT(FIELD_OFFSET(NTFS_NATIVE_LCB, ParentScb) == (sizeof(PVOID) == 8 ? 0x18 : 0x10));
C_ASSERT(FIELD_OFFSET(NTFS_NATIVE_LCB, FileName) == (sizeof(PVOID) == 8 ? 0x48 : 0x30));
C_ASSERT(FIELD_OFFSET(NTFS_NATIVE_LCB, CcbList) == (sizeof(PVOID) == 8 ? 0x78 : 0x48));
C_ASSERT(FIELD_OFFSET(NTFS_NATIVE_LCB, CleanupCount) == (sizeof(PVOID) == 8 ? 0xbc : 0x84));
C_ASSERT(sizeof(NTFS_NATIVE_LCB) == (sizeof(PVOID) == 8 ? 0xd8 : 0xa0));

typedef struct _NTFS_LCB_ENTRY
{
    NTFS_NATIVE_LCB Lcb;
    LIST_ENTRY HashEntry;
} NTFS_LCB_ENTRY, *PNTFS_LCB_ENTRY;

/* A link whose name was removed while handles stay open is in no parent or hash list. */
FORCEINLINE
BOOLEAN
NtfsIsLinkDetached(_In_ PNTFS_NATIVE_LCB Lcb)
{
    return IsListEmpty(&Lcb->ParentEntry);
}

FORCEINLINE
PLIST_ENTRY
NtfsLinkHashBucket(_In_ PVolumeContextBlock VolCB,
                   _In_ PNTFS_NATIVE_SCB ParentScb,
                   _In_ PCUNICODE_STRING Name)
{
    ULONG Hash = NtfsHashName(Name->Buffer, Name->Length / sizeof(WCHAR)) ^
                 (ULONG)((ULONG_PTR)ParentScb >> 4);

    return &VolCB->LinkHash[Hash & (NTFS_LINK_HASH_BUCKETS - 1)];
}
C_ASSERT(FIELD_OFFSET(NTFS_NATIVE_CCB, FileName) == (sizeof(PVOID) == 8 ? 0x10 : 0x0c));
C_ASSERT(FIELD_OFFSET(NTFS_NATIVE_CCB, StreamEntry) == (sizeof(PVOID) == 8 ? 0x28 : 0x1c));
C_ASSERT(FIELD_OFFSET(NTFS_NATIVE_CCB, LcbEntry) == (sizeof(PVOID) == 8 ? 0x38 : 0x24));
C_ASSERT(FIELD_OFFSET(NTFS_NATIVE_CCB, Lcb) == (sizeof(PVOID) == 8 ? 0x48 : 0x2c));
C_ASSERT(FIELD_OFFSET(NTFS_NATIVE_CCB, FileObject) == (sizeof(PVOID) == 8 ? 0x70 : 0x48));
C_ASSERT(sizeof(NTFS_NATIVE_CCB) == (sizeof(PVOID) == 8 ? 0x88 : 0x58));

typedef struct _SCB
{
    /*
     * FsContext is the shared stream identity and is consumed directly as an
     * FSRTL common header by Mm, Cc and FsRtl.  Per-open state lives in the
     * FileContextBlock published through FsContext2.
     */
    FSRTL_ADVANCED_FCB_HEADER CommonFCBHeader;
    ERESOURCE MainResource;
    ERESOURCE PagingIoResource;
    FAST_MUTEX HeaderMutex;
    LIST_ENTRY ListEntry;
    LIST_ENTRY HashEntry;
    ULONGLONG FileReference;
    AttributeType RequestedType;
    UNICODE_STRING RequestedStream;
    LONG ReferenceCount;
    FILE_LOCK FileLock;
    SHARE_ACCESS ShareAccess;
    SECTION_OBJECT_POINTERS SectionObjectPointers;
    BOOLEAN SizePending;
    BOOLEAN ResidentSizeDeferred;
    BOOLEAN Deleted;
    BOOLEAN DeletePending;
    BOOLEAN Unlinked;
    BOOLEAN PagingFile;
    LONG UncleanCount;
    /* System time of the last automatic write-time stamp by a cached
     * write of this stream (write.c, NtfsCachedWrite). */
    LONGLONG LastWriteStampTime;
    /*
     * The last allocated extent a paging read resolved (read.c), so that
     * page-ins inside it skip the volume-wide metadata lock. It is filled
     * and used only under PagingIoResource shared, and NtfsDropPagingExtent
     * clears it right after every exclusive acquisition: every path that
     * frees, moves, compresses, zeroes or shrinks the stream, or marks it
     * deleted, holds PagingIoResource exclusive. ExtentLock orders the
     * shared holders among themselves.
     */
    KSPIN_LOCK ExtentLock;
    BOOLEAN ExtentValid;
    ULONG ExtentClusterSize;
    ULONGLONG ExtentFirstVcn;
    ULONGLONG ExtentNextVcn;
    ULONGLONG ExtentLcn;
    ULONGLONG ExtentValidData;
    NTFS_NATIVE_SCB NativeScb;
} StreamContextBlock, *PStreamContextBlock;

FORCEINLINE
PLIST_ENTRY
NtfsStreamHashBucket(_In_ PVolumeContextBlock VolCB,
                     _In_ ULONGLONG FileReference)
{
    return &VolCB->StreamHash[(ULONG)FileReference & (NTFS_STREAM_HASH_BUCKETS - 1)];
}

typedef struct _FCB
{
    /*
     * FsContext is cast directly to PFSRTL_COMMON_FCB_HEADER by MM and FsRtl.
     * Keep the advanced header first and allocate its full layout.
     */
    FSRTL_ADVANCED_FCB_HEADER CommonFCBHeader;
    ERESOURCE MainResource;
    ERESOURCE PagingIoResource;
    FAST_MUTEX HeaderMutex;
    WCHAR InlineFileName[NTFS_INLINE_FILE_NAME_CHARS];

    PNtfsFileRecord FileRec;
    BOOLEAN IsVolumeOpen;
    BOOLEAN CleanupComplete;
    BOOLEAN ManageVolumeAccess;
    BOOLEAN RestoreAccess;
    BOOLEAN DismountedVolume;
    ULONG CreateOptions;
    ACCESS_MASK DesiredAccess;
    ACCESS_MASK MaximumAccess;
    ULONG AutomaticTimestampMask;
    /* USN_SOURCE_* flags set by FSCTL_MARK_HANDLE, stamped on this handle's journal records */
    ULONG UsnSourceInfo;
    /* Set by cleanup before it cancels this handle's waiting journal reads */
    BOOLEAN UsnCleanedUp;
    /* Directory entries already searched by FSCTL_FIND_FILES_BY_SID on this handle */
    ULONG FindSidNextEntry;
    BOOLEAN FindSidStarted;

    // Used for file name information;
    UNICODE_STRING FileName;

    // Used for Alternate Data Streams (ADS)
    AttributeType RequestedType;
    PWSTR RequestedStream;

    // Used for query directory requests
    PNtfsDirectory FileDir;

    // One-based index used to resume IRP_MJ_QUERY_EA enumeration.
    ULONG EaIndex;
    // Next MFT record FSCTL_QUERY_FILE_LAYOUT reports on this handle.
    ULONGLONG LayoutNextRecord;
    BOOLEAN LayoutStarted;

    // Consider moving, multiple files can point to the same stream in NTFS.
    PStreamContextBlock StreamCB;

    /* Set through FileDispositionInformation or FILE_DELETE_ON_CLOSE;
     * the name is removed when the handle goes away. */
    BOOLEAN DeletePending;
    BOOLEAN PosixDelete;
    BOOLEAN WriteTimesStamped;
    BOOLEAN ShareAccessSet;
    BOOLEAN PagingFileOpen;
    /* Counted in VolCB->BootLockNeutralHandleCount. */
    BOOLEAN BootLockNeutral;

    BOOLEAN RecordFlushArmed;
    ULONGLONG FlushedAllocation;

    /* Decided once at open: whether the first data read still owes a
     * last-access refresh. Checking the record on every read cost more
     * than the read. */
    BOOLEAN LastAccessStampPending;

    /* FileDir is on loan from the volume's directory cache. */
    BOOLEAN FileDirBorrowed;
    /* FileDir streams INDX entries and borrows FileRec for its lifetime. */
    BOOLEAN FileDirDirect;
    /* First QueryDirectory on this handle must start at the beginning. */
    BOOLEAN DirScanStarted;
    /* NTFS does not store dot entries; expose them before the real index. */
    UCHAR DirDotIndex;
    BOOLEAN DirRealScanStarted;

    /* The search pattern belongs to the handle: it is supplied once and
     * every later query without a name reuses it. */
    UNICODE_STRING DirSearchPattern;
    BOOLEAN ReparseScanStarted;
    ULONG ReparseScanTag;
    ULONGLONG ReparseScanReference;

    UNICODE_STRING NotifyName;
    ULONG NotifyFilter;

    /* Non-NULL when FileRec is on loan from the volume's record cache. */
    struct _NtfsCachedRecord* CachedRecord;

    struct _NTFS_PAGING_FILE* PagingFile;

    struct _NTFS_TXF_TRANSACTION* Txf;
    UNICODE_STRING TxfLogicalName;
    ULONGLONG TxfReaderReference;
    PVOID TxfDeleteChange;
    ULONG TxfInjectIndex;
    BOOLEAN TxfPhysicalDone;

    /* Links this block into the volume's idle list while it is not in use. */
    LIST_ENTRY IdleLink;

    NTFS_NATIVE_CCB NativeCcb;

} FileContextBlock, *PFileContextBlock;

FORCEINLINE
PFileContextBlock
NtfsGetFileContext(_In_opt_ PFILE_OBJECT FileObject)
{
    if (!FileObject)
        return NULL;

    return (PFileContextBlock)(FileObject->FsContext2 ? FileObject->FsContext2 : FileObject->FsContext);
}

FORCEINLINE
PFSRTL_ADVANCED_FCB_HEADER
NtfsGetCommonFcbHeader(_In_ PFileContextBlock FileCB)
{
    return FileCB->StreamCB ? &FileCB->StreamCB->CommonFCBHeader : &FileCB->CommonFCBHeader;
}

/*
 * The BootExecute window: the system boot volume before any paging file has
 * been opened on it. SMSS runs the BootExecute list (autochk) in this window,
 * and SMSS and autochk each hold their process current directory open on the
 * volume (\Windows and \Windows\System32). Those handles can only traverse,
 * so they must not keep autochk from locking the volume to repair and clear it.
 * Caller holds VolumeStateMutex.
 */
FORCEINLINE
BOOLEAN
NtfsIsBootExecuteWindow(_In_ PDEVICE_OBJECT VolumeDeviceObject,
                        _In_ PVolumeContextBlock VolCB)
{
    PVPB Vpb = VolumeDeviceObject->Vpb;

    return !VolCB->PagingFileSeen &&
           Vpb && Vpb->RealDevice &&
           (Vpb->RealDevice->Flags & DO_SYSTEM_BOOT_PARTITION);
}

/*
 * The same window, for callers that hold only the VolCB (the mount stored
 * the volume's VPB in VolCB->Vpb, vol.c). Without VolumeStateMutex
 * the answer may be stale by one paging-file creation; PagingFileSeen only
 * goes FALSE -> TRUE, so a racing caller at worst defers one more stamp.
 */
FORCEINLINE
BOOLEAN
NtfsIsVolumeInBootExecuteWindow(_In_ PVolumeContextBlock VolCB)
{
    PVPB Vpb = VolCB->Vpb;

    return !VolCB->PagingFileSeen &&
           Vpb && Vpb->RealDevice &&
           (Vpb->RealDevice->Flags & DO_SYSTEM_BOOT_PARTITION);
}

/* Running images page in from the boot volume autochk dismounted until it restarts */
FORCEINLINE
BOOLEAN
NtfsServesPagingAfterDismount(_In_ PVolumeContextBlock VolCB,
                              _In_ PIRP Irp)
{
    return VolCB->BootRepairDismount && (Irp->Flags & IRP_PAGING_IO);
}

/* Drop one handle from OpenHandleCount. Caller holds VolumeStateMutex. */
FORCEINLINE
VOID
NtfsDropOpenHandle(_In_ PVolumeContextBlock VolCB,
                   _In_ PFileContextBlock FileCB)
{
    if (VolCB->OpenHandleCount > 0)
        VolCB->OpenHandleCount--;
    if (FileCB->BootLockNeutral)
    {
        FileCB->BootLockNeutral = FALSE;
        if (VolCB->BootLockNeutralHandleCount > 0)
            VolCB->BootLockNeutralHandleCount--;
    }
}

/* Drop one file object from FileObjectCount. Caller holds VolumeStateMutex. */
FORCEINLINE
VOID
NtfsDropFileObject(_In_ PVolumeContextBlock VolCB)
{
    if (VolCB->FileObjectCount > 0)
        VolCB->FileObjectCount--;
}

FORCEINLINE
PERESOURCE
NtfsGetMainResource(_In_ PFileContextBlock FileCB)
{
    return FileCB->StreamCB ? &FileCB->StreamCB->MainResource : &FileCB->MainResource;
}

FORCEINLINE
PERESOURCE
NtfsGetPagingIoResource(_In_ PFileContextBlock FileCB)
{
    return FileCB->StreamCB ? &FileCB->StreamCB->PagingIoResource : &FileCB->PagingIoResource;
}

/* Forget the paging-read extent of a stream. The caller holds the stream's
 * PagingIoResource exclusive. */
static inline
VOID
NtfsDropPagingExtent(_In_opt_ PStreamContextBlock StreamCB)
{
    KIRQL OldIrql;

    if (!StreamCB)
        return;
    ASSERT(ExIsResourceAcquiredExclusiveLite(&StreamCB->PagingIoResource));
    KeAcquireSpinLock(&StreamCB->ExtentLock, &OldIrql);
    StreamCB->ExtentValid = FALSE;
    KeReleaseSpinLock(&StreamCB->ExtentLock, OldIrql);
}

NTSTATUS
NtfsCheckRecordAccess(
    _In_ PNtfsFileRecord File,
    _In_ PSECURITY_SUBJECT_CONTEXT SubjectContext,
    _In_ ACCESS_MASK DesiredAccess,
    _In_ ACCESS_MASK PreviouslyGrantedAccess,
    _In_ KPROCESSOR_MODE AccessMode,
    _Out_ PACCESS_MASK GrantedAccess,
    _Out_ PPRIVILEGE_SET* Privileges);

NTSTATUS
NtfsReadRecordSecurityDescriptor(
    _In_ PNtfsFileRecord File,
    _Outptr_ PSECURITY_DESCRIPTOR *Descriptor);

BOOLEAN
NtfsSplitParentName(
    _In_ PUNICODE_STRING Name,
    _Out_ PUSHORT ParentLength,
    _Out_ PWCHAR* LeafName,
    _Out_ PUSHORT LeafLength);

NTSTATUS
NtfsForwardVolumeIo(_In_ PVolumeContextBlock VolCB,
                    _In_ PFileContextBlock FileCB,
                    _Inout_ PIRP Irp,
                    _In_ BOOLEAN Write);

BOOLEAN
NtfsPagingFileIo(_In_ PVolumeContextBlock VolCB,
                 _In_ PFileContextBlock FileCB,
                 _Inout_ PIRP Irp,
                 _In_ BOOLEAN Write,
                 _Out_ PNTSTATUS Status);

VOID
NtfsPagingFileRefresh(_In_ PVolumeContextBlock VolCB,
                      _Inout_ PFileContextBlock FileCB);

VOID
NtfsPagingFileClose(_Inout_ PFileContextBlock FileCB);

PStreamContextBlock
NtfsReferenceStreamContext(
    _In_ PVolumeContextBlock VolCB,
    _In_ PNtfsFileRecord File,
    _In_ AttributeType RequestedType,
    _In_opt_ PWSTR RequestedStream);

VOID
NtfsDereferenceStreamContext(
    _In_ PVolumeContextBlock VolCB,
    _In_ PStreamContextBlock StreamCB);

NTSTATUS
NtfsReferenceNameParent(
    _In_ PVolumeContextBlock VolCB,
    _In_ PUNICODE_STRING Name,
    _Out_ PStreamContextBlock* ParentStream,
    _Out_ PUNICODE_STRING LeafName);

typedef struct _NTFS_TUNNEL_NAME
{
    ULONGLONG ParentReference;
    ULONGLONG CreationTime;
    UNICODE_STRING LongName;
    UNICODE_STRING ShortName;
    WCHAR ShortBuffer[13];
    BOOLEAN Valid;
} NTFS_TUNNEL_NAME, *PNTFS_TUNNEL_NAME;

VOID
NtfsCaptureTunnelName(
    _In_ PVolumeContextBlock VolCB,
    _In_ PNtfsFileRecord File,
    _In_ PUNICODE_STRING Name,
    _Out_ PNTFS_TUNNEL_NAME Tunnel);

VOID
NtfsAddTunnelName(
    _In_ PVolumeContextBlock VolCB,
    _In_ PNTFS_TUNNEL_NAME Tunnel);

BOOLEAN
NtfsFindTunnelName(
    _In_ PVolumeContextBlock VolCB,
    _In_ ULONGLONG ParentReference,
    _In_ PUNICODE_STRING LeafName,
    _Out_ PNTFS_TUNNEL_NAME Tunnel);

VOID
NtfsApplyTunnelTime(
    _In_ PNtfsFileRecord File,
    _In_ PNTFS_TUNNEL_NAME Tunnel);

NTSTATUS
NtfsFindOpenLink(_In_ PVolumeContextBlock VolCB,
                 _In_ PFileContextBlock FileCB,
                 _Out_ PNTFS_NATIVE_LCB* Link);

VOID
NtfsSetLinkDeletePending(_In_ PFileContextBlock FileCB,
                         _In_ BOOLEAN DeletePending);

VOID
NtfsCleanupFailedCreate(_In_ PVolumeContextBlock VolCB,
                        _In_ PFileContextBlock FileCB,
                        _In_ PFILE_OBJECT FileObject);

VOID
NtfsRemoveOpenLink(_In_ PVolumeContextBlock VolCB,
                   _In_ PFileContextBlock FileCB);

NTSTATUS
NtfsCheckDirectoryOpenChildren(_In_ PVolumeContextBlock VolCB,
                               _In_ ULONGLONG DirectoryReference);

VOID
NtfsCancelShrink(_In_ PVolumeContextBlock VolCB,
                 _In_ PFILE_OBJECT FileObject);

NTSTATUS
NtfsRefreshDirectoryRecord(_In_ PVolumeContextBlock VolCB,
                            _In_ PFileContextBlock FileCB);

VOID
NtfsReportNameChange(_In_ PVolumeContextBlock VolCB,
                     _In_ ULONGLONG ParentReference,
                     _In_ PCUNICODE_STRING LeafName,
                     _In_ ULONG FilterMatch,
                     _In_ ULONG Action);

VOID
NtfsReportFileChange(_In_ PVolumeContextBlock VolCB,
                     _In_ PFileContextBlock FileCB,
                     _In_ ULONG FilterMatch,
                     _In_ ULONG Action);

NTSTATUS
NtfsQueryLxMetadata(_In_ PFileContextBlock FileCB,
                    _Inout_ PFILE_STAT_LX_INFORMATION Stat);

/*
 * Metadata lock statistics (debug builds, or NTFS_LOCK_STATS): for the
 * outermost acquire of each call site, how long the caller waited for the
 * gate and how long the lock was then held, as totals, maxima and
 * microsecond histograms. A summary goes to the debug log every
 * NtfsLockStatsIntervalSeconds (0 = never, the default; registry value
 * NtfsLockStatsSeconds, or set the variable in a debugger). Counters are
 * cumulative.
 */
#if DBG || defined(NTFS_LOCK_STATS)
#define NTFS_LOCK_STATS_ENABLED 1

extern ULONG NtfsLockStatsIntervalSeconds;

ULONG
NtfsLockStatsRegisterSite(_In_z_ PCSTR File,
                          _In_ ULONG Line);

VOID
NtfsLockStatsAcquired(_In_ PVolumeContextBlock VolCB,
                      _In_ ULONG Site,
                      _In_ LONGLONG WaitStart);

VOID
NtfsLockStatsReleasing(_In_ PVolumeContextBlock VolCB);

VOID
NtfsLockStatsMaybeReport(VOID);
#endif

static inline
VOID
NtfsAcquireMetadataAtSite(_In_ PVolumeContextBlock VolCB,
                          _In_ ULONG Site)
{
    if (!ExIsResourceAcquiredExclusiveLite(&VolCB->MetadataResource))
    {
#ifdef NTFS_LOCK_STATS_ENABLED
        LONGLONG WaitStart = KeQueryPerformanceCounter(NULL).QuadPart;
#endif
        ExfAcquirePushLockExclusive(&VolCB->MetadataGate);
        ExAcquireResourceExclusiveLite(&VolCB->MetadataResource, TRUE);
#ifdef NTFS_LOCK_STATS_ENABLED
        NtfsLockStatsAcquired(VolCB, Site, WaitStart);
#endif
        return;
    }
    ExAcquireResourceExclusiveLite(&VolCB->MetadataResource, TRUE);
}

static inline
VOID
NtfsReleaseMetadataInline(_In_ PVolumeContextBlock VolCB)
{
    BOOLEAN Last = ExIsResourceAcquiredSharedLite(&VolCB->MetadataResource) == 1;

    /* A read under this lock met corrupt on-disk structure: make the volume
     * dirty on the medium before the lock goes, so a crash before the next
     * write still gets the volume checked at boot. The dismount path clears
     * or keeps the flag itself (MarkClean). */
    if (Last && VolCB->DiskVolume && !VolCB->Dismounting && !VolCB->Dismounted)
        (void)NtfsVolumeCommitCorruptionDirty(VolCB->DiskVolume);

#ifdef NTFS_LOCK_STATS_ENABLED
    if (Last)
        NtfsLockStatsReleasing(VolCB);
#endif
    ExReleaseResourceLite(&VolCB->MetadataResource);
    if (Last)
    {
        ExfReleasePushLockExclusive(&VolCB->MetadataGate);
#ifdef NTFS_LOCK_STATS_ENABLED
        NtfsLockStatsMaybeReport();
#endif
    }
}

typedef struct _NTFS_TXF_OPEN
{
    struct _NTFS_TXF_TRANSACTION* Txf;
    UNICODE_STRING LogicalName;
    BOOLEAN Reader;
    BOOLEAN Staged;
} NTFS_TXF_OPEN, *PNTFS_TXF_OPEN;

VOID
NtfsTxfInitializeVolume(_Inout_ PVolumeContextBlock VolCB);

BOOLEAN
NtfsTxfVolumeSupported(_In_ PVolumeContextBlock VolCB);

NTSTATUS
NtfsTxfPrepareCreate(_In_ PDEVICE_OBJECT VolumeDeviceObject,
                     _In_ PIRP Irp,
                     _Inout_ PNTFS_TXF_OPEN Open);

NTSTATUS
NtfsTxfCheckOpen(_In_ PVolumeContextBlock VolCB,
                 _Inout_ PFileContextBlock FileCB,
                 _In_ PIO_STACK_LOCATION IrpSp,
                 _Inout_ PNTFS_TXF_OPEN Open);

VOID
NtfsTxfReleaseOpen(_Inout_ PNTFS_TXF_OPEN Open);

VOID
NtfsTxfReleaseFileContext(_In_ PVolumeContextBlock VolCB,
                          _Inout_ PFileContextBlock FileCB);

VOID
NtfsTxfCleanup(_In_ PVolumeContextBlock VolCB,
               _Inout_ PFileContextBlock FileCB);

NTSTATUS
NtfsTxfSetDisposition(_In_ PVolumeContextBlock VolCB,
                      _Inout_ PFileContextBlock FileCB,
                      _In_ ULONG Flags,
                      _Out_ PBOOLEAN Handled);

NTSTATUS
NtfsTxfRename(_In_ PVolumeContextBlock VolCB,
              _Inout_ PFileContextBlock FileCB,
              _In_opt_ PFileContextBlock TargetFileCB,
              _In_ PCUNICODE_STRING LeafName,
              _In_ BOOLEAN ReplaceIfExists,
              _In_ BOOLEAN Link);

NTSTATUS
NtfsTxfCheckNewName(_In_ PVolumeContextBlock VolCB,
                    _In_ PCUNICODE_STRING NewName);

PCUNICODE_STRING
NtfsTxfDisplayName(_In_ PFileContextBlock FileCB);

NTSTATUS
NtfsTxfNormalizedName(_In_ PVolumeContextBlock VolCB,
                      _In_ PFileContextBlock FileCB,
                      _Out_writes_(Capacity) PWCHAR Path,
                      _In_ ULONG Capacity,
                      _Out_ PULONG PathLength);

BOOLEAN
NtfsTxfKeepDirectoryEntry(_In_ PVolumeContextBlock VolCB,
                          _In_ PFileContextBlock FileCB,
                          _In_reads_(NameLength) PCWSTR Name,
                          _In_ USHORT NameLength);

NTSTATUS
NtfsTxfNextDirectoryEntry(_In_ PVolumeContextBlock VolCB,
                          _Inout_ PFileContextBlock FileCB,
                          _In_opt_ PUNICODE_STRING FileNameFilter,
                          _In_ FILE_INFORMATION_CLASS InformationClass,
                          _Out_writes_bytes_(*Length) PVOID Buffer,
                          _Inout_ PULONG Length,
                          _Out_ PULONG EntrySize);
#ifdef NTFS_LOCK_STATS_ENABLED
/* Each call site registers once and keeps its slot in a static. */
#define NtfsAcquireMetadata(VolCB)                                          \
    do                                                                      \
    {                                                                       \
        static ULONG NtfsLockSiteSlot;                                      \
        if (!NtfsLockSiteSlot)                                              \
            NtfsLockSiteSlot = NtfsLockStatsRegisterSite(__FILE__, __LINE__); \
        NtfsAcquireMetadataAtSite((VolCB), NtfsLockSiteSlot);               \
    } while (0)
#else
#define NtfsAcquireMetadata(VolCB) NtfsAcquireMetadataAtSite((VolCB), 0)
#endif
#define NtfsReleaseMetadata(VolCB) NtfsReleaseMetadataInline(VolCB)
