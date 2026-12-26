/*
 * PROJECT:     LiberNT NTFS library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Volume consistency check
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#include "ntfslib_new.h"
#include "ntfslib_new_internal.h"

#define CHECK_RECORD_CHUNK      64
/* Unreadable attribute lists rebuilt in one check, and the extension
 * records one rebuilt list may name. */
#define CHECK_LIST_REBUILDS     32
#define CHECK_LIST_EXTENSIONS   64

/* The longest path in a message, and how much is zeroed with one write. */
#define CHECK_PATH_LENGTH       1024
#define CHECK_ZERO_CHUNK        0x10000

/* How much one run may spend on lists that lack entries: records, streams and pairs of attributes looked at. */
#define CHECK_LIST_PAIR         16
#define CHECK_LIST_WORK         0x100000000ULL
#define CHECK_BITMAP_CHUNK      0x10000
#define CHECK_FIRST_USER_RECORD NTFS_FIRST_USER_FILE_RECORD
#define CHECK_FOLDER_DEPTH 4096
#define CHECK_FOLDER_READS 100000
#define CHECK_DOS_NAME 2
#define CHECK_RETRY_CLUSTERS    0x10000

namespace
{

struct CrossLink
{
    ULONGLONG Owner;
    ULONGLONG Vcn;
    ULONGLONG Lcn;
    ULONGLONG Length;
    ULONG Type;
    USHORT NameLength;
    WCHAR Name[256];
};

struct CorruptRecord
{
    ULONGLONG Number;
    ULONG Faults;
    BOOLEAN Readable;
};

struct DanglingEntry
{
    ULONGLONG Directory;
    ULONGLONG Target;
    USHORT NameLength;
    BOOLEAN Pending;    /* cut from an index block that is not written yet */
    BOOLEAN Removed;    /* gone from the index on disk */
    WCHAR Name[255];
};

struct LostFile
{
    ULONGLONG Number;
    ULONGLONG Parent;
    USHORT NameLength;
    WCHAR Name[NTFS_MAX_FILE_NAME_LENGTH + 1];
};

/* An index entry whose file lost this name */
struct LostName
{
    ULONGLONG Number;
    ULONG Length;
    ULONGLONG Value[(NTFS_FILE_NAME_VALUE_MAX + 7) / 8];
};

struct NameTally
{
    ULONG ExpectedHash;
    ULONG FoundHash;
    USHORT Expected;
    USHORT Found;
    USHORT Lost; /* of these, LostNames */
};

enum LostPartKind
{
    LostPartGap,        /* In the middle or at the end */
    LostPartStart,      /* The first one: size and valid length are gone too */
    LostPartUnusable,   /* A gap in a compressed or encrypted stream */
    LostPartAll         /* Nothing is left of the stream */
};

struct LostPart
{
    ULONGLONG Number;
    ULONGLONG FirstVcn;
    ULONGLONG Length;   /* In clusters */
    ULONGLONG DataSize;
    PWSTR Name;
    LostPartKind Kind;
    USHORT Flags;
    USHORT CompressionUnitSize;
    UCHAR NameLength;
    BOOLEAN AtEnd;
    BOOLEAN Blocked;    /* Reported, but not repaired */
};

class VolumeCheck
{
public:
    VolumeCheck(_In_ PVolume TargetVolume,
                _In_opt_ PNtfsCheckCallback Callback,
                _In_opt_ void* Context,
                _Out_ PNtfsCheckResult Result,
                _In_ ULONG CheckStage = 1)
        : V(TargetVolume), Report(Callback), ReportContext(Context), Out(Result), Stage(CheckStage)
    {
        V->ShapeVerifySuppressed++;
    }

    ~VolumeCheck()
    {
        V->ShapeVerifySuppressed--;
        delete[] UsedMap;
        delete[] CrossMap;
        delete[] MftBitmap;
        delete[] DirectoryMap;
        delete[] InUseMap;
        delete[] Sequence;
        delete[] Names;
        delete[] Records;
        delete[] MendBuffer;
        delete[] StaleSizeMap;
        delete[] Dangling;
        delete[] Corrupt;
        delete[] Orphans;
        delete[] LostNames;
        delete[] Lost;
        delete[] CrossLinks;
        delete[] NameKeys;
        delete[] NameKeyUsed;
        delete[] ExtensionOwner;
        delete[] AttrListMap;
        delete[] ExtendedMap;
        delete[] LiveBeyondMap;
        for (ULONG Index = 0; Index < LostPartCount; Index++)
            delete[] LostParts[Index].Name;
        delete[] LostParts;
        delete[] PathBuffer;
        delete[] ListedMap;
        delete[] UnlistedMap;
    }

    NTSTATUS Run(_In_ BOOLEAN Repair);

    /* Lost clusters were kept for the next pass. */
    BOOLEAN NextPassNeeded = FALSE;

private:
    PVolume V;
    ULONGLONG AllocatedAtStart = 0;
    PNtfsCheckCallback Report;
    void* ReportContext;
    PNtfsCheckResult Out;
    ULONG Stage;
    ULONG LastPercent = ~0UL;

    ULONG ClusterSize = 0;
    ULONG RecordSize = 0;
    ULONGLONG ClusterCount = 0;
    ULONGLONG RecordCount = 0;
    ULONGLONG StructuralErrors = 0;
    ULONGLONG WaitingFaults = 0;    /* of torn records that the next pass frees */
    /* The first file records that raised a structural problem, to name the
     * one that keeps the index and bitmap repairs off. */
    ULONGLONG Blockers[16];
    ULONG BlockerCount = 0;
    BOOLEAN RepairIndexes = FALSE;
    BOOLEAN RepairRecords = FALSE;
    BOOLEAN MftBitmapChanged = FALSE;
    ULONG MftBitmapFixes = 0;
    ULONG RecordFaults = 0;
    CorruptRecord* Corrupt = NULL;
    ULONG CorruptCount = 0;
    ULONG CorruptCapacity = 0;
    ULONGLONG* Orphans = NULL;
    CrossLink* CrossLinks = NULL;
    ULONG CrossLinkCount = 0;
    ULONG CrossLinkCapacity = 0;
    ULONG OrphanCount = 0;
    ULONG OrphanCapacity = 0;
    LostName* LostNames = NULL;
    ULONG LostNameCount = 0;
    ULONG LostNameCapacity = 0;
    NTSTATUS LostNameStatus = STATUS_SUCCESS;
    LostFile* Lost = NULL;
    ULONG LostCount = 0;
    BOOLEAN UsnSeen = FALSE;
    ULONG LostCapacity = 0;
    ULONGLONG* NameKeys = NULL;
    ULONG NameKeyCount = 0;
    ULONG NameKeyCapacity = 0;
    BOOLEAN NameKeysIncomplete = FALSE;
    PULONG ExtensionOwner = NULL;
    PUCHAR AttrListMap = NULL;
    /* Bases that some record, valid or faulted, names as its base. */
    PUCHAR ExtendedMap = NULL;
    /* One bit per name key: an index entry already counted for it. */
    PUCHAR NameKeyUsed = NULL;

    /* MFT bitmap bits past the end of the $MFT data (CheckRecordsBeyondMft). */
    ULONGLONG BitmapBits = 0;
    PUCHAR LiveBeyondMap = NULL;
    ULONG BeyondRanges = 0;
    ULONG DanglingFailures = 0;

    DanglingEntry* Dangling = NULL;
    ULONG DanglingCount = 0;
    ULONG PendingCuts = 0;
    ULONG DanglingCapacity = 0;

    PUCHAR UsedMap = NULL;
    PUCHAR CrossMap = NULL;
    PUCHAR MftBitmap = NULL;
    ULONG MftBitmapLength = 0;
    PUCHAR DirectoryMap = NULL;
    PUCHAR InUseMap = NULL;
    PUSHORT Sequence = NULL;
    NameTally* Names = NULL;
    PUCHAR Records = NULL;
    /* One file record, then the NUL-terminated name of its file. */
    PUCHAR MendBuffer = NULL;
    PWSTR MendName = NULL;
    /* The folder IsBelowRoot looked at last, and all its reads: a damaged tree must not hold up a start for hours. */
    ULONGLONG LastFolder = ~0ULL;
    BOOLEAN LastFolderBelowRoot = FALSE;
    ULONG FolderReads = 0;
    /* Clusters the size of $Bitmap covers, or all if it is unknown. */
    ULONGLONG BitmapClusters = ~0ULL;
    /* Files whose unnamed $DATA was replaced by an empty one. */
    PUCHAR StaleSizeMap = NULL;
    /* Streams that lost a part with a damaged extension record. */
    LostPart* LostParts = NULL;
    ULONG LostPartCount = 0;
    ULONG LostPartCapacity = 0;
    PWSTR PathBuffer = NULL;
    /* Extension records that a list names, and files with one that theirs does not. */
    ULONGLONG ListWork = 0;
    PUCHAR ListedMap = NULL;
    PUCHAR UnlistedMap = NULL;

    static BOOLEAN TestBit(_In_ const UCHAR* Map, _In_ ULONGLONG Bit)
    {
        return (Map[Bit >> 3] & (1 << (Bit & 7))) != 0;
    }

    static void SetBit(_Inout_ PUCHAR Map, _In_ ULONGLONG Bit)
    {
        Map[Bit >> 3] |= (UCHAR)(1 << (Bit & 7));
    }

    static void ClearBit(_Inout_ PUCHAR Map, _In_ ULONGLONG Bit)
    {
        Map[Bit >> 3] &= (UCHAR)~(1 << (Bit & 7));
    }

    static PUCHAR AllocateMap(_In_ ULONGLONG Bits)
    {
        ULONGLONG Bytes = (Bits + 7) / 8;
        PUCHAR Map;

        if (Bytes == 0 || Bytes > MAXULONG)
            return NULL;
        Map = new(PagedPool, TAG_NTFS) UCHAR[(ULONG)Bytes];
        if (Map)
            RtlZeroMemory(Map, (ULONG)Bytes);
        return Map;
    }

    static ULONG HashName(_In_ const FileNameEx* Name)
    {
        const UCHAR* Bytes = reinterpret_cast<const UCHAR*>(Name);
        ULONG Hash = 2166136261u;
        ULONG Length = FIELD_OFFSET(FileNameEx, Name) + Name->NameLength * sizeof(WCHAR);

        for (ULONG Index = 0; Index < sizeof(Name->ParentFileReference); Index++)
            Hash = (Hash ^ Bytes[Index]) * 16777619u;
        for (ULONG Index = FIELD_OFFSET(FileNameEx, NameLength); Index < Length; Index++)
            Hash = (Hash ^ Bytes[Index]) * 16777619u;
        return Hash;
    }

    /* Not through Event(), which counts what it does not know as a problem. */
    void Progress(_In_ ULONGLONG Done, _In_ ULONG From, _In_ ULONG Span)
    {
        ULONG Percent = From + (ULONG)(Done * Span / RecordCount);

        if (Report && Percent != LastPercent)
        {
            LastPercent = Percent;
            Report(ReportContext, NtfsCheckProgress, Stage, Percent);
        }
    }

    void Event(_In_ NtfsCheckEvent Kind, _In_ ULONGLONG Arg1, _In_ ULONGLONG Arg2)
    {
        if (Kind != NtfsCheckLostClustersFreed && Kind != NtfsCheckUsedClustersClaimed &&
            Kind != NtfsCheckIndexEntryFixed && Kind != NtfsCheckIndexEntryRemoved &&
            Kind != NtfsCheckRecordFreed && Kind != NtfsCheckRecordBitmapFixed &&
            Kind != NtfsCheckNameRelinked && Kind != NtfsCheckCrossLinkResolved &&
            Kind != NtfsCheckLostAndFound && Kind != NtfsCheckFileRecovered &&
            Kind != NtfsCheckAttributeListFixed && Kind != NtfsCheckDataAttributeInserted &&
            Kind != NtfsCheckLostNameRemoved && Kind != NtfsCheckRepairsBlocked &&
            Kind != NtfsCheckNameRelinkFailed && Kind != NtfsCheckNameFoundUncounted &&
            Kind != NtfsCheckAttributeListRemoved && Kind != NtfsCheckIndexReset &&
            Kind != NtfsCheckIndexEntryNotRemoved && Kind != NtfsCheckMftBitmapNotWritten &&
            Kind != NtfsCheckRecordKept &&
            Kind != NtfsCheckAttributeListRebuilt && Kind != NtfsCheckClusterRangeNotRepaired &&
            Kind != NtfsCheckBitmapRepairDeferred && Kind != NtfsCheckAttributeListOffsetFixed &&
            Kind != NtfsCheckAttributeListOffsetBad &&
            Kind != NtfsCheckAttributeDeleted && Kind != NtfsCheckAttributesTruncated &&
            Kind != NtfsCheckDamagedFileName && Kind != NtfsCheckIndexFileMade &&
            Kind != NtfsCheckUsnCleared && Kind != NtfsCheckObjectIdDeleted &&
            Kind != NtfsCheckStreamPartZeroed && Kind != NtfsCheckStreamEmptied &&
            Kind != NtfsCheckAttributesCorrected && Kind != NtfsCheckValidLengthLowered &&
            Kind != NtfsCheckSecurityIndexFixed && Kind != NtfsCheckNameRestored)
        {
            Out->Errors++;
            Out->FoundErrors++;
        }
        if (Kind == NtfsCheckRecordCorrupt || Kind == NtfsCheckBadRunList ||
            Kind == NtfsCheckClusterOutOfRange || Kind == NtfsCheckCrossLinked)
        {
            StructuralErrors++;
            /* Every structural event names its file record in Arg1. */
            if (BlockerCount < RTL_NUMBER_OF(Blockers) &&
                (BlockerCount == 0 || Blockers[BlockerCount - 1] != Arg1))
            {
                Blockers[BlockerCount++] = Arg1;
            }
        }
        if (Kind == NtfsCheckRecordCorrupt || Kind == NtfsCheckBadRunList ||
            Kind == NtfsCheckClusterOutOfRange)
        {
            RecordFaults++;
        }
        if (Report)
            Report(ReportContext, Kind, Arg1, Arg2);
    }

    NTSTATUS LoadMftBitmap();
    void LoadBitmapSize();
    NTSTATUS ReadRecords(_In_ ULONGLONG First, _In_ ULONG Count);
    void CheckRecord(_In_ ULONGLONG Number, _Inout_ PUCHAR Record);
    NTSTATUS CheckRecordsBeyondMft();
    void ReportBeyondRange(_In_ ULONGLONG First, _In_ ULONGLONG Count);
    BOOLEAN IsLiveBeyondMft(_In_ ULONGLONG Number);
    void CheckAttributes(_In_ ULONGLONG Number, _In_ ULONGLONG Owner, _In_ PUCHAR Record);
    static BOOLEAN DecodeRun(_Inout_ const UCHAR** Run, _In_ const UCHAR* End, _Inout_ PULONGLONG Lcn,
                             _Out_ PULONGLONG Length, _Out_ PBOOLEAN Mapped);
    void CheckRunList(_In_ ULONGLONG Number, _In_ ULONGLONG Owner, _In_ PAttribute Attr);
    BOOLEAN IsAttributeDamaged(_In_ PAttribute Attr, _Out_ NtfsCheckEvent* Kind, _Out_ PULONGLONG Detail);
    void MendRecord(_In_ ULONGLONG Number, _Inout_ PUCHAR Record);
    BOOLEAN CorrectNumbers(_Inout_ PAttribute Attr, _Inout_ PBOOLEAN Delete, _Out_ NtfsCheckEvent* Kind, _Out_ PULONGLONG Detail);
    BOOLEAN IsBelowRoot(_In_ ULONGLONG Reference);
    void UpdateEntrySizes();
    NTSTATUS DeleteExtendFile(_In_ PCWSTR Name);
    void MakeLinkIndexes();
    NTSTATUS CheckSecurityIndexes();
    void ClearUsns();
    NTSTATUS FillLinkIndexes(_In_ BOOLEAN ObjectIds, _In_ BOOLEAN ReparsePoints);
    void CheckNonResidentSizes(_In_ ULONGLONG Number, _In_ BOOLEAN WholeMapping, _In_ PAttribute Attr);
    struct ClusterRange
    {
        ULONGLONG Lcn;
        ULONGLONG Length;
    };

    struct RangeList
    {
        ClusterRange* Ranges;
        ULONG Count;
        ULONG Capacity;
    };

    static BOOLEAN AddRange(_Inout_ RangeList* List, _In_ ULONGLONG Lcn);
    NTSTATUS CheckBitmap(_In_ BOOLEAN Repair);
    NTSTATUS RepairRange(_In_ BOOLEAN Claim, _In_ ULONGLONG Lcn, _In_ ULONGLONG Count, _In_ BOOLEAN Account);
    BOOLEAN RepairRangeOrReport(_In_ BOOLEAN Claim, _In_ ULONGLONG Lcn, _In_ ULONGLONG Count);
    BOOLEAN RecordHasName(_In_ ULONGLONG Ordinal, _In_ const FileNameEx* Key, _In_ ULONG KeyLength);
    NTSTATUS WriteStreamRange(_In_ PDataRun Runs, _In_ ULONGLONG Offset, _In_ ULONG Length, _In_ PUCHAR Data);
    BOOLEAN RememberDangling(_In_ ULONGLONG Directory, _In_ ULONGLONG Target, _In_ const FileNameEx* Key);
    void SettlePendingCuts(_In_ BOOLEAN Written);
    BOOLEAN IsStillReferenced(_In_ ULONGLONG Number);
    void RememberCorrupt(_In_ ULONGLONG Number, _In_ ULONG Faults, _In_ BOOLEAN Readable);
    void RememberOrphan(_In_ ULONGLONG Number);
    NTSTATUS WriteMftBitmap();
    void CommitMftBitmap(_In_ BOOLEAN IndexesRepaired);
    BOOLEAN IsMappingComplete(_In_ PFileRecord File, _In_ PAttribute Attr);
    BOOLEAN IsCompleteWithout(_In_ PFileRecord Base, _In_ ULONGLONG Extension);
    BOOLEAN IsRepeatedInBase(_In_ PFileRecord Base, _In_ ULONGLONG Extension, _In_ const UCHAR* Record);
    BOOLEAN IsStaleExtension(_In_ ULONGLONG Number, _In_ ULONGLONG BaseReference, _In_ const UCHAR* Record);
    void PlanRecordFrees();
    void RepairRecordsPass();
    void RestoreLostNames();
    void DropTakenNames();
    void RelinkOrphans();
    void RememberLost(_In_ ULONGLONG Number, _In_ const FileNameEx* Name);
    void RememberNameKey(_In_ ULONGLONG Owner, _In_ ULONG Hash);
    void SortNameKeys();
    BOOLEAN HasNameKey(_In_ ULONGLONG Owner, _In_ ULONG Hash);
    enum NameMatch
    {
        NameAbsent,
        NameFresh,
        NameRepeated
    };
    NameMatch ConsumeNameKey(_In_ ULONGLONG Owner, _In_ ULONG Hash);
    static NameMatch CompareNames(_In_ const FileNameEx* Known, _In_ const FileNameEx* Name, _In_ BOOLEAN IsDirectory);
    NameMatch MatchLostName(_In_ ULONGLONG Number, _In_ const FileNameEx* Name, _In_ ULONG Length);
    BOOLEAN IsInside(_In_ ULONGLONG Folder, _In_ ULONGLONG Number);
    static BOOLEAN KeepListEntry(_In_ void* Context, _In_ const AttributeListEx* Entry);
    BOOLEAN HasExtensions(_In_ ULONGLONG Base);
    BOOLEAN CollapseList(_In_ PFileRecord File);
    void CheckAttributeLists();
    static BOOLEAN MarkListedRecord(_In_ void* Context, _In_ const AttributeListEx* Entry);
    static BOOLEAN AddNewRecord(_In_ void* Context, _In_ const AttributeListEx* Entry);
    static BOOLEAN CollectPiece(_In_ void* Context, _In_ const AttributeListEx* Entry);
    void FindUnlistedRecords();
    BOOLEAN FindLostParts(_In_ PFileRecord File, _In_ ULONGLONG Number);
    BOOLEAN RestoreListEntries(_In_ PFileRecord File, _In_ ULONGLONG Number);
    BOOLEAN IsPartElsewhere(_In_ const LostPart* Part);
    void CheckLostParts(_In_ PFileRecord File, _In_ ULONGLONG Number, _In_ ULONG Known, _In_ BOOLEAN Consistent);
    void RememberLostPart(_In_ const LostPart* Part);
    void ForgetLostParts(_In_ ULONG Keep);
    PCWSTR BuildPath(_In_ ULONGLONG Number);
    void ReportLostPart(_In_ NtfsCheckEvent Kind, _In_ const LostPart* Part);
    NTSTATUS FillLostPart(_In_ PFileRecord File, _In_ const LostPart* Part);
    void RepairLostParts();
    void RebuildAttributeLists(_In_reads_(Count) const ULONGLONG* Bases, _In_ ULONG Count);
    struct WalkFrame
    {
        ULONG Block;
        PIndexEntry Low;
        PIndexEntry High;
    };
    struct IndexWalk
    {
        ULONGLONG Directory;
        PUCHAR Bitmap;
        ULONGLONG BitmapBits;
        PUCHAR Valid;
        PUCHAR Linked;
        WalkFrame* Stack;
        /* Per block: the offset of a tail of keys above the node's range,
         * which a split cut short leaves in the left node; 0 if none. For
         * an internal node, the child its END keeps; ~0 for a leaf. */
        PULONG Trim;
        PULONGLONG TrimChild;
        /* What a lookup from the root walks, to tell a cut node's names are
         * held elsewhere: the allocation and the root's header. */
        PUCHAR Allocation;
        PIndexNodeHeader RootHeader;
        ULONG Depth;
        ULONG Blocks;
        ULONG BlockSize;
        ULONG VcnSize;
        ULONG InUse;
        ULONG Problems;
        BOOLEAN Unwalkable;
        BOOLEAN CaseSensitive;
    };
    static BOOLEAN KeyName(_In_ PIndexEntry Entry, _Out_ PUNICODE_STRING Name);
    BOOLEAN KeyInRange(_In_ IndexWalk* Walk, _In_ PUNICODE_STRING Name, _In_opt_ PIndexEntry Low, _In_opt_ PIndexEntry High);
    BOOLEAN KeyCompare(_In_ IndexWalk* Walk, _In_ PUNICODE_STRING Name, _In_opt_ PIndexEntry Bound, _Out_ LONG* Result);
    BOOLEAN KeyAbove(_In_ IndexWalk* Walk, _In_ PUNICODE_STRING Name, _In_opt_ PIndexEntry High);
    ULONG FindSplitTail(_In_ IndexWalk* Walk,
                        _In_ PIndexNodeHeader Node,
                        _In_opt_ PIndexEntry Low,
                        _In_opt_ PIndexEntry High);
    ULONG AcceptTail(_In_ IndexWalk* Walk, _In_ PIndexNodeHeader Node, _In_opt_ PIndexEntry Low, _In_ ULONG Start);
    BOOLEAN KeyReachable(_In_ IndexWalk* Walk, _In_ PUNICODE_STRING Name);
    void VerifyWholeCuts(_Inout_ IndexWalk* Walk);
    void LinkChild(_Inout_ IndexWalk* Walk, _In_ ULONGLONG Vcn, _In_opt_ PIndexEntry Low, _In_opt_ PIndexEntry High);
    void WalkIndexNode(_Inout_ IndexWalk* Walk,
                       _In_ PIndexNodeHeader Node,
                       _In_ ULONG Available,
                       _In_ ULONG NodeBlock,
                       _In_ ULONGLONG NodeVcn,
                       _In_opt_ PIndexEntry Low,
                       _In_opt_ PIndexEntry High);
    void RecoverLostFiles();
    void RememberCrossLink(_In_ ULONGLONG Owner, _In_ PAttribute Attr, _In_ ULONGLONG Vcn, _In_ ULONGLONG Lcn, _In_ ULONGLONG Length);
    void ResolveCrossLinks();
    void RemoveDangling();
    NTSTATUS LoadLiveRecord(_In_ ULONGLONG Number, _Out_ PFileRecord* File);
    ULONG CheckIndexEntries(_In_ ULONGLONG Directory,
                            _In_ PIndexNodeHeader Node,
                            _In_ ULONG Available,
                            _In_ ULONGLONG Vcn,
                            _In_ BOOLEAN AllowFix,
                            _In_ BOOLEAN AllowCut);
    void CheckDirectory(_In_ ULONGLONG Directory);
};

NTSTATUS
VolumeCheck::LoadMftBitmap()
{
    PFileRecord MftFile;
    PAttribute BitmapAttr;
    NTSTATUS Status;

    Status = V->MFT->GetFileAttributeFromFileRecordNumber(TypeBitmap, NULL, _MFT, &MftFile, &BitmapAttr);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = MftFile->ReadAttributeAlloc(BitmapAttr, &MftBitmap, &MftBitmapLength);
    delete MftFile;
    if (NT_SUCCESS(Status) && (ULONGLONG)MftBitmapLength * 8 < RecordCount)
        Status = STATUS_FILE_CORRUPT_ERROR;
    return Status;
}

void
VolumeCheck::LoadBitmapSize()
{
    PFileRecord File;
    PAttribute Attr;

    if (!NT_SUCCESS(V->MFT->GetFileAttributeFromFileRecordNumber(TypeData, NULL, _Bitmap, &File, &Attr)))
        return;
    if (Attr->IsNonResident && Attr->NonResident.DataSize < (~0ULL >> 3))
        BitmapClusters = Attr->NonResident.DataSize * 8;
    else if (!Attr->IsNonResident)
        BitmapClusters = (ULONGLONG)Attr->Resident.DataLength * 8;
    delete File;
}

NTSTATUS
VolumeCheck::ReadRecords(_In_ ULONGLONG First, _In_ ULONG Count)
{
    ULONG Index = 0;
    NTSTATUS Status = STATUS_SUCCESS;

    while (NT_SUCCESS(Status) && Index < Count)
    {
        ULONGLONG Start, Next;
        ULONG Run = 1;

        Status = V->MFT->GetFileRecordDiskOffset(First + Index, &Start);
        while (NT_SUCCESS(Status) && Index + Run < Count &&
               NT_SUCCESS(V->MFT->GetFileRecordDiskOffset(First + Index + Run, &Next)) &&
               Next == Start + (ULONGLONG)Run * RecordSize)
        {
            Run++;
        }
        if (NT_SUCCESS(Status))
            Status = V->ReadVolume(Start, Run * RecordSize, Records + Index * RecordSize);
        Index += Run;
    }
    return Status;
}

/* Decodes one mapping pair and moves Run past it; FALSE if it is malformed. */
BOOLEAN
VolumeCheck::DecodeRun(_Inout_ const UCHAR** Run, _In_ const UCHAR* End, _Inout_ PULONGLONG Lcn,
                       _Out_ PULONGLONG Length, _Out_ PBOOLEAN Mapped)
{
    const UCHAR* Pair = *Run + 1;
    ULONG LengthBytes = **Run & 0x0F;
    ULONG OffsetBytes = **Run >> 4;
    LONGLONG Delta = 0;

    *Length = 0;
    *Mapped = OffsetBytes != 0;
    if (LengthBytes == 0 || LengthBytes > 8 || OffsetBytes > 8 ||
        (ULONG)(End - Pair) < LengthBytes + OffsetBytes)
    {
        return FALSE;
    }
    /*
     * A run length is a signed value: a top bit in its last byte makes
     * it negative, and readers reject the whole mapping. Decoding it
     * unsigned would accept, say, 161 clusters written as the single
     * byte 0xA1, which every reader takes as -95.
     */
    if (Pair[LengthBytes - 1] & 0x80)
        return FALSE;
    for (ULONG Index = 0; Index < LengthBytes; Index++)
        *Length |= (ULONGLONG)Pair[Index] << (Index * 8);
    Pair += LengthBytes;
    if (*Length == 0)
        return FALSE;
    if (OffsetBytes)
    {
        for (ULONG Index = 0; Index < OffsetBytes; Index++)
            Delta |= (LONGLONG)((ULONGLONG)Pair[Index] << (Index * 8));
        if (Pair[OffsetBytes - 1] & 0x80)
            Delta |= (LONGLONG)(~0ULL << (OffsetBytes * 8 - 1) << 1);
        *Lcn += (ULONGLONG)Delta;
    }
    *Run = Pair + OffsetBytes;
    return TRUE;
}

void
VolumeCheck::CheckRunList(_In_ ULONGLONG Number, _In_ ULONGLONG Owner, _In_ PAttribute Attr)
{
    const UCHAR* Run;
    const UCHAR* End;
    ULONGLONG Vcn = Attr->NonResident.FirstVCN;
    ULONGLONG Lcn = 0;

    if (Attr->NonResident.DataRunsOffset >= Attr->Length)
    {
        Event(NtfsCheckBadRunList, Number, Attr->AttributeType);
        return;
    }

    Run = reinterpret_cast<const UCHAR*>(Attr) + Attr->NonResident.DataRunsOffset;
    End = reinterpret_cast<const UCHAR*>(Attr) + Attr->Length;
    while (Run < End && *Run)
    {
        ULONGLONG Length;
        BOOLEAN Mapped;

        if (!DecodeRun(&Run, End, &Lcn, &Length, &Mapped))
        {
            Event(NtfsCheckBadRunList, Number, Attr->AttributeType);
            return;
        }
        if (Mapped)
        {
            if (Lcn >= ClusterCount || Length > ClusterCount - Lcn)
            {
                Event(NtfsCheckClusterOutOfRange, Number, Lcn);
                return;
            }
            ULONGLONG FirstShared = 0;
            BOOLEAN Shared = FALSE;

            for (ULONGLONG Cluster = Lcn; Cluster < Lcn + Length; Cluster++)
            {
                if (TestBit(UsedMap, Cluster))
                {
                    if (!Shared)
                        FirstShared = Cluster;
                    Shared = TRUE;
                    if (CrossMap)
                        SetBit(CrossMap, Cluster);
                    continue;
                }
                SetBit(UsedMap, Cluster);
                Out->UsedClusters++;
            }
            if (Shared)
            {
                Event(NtfsCheckCrossLinked, Number, FirstShared);
                RememberCrossLink(Owner, Attr, Vcn, Lcn, Length);
            }
        }
        Vcn += Length;
    }

    if (Vcn != Attr->NonResident.LastVCN + 1)
        Event(NtfsCheckBadRunList, Number, Attr->AttributeType);
}

/*
 * The sizes of a non-resident attribute are only kept in its first segment.
 * Data size never exceeds allocated size, initialized size never exceeds data
 * size, and the allocation is whole clusters. When the segment is the whole
 * attribute (a base record without an attribute list), its mapping must also
 * cover exactly the allocated size. A data size past the mapping makes the
 * tail of the stream unreadable. Reported only; nothing is changed.
 */
void
VolumeCheck::CheckNonResidentSizes(_In_ ULONGLONG Number, _In_ BOOLEAN WholeMapping, _In_ PAttribute Attr)
{
    ULONGLONG Allocated = Attr->NonResident.AllocatedSize;

    if (Attr->NonResident.FirstVCN != 0)
        return;
    if (Attr->NonResident.DataSize > Allocated ||
        Attr->NonResident.InitalizedDataSize > Attr->NonResident.DataSize ||
        (ClusterSize != 0 && Allocated % ClusterSize != 0))
    {
        Event(NtfsCheckAttributeSizeInvalid, Number, Attr->AttributeType);
        return;
    }
    /* LastVCN + 1 wraps to 0 for an empty mapping, matching an allocation of 0. */
    if (WholeMapping && ClusterSize != 0 &&
        (Attr->NonResident.LastVCN + 1) * (ULONGLONG)ClusterSize != Allocated)
    {
        Event(NtfsCheckAttributeMappingMismatch, Number, Attr->AttributeType);
    }
}

void
VolumeCheck::CheckAttributes(_In_ ULONGLONG Number, _In_ ULONGLONG Owner, _In_ PUCHAR Record)
{
    PFileRecordHeader Header = reinterpret_cast<PFileRecordHeader>(Record);
    ULONG Offset = Header->AttributeOffset;
    BOOLEAN HasList = FALSE;

    while (Offset + sizeof(ULONG) <= Header->ActualSize)
    {
        PAttribute Attr = reinterpret_cast<PAttribute>(Record + Offset);

        if (Attr->AttributeType == TypeAttributeEndMarker)
            return;
        if (Offset + FIELD_OFFSET(Attribute, Resident) > Header->ActualSize ||
            Attr->Length < FIELD_OFFSET(Attribute, Resident) + 8 || (Attr->Length & 7) != 0 ||
            Attr->Length > Header->ActualSize - Offset ||
            (Attr->NameLength && (ULONG)Attr->NameOffset + Attr->NameLength * sizeof(WCHAR) > Attr->Length))
        {
            Event(NtfsCheckRecordCorrupt, Number, Offset);
            return;
        }

        if (Attr->AttributeType == TypeAttributeList && Owner == Number)
        {
            SetBit(AttrListMap, Number);
            HasList = TRUE;
        }

        if (Attr->IsNonResident)
        {
            if (Attr->Length < FIELD_OFFSET(Attribute, NonResident.CompressedDataSize))
            {
                Event(NtfsCheckRecordCorrupt, Number, Offset);
                return;
            }
            CheckRunList(Number, Owner, Attr);
            CheckNonResidentSizes(Number, Owner == Number && !HasList, Attr);
        }
        else
        {
            if ((ULONG)Attr->Resident.DataOffset + Attr->Resident.DataLength > Attr->Length)
            {
                Event(NtfsCheckRecordCorrupt, Number, Offset);
                return;
            }
            if (Attr->AttributeType == TypeFileName)
            {
                const FileNameEx* Name =
                    reinterpret_cast<const FileNameEx*>(reinterpret_cast<PUCHAR>(Attr) + Attr->Resident.DataOffset);

                if (Attr->Resident.DataLength < FIELD_OFFSET(FileNameEx, Name) ||
                    Attr->Resident.DataLength < FIELD_OFFSET(FileNameEx, Name) + Name->NameLength * sizeof(WCHAR))
                {
                    Event(NtfsCheckRecordCorrupt, Number, Offset);
                    return;
                }
                Names[Owner].Expected++;
                Names[Owner].ExpectedHash += HashName(Name);
                RememberNameKey(Owner, HashName(Name));
            }
            else if (Attr->AttributeType == TypeStandardInformation &&
                     Attr->Resident.DataLength >= sizeof(StandardInformationEx))
            {
                UsnSeen |= reinterpret_cast<PStandardInformationEx>(reinterpret_cast<PUCHAR>(Attr) +
                                                                    Attr->Resident.DataOffset)->UpdateSequenceNumber != 0;
            }
            else if (Attr->AttributeType == TypeIndexRoot && Attr->NameLength == 4 &&
                     RtlCompareMemory(reinterpret_cast<PUCHAR>(Attr) + Attr->NameOffset, L"$I30", 8) == 8)
            {
                SetBit(DirectoryMap, Owner);
            }
        }
        Offset += Attr->Length;
    }

    Event(NtfsCheckRecordCorrupt, Number, Offset);
}

/* The damage that makes Windows 11 chkdsk delete an attribute. The header is known to be valid. */
BOOLEAN
VolumeCheck::IsAttributeDamaged(_In_ PAttribute Attr, _Out_ NtfsCheckEvent* Kind, _Out_ PULONGLONG Detail)
{
    const UCHAR* Run = reinterpret_cast<const UCHAR*>(Attr) + Attr->NonResident.DataRunsOffset;
    const UCHAR* End = reinterpret_cast<const UCHAR*>(Attr) + Attr->Length;
    ULONGLONG Limit = BitmapClusters > ClusterCount ? BitmapClusters : ClusterCount;
    ULONGLONG Vcn = Attr->NonResident.FirstVCN;
    ULONGLONG Lcn = 0;

    *Kind = NtfsCheckBadRunList;
    *Detail = Attr->AttributeType;
    if (Attr->NonResident.DataRunsOffset >= Attr->Length)
        return TRUE;
    while (Run < End && *Run)
    {
        ULONGLONG Length;
        BOOLEAN Mapped;

        if (!DecodeRun(&Run, End, &Lcn, &Length, &Mapped))
            return TRUE;
        /* ClusterCount comes from the boot sector alone. If $Bitmap covers the run, that
         * number may be the wrong one, and the file intact: it is only reported. */
        if (Mapped && (Lcn >= Limit || Length > Limit - Lcn))
        {
            *Kind = NtfsCheckClusterOutOfRange;
            *Detail = Lcn;
            return TRUE;
        }
        Vcn += Length;
    }
    if (Vcn != Attr->NonResident.LastVCN + 1)
        return TRUE;

    *Kind = NtfsCheckAttributeSizeInvalid;
    return Attr->NonResident.FirstVCN == 0 && Attr->NonResident.DataSize > Attr->NonResident.AllocatedSize;
}

/* TRUE if the folders above end at the root; FALSE for $Extend and all below it, or a broken path. */
BOOLEAN
VolumeCheck::IsBelowRoot(_In_ ULONGLONG Reference)
{
    PUCHAR Folder = new(PagedPool, TAG_NTFS) UCHAR[RecordSize];
    PFileRecordHeader Header = reinterpret_cast<PFileRecordHeader>(Folder);
    BOOLEAN Below = FALSE;

    if (Reference == LastFolder)
    {
        delete[] Folder;
        return LastFolderBelowRoot;
    }
    LastFolder = Reference;
    for (ULONG Depth = 0; Folder && Depth < CHECK_FOLDER_DEPTH && FolderReads < CHECK_FOLDER_READS; Depth++, FolderReads++)
    {
        ULONGLONG Number = Reference & 0x0000FFFFFFFFFFFFULL;
        USHORT Expected = (USHORT)(Reference >> 48);
        BOOLEAN Found = FALSE;
        ULONGLONG DiskOffset;
        ULONG Offset;

        Below = Number == _Root;
        if (Number < CHECK_FIRST_USER_RECORD || Number >= RecordCount ||
            !NT_SUCCESS(V->MFT->GetFileRecordDiskOffset(Number, &DiskOffset)) ||
            !NT_SUCCESS(V->ReadVolume(DiskOffset, RecordSize, Folder)) ||
            RtlCompareMemory(Header->Header.TypeID, "FILE", 4) != 4 ||
            !NT_SUCCESS(NtfsApplyFixup(&Header->Header, RecordSize, V->BytesPerSector)) ||
            (Header->Flags & (FR_IN_USE | FR_IS_DIRECTORY)) != (FR_IN_USE | FR_IS_DIRECTORY) ||
            (Expected && Header->SequenceNumber != Expected) || Header->ActualSize > RecordSize)
        {
            break;
        }
        for (Offset = Header->AttributeOffset; !Found && Offset + FIELD_OFFSET(Attribute, Resident) + 8 <= Header->ActualSize;)
        {
            PAttribute Attr = reinterpret_cast<PAttribute>(Folder + Offset);

            if (Attr->AttributeType == TypeAttributeEndMarker || (Offset & 7) != 0 ||
                Attr->Length < FIELD_OFFSET(Attribute, Resident) + 8 || Attr->Length > Header->ActualSize - Offset)
            {
                break;
            }
            if (Attr->AttributeType == TypeFileName && !Attr->IsNonResident &&
                Attr->Resident.DataLength >= FIELD_OFFSET(FileNameEx, Name) &&
                (ULONG)Attr->Resident.DataOffset + FIELD_OFFSET(FileNameEx, Name) <= Attr->Length)
            {
                Reference = reinterpret_cast<const FileNameEx*>(Folder + Offset + Attr->Resident.DataOffset)->ParentFileReference;
                Found = TRUE;
            }
            Offset += Attr->Length;
        }
        if (!Found)
            break;
    }
    delete[] Folder;
    LastFolderBelowRoot = Below;
    return Below;
}

/* For a $DATA whose run list is sound and covers the data: only the numbers beside it are wrong. TRUE if one was
 * corrected. Without the clusters for its data, the attribute is to be deleted. */
BOOLEAN
VolumeCheck::CorrectNumbers(_Inout_ PAttribute Attr, _Inout_ PBOOLEAN Delete, _Out_ NtfsCheckEvent* Kind, _Out_ PULONGLONG Detail)
{
    ULONGLONG Mapped = (Attr->NonResident.LastVCN + 1) * ClusterSize;
    BOOLEAN Corrected = FALSE;

    *Detail = Attr->AttributeType;
    if (Attr->NonResident.FirstVCN != 0)
        return FALSE;
    if (Attr->NonResident.AllocatedSize != Mapped)
    {
        *Kind = Attr->NonResident.DataSize > Attr->NonResident.AllocatedSize || Attr->NonResident.AllocatedSize % ClusterSize != 0
                    ? NtfsCheckAttributeSizeInvalid : NtfsCheckAttributeMappingMismatch;
        *Delete = Attr->NonResident.DataSize > Mapped;
        if (*Delete)
            return FALSE;
        Attr->NonResident.AllocatedSize = Mapped;
        Corrected = TRUE;
    }
    if (!*Delete && Attr->NonResident.InitalizedDataSize > Attr->NonResident.DataSize)
    {
        *Kind = NtfsCheckAttributeSizeInvalid;
        Attr->NonResident.InitalizedDataSize = Attr->NonResident.DataSize;
        Corrected = TRUE;
    }
    return Corrected;
}

/*
 * Deletes the damaged $DATA attributes of a file, as Windows 11 chkdsk does,
 * and gives it an empty unnamed one if that was among them. One with only a
 * wrong size keeps its data, unlike in Windows. Left alone:
 * $Extend and all below it, files with an attribute list, records with any other damage.
 */
void
VolumeCheck::MendRecord(_In_ ULONGLONG Number, _Inout_ PUCHAR Record)
{
    const ULONG EmptyLength = FIELD_OFFSET(Attribute, Resident) + 8;
    const ULONG EndLength = 2 * sizeof(ULONG);
    PFileRecordHeader Header = reinterpret_cast<PFileRecordHeader>(MendBuffer);
    BOOLEAN HasName = FALSE, HasData = FALSE, Truncated = FALSE, Ended = FALSE, RestOfDeleted = FALSE;
    BOOLEAN Directory, AfterDeleted = FALSE;
    ULONG Corrected = 0;
    BOOLEAN Lowered = FALSE;
    NtfsCheckEvent Kinds[8];
    ULONGLONG Details[RTL_NUMBER_OF(Kinds)];
    ULONG Damaged = 0, Offset, DataOffset = 0;
    ULONGLONG DiskOffset, Parent = 0;

    if (Number < CHECK_FIRST_USER_RECORD || !TestBit(MftBitmap, Number))
        return;
    RtlCopyMemory(MendBuffer, Record, RecordSize);
    if (RtlCompareMemory(Header->Header.TypeID, "FILE", 4) != 4 ||
        !NT_SUCCESS(NtfsApplyFixup(&Header->Header, RecordSize, V->BytesPerSector)) ||
        !(Header->Flags & FR_IN_USE) || (Header->BaseFileRecord & 0x0000FFFFFFFFFFFFULL) != 0 ||
        Header->AllocatedSize != RecordSize || Header->ActualSize > RecordSize ||
        Header->AttributeOffset < sizeof(NTFSRecordHeader) || (Header->AttributeOffset & 7) != 0 ||
        (Header->Header.UpdateSequenceOffset >= FIELD_OFFSET(FileRecordHeader, MFTRecordNumber) + sizeof(UINT32) &&
         Header->MFTRecordNumber != (UINT32)Number))
    {
        return;
    }
    Directory = (Header->Flags & FR_IS_DIRECTORY) != 0;

    Offset = Header->AttributeOffset;
    while (Offset + sizeof(ULONG) <= Header->ActualSize)
    {
        PAttribute Attr = reinterpret_cast<PAttribute>(MendBuffer + Offset);
        BOOLEAN IsData = Attr->AttributeType == TypeData;
        BOOLEAN Delete = FALSE, Correct = FALSE;
        ULONG Length;

        if (Attr->AttributeType == TypeAttributeEndMarker)
        {
            Ended = TRUE;
            break;
        }
        /* The length of the deleted one was too short, and this is the rest of its content. */
        if (AfterDeleted && !Directory && Offset + EmptyLength + EndLength <= RecordSize &&
            (Attr->AttributeType < TypeData || Attr->AttributeType > TypeLoggedUtilityStream || (Attr->AttributeType & 0xF)))
        {
            RestOfDeleted = TRUE;
            break;
        }
        if (Attr->AttributeType == TypeAttributeList || Damaged == RTL_NUMBER_OF(Kinds))
            return;
        Kinds[Damaged] = NtfsCheckRecordCorrupt;
        Details[Damaged] = Offset;
        if (Offset + EmptyLength > Header->ActualSize ||
            Attr->Length < EmptyLength || (Attr->Length & 7) != 0 ||
            Attr->Length > Header->ActualSize - Offset)
        {
            /* Where the next attribute starts is unknown: the record ends here. A
             * directory keeps its index behind this point, so it is left alone. */
            if (!IsData || Directory || Offset + EmptyLength + EndLength > RecordSize)
                return;
            Truncated = TRUE;
            Damaged++;
            break;
        }

        Length = Attr->Length;
        if ((Attr->NameLength && (ULONG)Attr->NameOffset + Attr->NameLength * sizeof(WCHAR) > Length) ||
            (Attr->IsNonResident && Length < FIELD_OFFSET(Attribute, NonResident.CompressedDataSize)))
        {
            Delete = TRUE;
        }
        else if (Attr->IsNonResident)
        {
            Delete = IsAttributeDamaged(Attr, &Kinds[Damaged], &Details[Damaged]);
            if (IsData && (!Delete || Kinds[Damaged] == NtfsCheckAttributeSizeInvalid))
            {
                BOOLEAN Above = Attr->NonResident.InitalizedDataSize > Attr->NonResident.DataSize;

                Correct = CorrectNumbers(Attr, &Delete, &Kinds[Damaged], &Details[Damaged]);
                Lowered |= Above && Correct;
            }
        }
        else if ((ULONG)Attr->Resident.DataOffset + Attr->Resident.DataLength > Length)
        {
            Delete = TRUE;
        }
        else if (Attr->AttributeType == TypeFileName)
        {
            const FileNameEx* Name = reinterpret_cast<const FileNameEx*>(MendBuffer + Offset + Attr->Resident.DataOffset);

            if (Attr->Resident.DataLength < FIELD_OFFSET(FileNameEx, Name) ||
                Attr->Resident.DataLength < FIELD_OFFSET(FileNameEx, Name) + Name->NameLength * sizeof(WCHAR))
            {
                return;
            }
            if (!HasName || Name->NameType != CHECK_DOS_NAME)
            {
                Parent = Name->ParentFileReference;
                RtlCopyMemory(MendName, Name->Name, Name->NameLength * sizeof(WCHAR));
                MendName[Name->NameLength] = 0;
            }
            HasName = TRUE;
        }
        if (Delete && !IsData)
            return;

        if (IsData && !DataOffset)
            DataOffset = Offset;
        if (Delete)
        {
            RtlMoveMemory(MendBuffer + Offset, MendBuffer + Offset + Length, Header->ActualSize - Offset - Length);
            Header->ActualSize -= Length;
            Damaged++;
            AfterDeleted = TRUE;
            continue;
        }
        AfterDeleted = FALSE;
        if (!Attr->NameLength && Attr->NameOffset > Length)
        {
            if (!Correct)
            {
                Kinds[Damaged] = NtfsCheckRecordCorrupt;
                Details[Damaged] = Offset;
            }
            Attr->NameOffset = !Attr->IsNonResident ? FIELD_OFFSET(Attribute, Resident) + 8
                               : (Attr->Flags & (ATTR_COMPRESSION_MASK | ATTR_SPARSE)) ? 0x48 : 0x40;
            Correct = TRUE;
        }
        if (Correct)
        {
            Damaged++;
            Corrected++;
        }
        if (IsData && !Attr->NameLength)
            HasData = TRUE;
        Offset += Length;
    }
    if (!Damaged || !HasName || (!Ended && !Truncated && !RestOfDeleted) || !IsBelowRoot(Parent))
        return;

    if (Truncated || RestOfDeleted)
    {
        *reinterpret_cast<PULONG>(MendBuffer + Offset) = TypeAttributeEndMarker;
        *reinterpret_cast<PULONG>(MendBuffer + Offset + sizeof(ULONG)) = 0;
        Header->ActualSize = Offset + EndLength;
        if (!DataOffset)
            DataOffset = Offset;
    }
    if (!HasData && !Directory)
    {
        PAttribute Empty = reinterpret_cast<PAttribute>(MendBuffer + DataOffset);

        if (Header->ActualSize + EmptyLength > RecordSize)
            return;
        RtlMoveMemory(MendBuffer + DataOffset + EmptyLength, Empty, Header->ActualSize - DataOffset);
        RtlZeroMemory(Empty, EmptyLength);
        Empty->AttributeType = TypeData;
        Empty->Length = EmptyLength;
        Empty->NameOffset = (UINT16)EmptyLength;
        Empty->AttributeID = Header->NextAttributeID++;
        Empty->Resident.DataOffset = (UINT16)EmptyLength;
        Header->ActualSize += EmptyLength;
    }
    RtlZeroMemory(MendBuffer + Header->ActualSize, RecordSize - Header->ActualSize);

    if (!NT_SUCCESS(NtfsCommitFixup(&Header->Header, RecordSize, V->BytesPerSector)) ||
        !NT_SUCCESS(V->MFT->GetFileRecordDiskOffset(Number, &DiskOffset)) ||
        !NT_SUCCESS(V->WriteVolume(DiskOffset, RecordSize, MendBuffer)))
    {
        return;
    }
    RtlCopyMemory(Record, MendBuffer, RecordSize);

    {
        ULONGLONG Structural = StructuralErrors;
        ULONG Faults = RecordFaults;
        ULONG BlockersBefore = BlockerCount;

        /* Found, but repaired: they hold back no other repair. */
        for (ULONG Index = 0; Index < Damaged; Index++)
            Event(Kinds[Index], Number, Details[Index]);
        StructuralErrors = Structural;
        RecordFaults = Faults;
        BlockerCount = BlockersBefore;
        Out->Errors -= Damaged;
    }
    Out->RepairedAttributes += Damaged;
    Event(NtfsCheckDamagedFileName, Number, (ULONG_PTR)MendName);
    if (Damaged > Corrected + (Truncated ? 1u : 0u))
        Event(NtfsCheckAttributeDeleted, Number, Damaged - Corrected - (Truncated ? 1 : 0));
    if (Corrected)
    {
        SetBit(StaleSizeMap, Number);
        Event(NtfsCheckAttributesCorrected, Number, Corrected);
        if (Lowered)
            Event(NtfsCheckValidLengthLowered, Number, 0);
    }
    if (Truncated || RestOfDeleted)
        Event(NtfsCheckAttributesTruncated, Number, 0);
    if (!HasData && !Directory)
    {
        SetBit(StaleSizeMap, Number);
        Event(NtfsCheckDataAttributeInserted, Number, 0);
    }
}

/* A directory listing takes the sizes from the index entries, and a file that got a new entry must not look empty. */
void
VolumeCheck::UpdateEntrySizes()
{
    for (ULONGLONG Number = 0; Number < RecordCount; Number++)
    {
        ULONGLONG Allocated = 0, DataSize = 0;
        PFileRecord File;

        if (!TestBit(StaleSizeMap, Number) || !TestBit(InUseMap, Number) || !NT_SUCCESS(LoadLiveRecord(Number, &File)))
            continue;
        if (!(File->Header->Flags & FR_IS_DIRECTORY))
        {
            PAttribute Data = File->GetAttribute(TypeData, NULL);

            if (Data)
                DataSize = GetAttributeDataSize(Data);
            if (Data && Data->IsNonResident)
                Allocated = (Data->Flags & (ATTR_COMPRESSION_MASK | ATTR_SPARSE)) ? Data->NonResident.CompressedDataSize
                                                                                  : Data->NonResident.AllocatedSize;
            else
                Allocated = (DataSize + 7) & ~7ULL;
        }
        /* On failure the listing keeps the old size until the file is next written. */
        if (NT_SUCCESS(File->SynchronizeFileNameSizes(Allocated, DataSize)))
            (void)V->MFT->WriteFileRecordToMFT(File);
        delete File;
    }
}

struct ListSearchContext
{
    ULONGLONG Record;
    ULONG Names;
    BOOLEAN Found;
};

static BOOLEAN
SearchListEntry(_In_ void* Context, _In_ const AttributeListEx* Entry)
{
    ListSearchContext* Search = static_cast<ListSearchContext*>(Context);

    if ((Entry->BaseFileRef & 0x0000FFFFFFFFFFFFULL) == Search->Record)
        Search->Found = TRUE;
    if (Entry->Type == TypeFileName)
        Search->Names++;
    return TRUE;
}

/* TRUE if the mapping of the attribute, in all its records, reaches its allocated size. */
BOOLEAN
VolumeCheck::IsMappingComplete(_In_ PFileRecord File, _In_ PAttribute Attr)
{
    ULONGLONG Clusters = 0;
    PDataRun Runs;

    if (!Attr->IsNonResident || Attr->NonResident.AllocatedSize == 0)
        return TRUE;
    Runs = File->FindNonResidentData(Attr);
    for (PDataRun Run = Runs; Run; Run = Run->NextRun)
        Clusters += Run->Length;
    if (Runs)
        FreeDataRun(Runs);
    return Clusters >= Attr->NonResident.AllocatedSize / ClusterSize;
}

/* TRUE if everything the base says it has is in the base or in a listed record. */
BOOLEAN
VolumeCheck::IsCompleteWithout(_In_ PFileRecord Base, _In_ ULONGLONG Extension)
{
    ListSearchContext Search = { Extension, 0, FALSE };
    PWSTR I30 = const_cast<PWSTR>(L"$I30");
    ULONG Dropped, DroppedNames;
    BOOLEAN DroppedData;
    PAttribute Attr;

    if (Base->Header->BaseFileRecord != 0)
        return FALSE;
    if (Base->GetAttribute(TypeAttributeList, NULL))
    {
        if (!NT_SUCCESS(Base->FilterAttributeList(SearchListEntry, &Search, FALSE, &Dropped, &DroppedNames, &DroppedData)) ||
            Search.Found)
            return FALSE;
    }
    else
    {
        for (ULONG Offset = Base->Header->AttributeOffset; Offset + sizeof(ULONG) * 2 <= Base->Header->ActualSize;)
        {
            Attr = reinterpret_cast<PAttribute>(Base->Data + Offset);
            if (Attr->AttributeType == TypeAttributeEndMarker || Attr->Length < 8)
                break;
            Search.Names += Attr->AttributeType == TypeFileName;
            Offset += Attr->Length;
        }
    }
    if (Search.Names == 0 || Base->Header->HardLinkCount > Search.Names)
        return FALSE;

    Attr = Base->GetAttribute(TypeStandardInformation, NULL);
    if (!Attr || Attr->IsNonResident || Attr->Resident.DataLength < FIELD_OFFSET(StandardInformationEx, FilePermissions) + sizeof(ULONG))
        return FALSE;
    if ((reinterpret_cast<const StandardInformationEx*>(reinterpret_cast<PUCHAR>(Attr) + Attr->Resident.DataOffset)->FilePermissions &
         FILE_PERM_REPARSE_PT) && !Base->GetAttribute(TypeReparsePoint, NULL))
        return FALSE;
    if (Base->GetAttribute(TypeEAInformation, NULL) && !Base->GetAttribute(TypeEA, NULL))
        return FALSE;

    if (Base->Header->Flags & FR_IS_DIRECTORY)
    {
        const IndexRootEx* Root;

        Attr = Base->GetAttribute(TypeIndexRoot, I30);
        if (!Attr || Attr->IsNonResident || Attr->Resident.DataLength < sizeof(IndexRootEx))
            return FALSE;
        Root = reinterpret_cast<const IndexRootEx*>(reinterpret_cast<PUCHAR>(Attr) + Attr->Resident.DataOffset);
        if (!(Root->Header.Flags & 1))
            return TRUE;
        Attr = Base->GetAttribute(TypeIndexAllocation, I30);
        return Attr && IsMappingComplete(Base, Attr) && Base->GetAttribute(TypeBitmap, I30);
    }
    Attr = Base->GetAttribute(TypeData, NULL);
    return Attr && IsMappingComplete(Base, Attr);
}

/* TRUE if the base does not list the extension and has each of its attributes itself, complete. */
BOOLEAN
VolumeCheck::IsRepeatedInBase(_In_ PFileRecord Base, _In_ ULONGLONG Extension, _In_ const UCHAR* Record)
{
    const FileRecordHeader* Header = reinterpret_cast<const FileRecordHeader*>(Record);
    ListSearchContext Search = { Extension, 0, FALSE };
    ULONG Dropped, DroppedNames, Offset = Header->AttributeOffset;
    BOOLEAN DroppedData;

    if (Base->Header->BaseFileRecord != 0)
        return FALSE;
    if (Base->GetAttribute(TypeAttributeList, NULL) &&
        (!NT_SUCCESS(Base->FilterAttributeList(SearchListEntry, &Search, FALSE, &Dropped, &DroppedNames, &DroppedData)) ||
         Search.Found))
        return FALSE;

    while (Offset + FIELD_OFFSET(Attribute, Resident) <= Header->ActualSize)
    {
        const Attribute* Attr = reinterpret_cast<const Attribute*>(Record + Offset);
        WCHAR Name[256] = {};
        PAttribute Own;

        if (Attr->AttributeType == TypeAttributeEndMarker)
            return TRUE;
        if (Attr->Length < FIELD_OFFSET(Attribute, Resident) || Attr->Length > Header->ActualSize - Offset ||
            Attr->NameOffset + Attr->NameLength * sizeof(WCHAR) > Attr->Length)
            return FALSE;
        RtlCopyMemory(Name, Record + Offset + Attr->NameOffset, Attr->NameLength * sizeof(WCHAR));
        Own = Base->GetAttribute((AttributeType)Attr->AttributeType, Attr->NameLength ? Name : NULL);
        if (!Own || Own->NameLength != Attr->NameLength || !IsMappingComplete(Base, Own))
            return FALSE;
        Offset += Attr->Length;
    }
    /* The end marker is shorter than an attribute. */
    return Offset + sizeof(ULONG) <= Header->ActualSize &&
           *reinterpret_cast<const ULONG*>(Record + Offset) == (ULONG)TypeAttributeEndMarker;
}

/* TRUE for an extension record its base does not use. A base that is not
 * complete without it may have lost its list, so that record is kept. */
BOOLEAN
VolumeCheck::IsStaleExtension(_In_ ULONGLONG Number, _In_ ULONGLONG BaseReference, _In_ const UCHAR* Record)
{
    ULONGLONG Owner = BaseReference & 0x0000FFFFFFFFFFFFULL;
    BOOLEAN Stale;
    PFileRecord Base;

    if (Number < CHECK_FIRST_USER_RECORD || Owner == 0 || Owner >= RecordCount ||
        !NT_SUCCESS(V->MFT->GetFileRecord((ULONG)Owner, &Base, TRUE)))
        return FALSE;

    if (Owner < CHECK_FIRST_USER_RECORD)
        Stale = IsRepeatedInBase(Base, Number, Record);
    else
        Stale = !(Base->Header->Flags & FR_IN_USE) || Base->Header->SequenceNumber != (USHORT)(BaseReference >> 48) ||
                IsCompleteWithout(Base, Number);
    delete Base;
    return Stale;
}

void
VolumeCheck::CheckRecord(_In_ ULONGLONG Number, _Inout_ PUCHAR Record)
{
    PFileRecordHeader Header = reinterpret_cast<PFileRecordHeader>(Record);
    BOOLEAN Allocated = TestBit(MftBitmap, Number);
    BOOLEAN InUse;
    ULONGLONG Owner;
    ULONG Faults = RecordFaults;

    if (RtlCompareMemory(Header->Header.TypeID, "FILE", 4) != 4 ||
        !NT_SUCCESS(NtfsApplyFixup(&Header->Header, RecordSize, V->BytesPerSector)))
    {
        /* A FILE record whose fixup fails still names its base: the header
         * lies in the first sector, below the bytes the fixup covers. So does
         * a torn record marked BAAD. A record without either signature holds
         * no attribute anyone can read. */
        if (RtlCompareMemory(Header->Header.TypeID, "FILE", 4) == 4 ||
            RtlCompareMemory(Header->Header.TypeID, "BAAD", 4) == 4)
        {
            Owner = Header->BaseFileRecord & 0x0000FFFFFFFFFFFFULL;
            if (Owner != 0 && Owner < RecordCount)
                SetBit(ExtendedMap, Owner);
            /* Free, but it says it is in use: cleaned as by Windows' chkdsk. What still names it is treated as dangling. */
            if (!Allocated && Number >= CHECK_FIRST_USER_RECORD && (Header->Flags & FR_IN_USE))
            {
                Event(NtfsCheckFreeRecordTorn, Number, 0);
                if (RepairRecords && NT_SUCCESS(V->MFT->WriteFreeRecord((ULONG)Number)))
                {
                    Out->FreedRecords++;
                    Event(NtfsCheckRecordFreed, Number, 0);
                }
            }
        }
        if (Allocated)
            Event(NtfsCheckRecordCorrupt, Number, 0);
        if (Allocated && Number >= CHECK_FIRST_USER_RECORD)
        {
            RememberCorrupt(Number, RecordFaults - Faults, FALSE);
        }
        return;
    }

    InUse = (Header->Flags & FR_IN_USE) != 0;
    if (InUse != Allocated && (InUse || Number >= CHECK_FIRST_USER_RECORD))
    {
        Event(NtfsCheckRecordBitmap, Number, InUse);
        if (RepairRecords)
        {
            if (InUse)
                SetBit(MftBitmap, Number);
            else
                MftBitmap[Number >> 3] &= (UCHAR)~(1 << (Number & 7));
            MftBitmapChanged = TRUE;
            MftBitmapFixes++;
        }
    }
    if (!InUse)
        return;

    Owner = Header->BaseFileRecord & 0x0000FFFFFFFFFFFFULL;
    if (Owner != 0 && Owner < RecordCount)
        SetBit(ExtendedMap, Owner);

    if (Header->AllocatedSize != RecordSize || Header->ActualSize > RecordSize ||
        Header->AttributeOffset < sizeof(NTFSRecordHeader) || (Header->AttributeOffset & 7) != 0 ||
        Header->AttributeOffset >= Header->ActualSize ||
        (Header->Header.UpdateSequenceOffset >= FIELD_OFFSET(FileRecordHeader, MFTRecordNumber) + sizeof(UINT32) &&
         Header->MFTRecordNumber != (UINT32)Number))
    {
        Event(NtfsCheckRecordCorrupt, Number, 0);
        if (Number >= CHECK_FIRST_USER_RECORD)
            RememberCorrupt(Number, RecordFaults - Faults, TRUE);
        return;
    }

    /* One without any attribute is left by a stop right after it was allocated. */
    if (Number >= CHECK_FIRST_USER_RECORD &&
        reinterpret_cast<PAttribute>(Record + Header->AttributeOffset)->AttributeType == TypeAttributeEndMarker)
    {
        Event(NtfsCheckRecordCorrupt, Number, 0);
        RememberCorrupt(Number, RecordFaults - Faults, TRUE);
        return;
    }

    Owner = Header->BaseFileRecord & 0x0000FFFFFFFFFFFFULL;
    if (Owner == 0)
    {
        Owner = Number;
        SetBit(InUseMap, Number);
        Sequence[Number] = Header->SequenceNumber;
        Out->FileRecords++;
    }
    else if (Owner >= RecordCount)
    {
        Event(NtfsCheckRecordCorrupt, Number, 0);
        return;
    }

    if (Owner != Number && IsStaleExtension(Number, Header->BaseFileRecord, Record))
    {
        /* Its clusters are not counted: the bitmap pass frees what no file uses. */
        Event(NtfsCheckRecordCorrupt, Number, 0);
        RememberCorrupt(Number, RecordFaults - Faults, TRUE);
        return;
    }

    CheckAttributes(Number, Owner, Record);
    if (RecordFaults == Faults && Owner != Number)
    {
        ExtensionOwner[Number] = (ULONG)Owner + 1;
        Sequence[Number] = Header->SequenceNumber;
    }
    /*
     * A file whose record is intact but whose attributes are damaged (a
     * bad header or run list, clusters outside the volume) still has its
     * names, and possibly most of its data. MendRecord repaired what it
     * could; keep the rest, and report it: its faults stay structural, so this
     * check makes no index or bitmap repair and the volume stays dirty
     * until it is repaired by hand. Only records that cannot be parsed at
     * all (above) are freed.
     */
    if (RecordFaults != Faults && Owner == Number && Number >= CHECK_FIRST_USER_RECORD)
        Event(NtfsCheckRecordKept, Number, RecordFaults - Faults);
}

void
VolumeCheck::ReportBeyondRange(_In_ ULONGLONG First, _In_ ULONGLONG Count)
{
    if (!Count)
        return;
    Event(NtfsCheckRecordBeyondMft, First, Count);
    BeyondRanges++;
}

/*
 * The record scan stops at the end of the $MFT data, but the MFT bitmap can
 * name records past it. Nothing exists there for a reader: the data size is
 * the end of the file, so such a record reads as zeros. A crash that writes
 * the bitmap but not the $MFT record that grew the data leaves exactly this,
 * and so far the check never looked. Records that are readable and in use
 * there are kept as they are (a later repair could extend the $MFT data to
 * cover them), and index entries that name them are not treated as dangling.
 */
NTSTATUS
VolumeCheck::CheckRecordsBeyondMft()
{
    PUCHAR Record;
    PFileRecordHeader Header;
    ULONGLONG RangeStart = 0, RangeCount = 0;

    BitmapBits = (ULONGLONG)MftBitmapLength * 8;
    if (BitmapBits <= RecordCount)
        return STATUS_SUCCESS;

    LiveBeyondMap = AllocateMap(BitmapBits - RecordCount);
    Record = new(PagedPool, TAG_NTFS) UCHAR[RecordSize];
    if (!LiveBeyondMap || !Record)
    {
        delete[] Record;
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    Header = reinterpret_cast<PFileRecordHeader>(Record);

    for (ULONGLONG Number = RecordCount; Number < BitmapBits; Number++)
    {
        ULONGLONG DiskOffset;
        BOOLEAN Live;

        if (!TestBit(MftBitmap, Number))
            continue;

        Live = NT_SUCCESS(V->MFT->GetFileRecordDiskOffset(Number, &DiskOffset)) &&
               NT_SUCCESS(V->ReadVolume(DiskOffset, RecordSize, Record)) &&
               RtlCompareMemory(Header->Header.TypeID, "FILE", 4) == 4 &&
               NT_SUCCESS(NtfsApplyFixup(&Header->Header, RecordSize, V->BytesPerSector)) &&
               (Header->Flags & FR_IN_USE) != 0 &&
               (Header->Header.UpdateSequenceOffset < FIELD_OFFSET(FileRecordHeader, MFTRecordNumber) + sizeof(UINT32) ||
                Header->MFTRecordNumber == (UINT32)Number);
        if (Live)
        {
            ReportBeyondRange(RangeStart, RangeCount);
            RangeCount = 0;
            SetBit(LiveBeyondMap, Number - RecordCount);
            Event(NtfsCheckRecordBeyondMftInUse, Number, 0);
            continue;
        }

        if (RangeCount && RangeStart + RangeCount == Number)
        {
            RangeCount++;
        }
        else
        {
            ReportBeyondRange(RangeStart, RangeCount);
            RangeStart = Number;
            RangeCount = 1;
        }
    }
    ReportBeyondRange(RangeStart, RangeCount);

    delete[] Record;
    return STATUS_SUCCESS;
}

BOOLEAN
VolumeCheck::IsLiveBeyondMft(_In_ ULONGLONG Number)
{
    return LiveBeyondMap && Number >= RecordCount && Number < BitmapBits &&
           TestBit(LiveBeyondMap, Number - RecordCount);
}

void
VolumeCheck::RememberCorrupt(_In_ ULONGLONG Number, _In_ ULONG Faults, _In_ BOOLEAN Readable)
{
    if (!RepairRecords)
        return;
    if (CorruptCount == CorruptCapacity)
    {
        ULONG Capacity = CorruptCapacity ? CorruptCapacity * 2 : 16;
        CorruptRecord* Grown = new(PagedPool, TAG_NTFS) CorruptRecord[Capacity];

        if (!Grown)
            return;
        if (Corrupt)
            RtlCopyMemory(Grown, Corrupt, CorruptCount * sizeof(CorruptRecord));
        delete[] Corrupt;
        Corrupt = Grown;
        CorruptCapacity = Capacity;
    }
    Corrupt[CorruptCount].Number = Number;
    Corrupt[CorruptCount].Faults = Faults;
    Corrupt[CorruptCount].Readable = Readable;
    CorruptCount++;
}

void
VolumeCheck::RememberCrossLink(_In_ ULONGLONG Owner, _In_ PAttribute Attr, _In_ ULONGLONG Vcn, _In_ ULONGLONG Lcn, _In_ ULONGLONG Length)
{
    if (!RepairRecords || Owner < CHECK_FIRST_USER_RECORD || Length == 0 || Length > MAXULONG)
        return;
    if (CrossLinkCount == CrossLinkCapacity)
    {
        ULONG Capacity = CrossLinkCapacity ? CrossLinkCapacity * 2 : 8;
        CrossLink* Grown = new(PagedPool, TAG_NTFS) CrossLink[Capacity];

        if (!Grown)
            return;
        if (CrossLinks)
            RtlCopyMemory(Grown, CrossLinks, CrossLinkCount * sizeof(CrossLink));
        delete[] CrossLinks;
        CrossLinks = Grown;
        CrossLinkCapacity = Capacity;
    }

    CrossLinks[CrossLinkCount].Owner = Owner;
    CrossLinks[CrossLinkCount].Vcn = Vcn;
    CrossLinks[CrossLinkCount].Lcn = Lcn;
    CrossLinks[CrossLinkCount].Length = Length;
    CrossLinks[CrossLinkCount].Type = Attr->AttributeType;
    CrossLinks[CrossLinkCount].NameLength = Attr->NameLength;
    RtlCopyMemory(CrossLinks[CrossLinkCount].Name,
                  reinterpret_cast<PUCHAR>(Attr) + Attr->NameOffset,
                  Attr->NameLength * sizeof(WCHAR));
    CrossLinks[CrossLinkCount].Name[Attr->NameLength] = 0;
    CrossLinkCount++;
}

void
VolumeCheck::ResolveCrossLinks()
{
    for (ULONG Index = 0; Index < CrossLinkCount; Index++)
    {
        CrossLink* Link = &CrossLinks[Index];
        PDataRun Target = NULL;
        PFileRecord File;
        ULONGLONG Lcn;
        NTSTATUS Status;

        Status = V->AllocateClusters(0, (ULONG)Link->Length, 1, &Target);
        if (!NT_SUCCESS(Status) || !Target || Target->Length != Link->Length || Target->NextRun)
        {
            if (Target)
            {
                V->ReleaseClusters(Target);
                FreeDataRun(Target);
            }
            continue;
        }
        Lcn = Target->LCN;
        V->ReleaseClusters(Target);
        FreeDataRun(Target);

        if (!NT_SUCCESS(V->MFT->GetFileRecord((ULONG)Link->Owner, &File)))
            continue;
        Status = File->MoveClusters((AttributeType)Link->Type,
                                    Link->NameLength ? Link->Name : NULL,
                                    Link->Vcn,
                                    Lcn,
                                    (ULONG)Link->Length);
        delete File;

        /* The move released the old run, but its shared clusters still belong to the other owner. */
        for (ULONGLONG Cluster = Link->Lcn; NT_SUCCESS(Status) && Cluster < Link->Lcn + Link->Length;)
        {
            DataRun SharedRun = {};

            if (!TestBit(CrossMap, Cluster))
            {
                Cluster++;
                continue;
            }
            SharedRun.LCN = Cluster;
            while (Cluster < Link->Lcn + Link->Length && TestBit(CrossMap, Cluster))
            {
                SharedRun.Length++;
                Cluster++;
            }
            Status = V->ClaimClusters(&SharedRun);
        }

        if (NT_SUCCESS(Status))
        {
            Out->Errors--;
            StructuralErrors--;
            Out->ResolvedCrossLinks++;
            Event(NtfsCheckCrossLinkResolved, Link->Owner, Lcn);
        }
    }
    if (CrossLinkCount)
        V->FlushVolume();
}

void
VolumeCheck::RememberOrphan(_In_ ULONGLONG Number)
{
    if (OrphanCount == OrphanCapacity)
    {
        ULONG Capacity = OrphanCapacity ? OrphanCapacity * 2 : 16;
        ULONGLONG* Grown = new(PagedPool, TAG_NTFS) ULONGLONG[Capacity];

        if (!Grown)
            return;
        if (Orphans)
            RtlCopyMemory(Grown, Orphans, OrphanCount * sizeof(ULONGLONG));
        delete[] Orphans;
        Orphans = Grown;
        OrphanCapacity = Capacity;
    }
    Orphans[OrphanCount++] = Number;
}

NTSTATUS
VolumeCheck::WriteMftBitmap()
{
    PFileRecord MftFile;
    PAttribute BitmapAttr;
    PDataRun Runs;
    NTSTATUS Status;

    Status = V->MFT->GetFileAttributeFromFileRecordNumber(TypeBitmap, NULL, _MFT, &MftFile, &BitmapAttr);
    if (!NT_SUCCESS(Status))
        return Status;

    if (BitmapAttr->IsNonResident)
    {
        Runs = MftFile->FindNonResidentData(BitmapAttr);
        Status = Runs ? WriteStreamRange(Runs, 0, MftBitmapLength, MftBitmap) : STATUS_INSUFFICIENT_RESOURCES;
        if (Runs)
            FreeDataRun(Runs);
    }
    else
    {
        Status = MftFile->ReplaceResidentData(BitmapAttr, MftBitmap, MftBitmapLength);
        if (NT_SUCCESS(Status))
            Status = V->MFT->WriteFileRecordToMFT(MftFile);
    }
    delete MftFile;

    if (NT_SUCCESS(Status))
        Status = V->FlushVolume();
    return Status;
}

/*
 * The corrupt records are already out of InUseMap, DirectoryMap and the
 * name tallies, so the index pass treats every entry that names one as
 * dangling whether or not the record has been freed on disk yet. Their
 * faults therefore no longer block the index repair; the records
 * themselves are freed by RepairRecordsPass once those entries are gone.
 */
void
VolumeCheck::PlanRecordFrees()
{
    for (ULONG Index = 0; Index < CorruptCount; Index++)
        StructuralErrors -= Corrupt[Index].Faults;
}

/* TRUE when an index entry naming this record could not be removed. */
BOOLEAN
VolumeCheck::IsStillReferenced(_In_ ULONGLONG Number)
{
    for (ULONG Index = 0; Index < DanglingCount; Index++)
    {
        if (!Dangling[Index].Removed &&
            (Dangling[Index].Target & 0x0000FFFFFFFFFFFFULL) == Number)
        {
            return TRUE;
        }
    }
    return FALSE;
}

/*
 * Runs after the index repair: a record is freed only when no index
 * entry still names it, so a later allocation can never hand a record
 * that a directory still points at to another file. A record that is
 * still referenced stays marked in use (it is still reported corrupt).
 */
void
VolumeCheck::RepairRecordsPass()
{
    PUCHAR Record = new(PagedPool, TAG_NTFS) UCHAR[RecordSize];
    PFileRecordHeader Header = reinterpret_cast<PFileRecordHeader>(Record);

    if (!Record)
        return;

    for (ULONG Index = 0; Index < CorruptCount; Index++)
    {
        ULONGLONG Number = Corrupt[Index].Number;
        ULONGLONG DiskOffset;
        BOOLEAN Freed = TRUE;

        if (!RepairIndexes)
        {
            StructuralErrors += Corrupt[Index].Faults;
            if (!Corrupt[Index].Readable)
                WaitingFaults += Corrupt[Index].Faults;
            continue;
        }
        if (IsStillReferenced(Number))
        {
            /*
             * Kept in use while an index entry still names it. A zeroed
             * record has no attributes, so its clusters can never be
             * known: it must not keep the volume bitmap from being
             * corrected. A readable one still might, so it keeps blocking.
             */
            if (Corrupt[Index].Readable)
                StructuralErrors += Corrupt[Index].Faults;
            continue;
        }
        if (Corrupt[Index].Readable)
        {
            Freed = NT_SUCCESS(V->MFT->GetFileRecordDiskOffset(Number, &DiskOffset)) &&
                    NT_SUCCESS(V->ReadVolume(DiskOffset, RecordSize, Record)) &&
                    RtlCompareMemory(Header->Header.TypeID, "FILE", 4) == 4 &&
                    NT_SUCCESS(NtfsApplyFixup(&Header->Header, RecordSize, V->BytesPerSector));
            if (Freed)
            {
                Header->Flags &= ~FR_IN_USE;
                /* As when a file is deleted: old references must not name the next one */
                if (++Header->SequenceNumber == 0)
                    Header->SequenceNumber = 1;
                Freed = NT_SUCCESS(NtfsCommitFixup(&Header->Header, RecordSize, V->BytesPerSector)) &&
                        NT_SUCCESS(V->WriteVolume(DiskOffset, RecordSize, Record));
            }
        }
        else
        {
            /* Windows reads the old content when it uses the record again, and then asks for a full check. */
            Freed = NT_SUCCESS(V->MFT->WriteFreeRecord((ULONG)Number));
        }
        if (!Freed)
        {
            StructuralErrors += Corrupt[Index].Faults;
            continue;
        }

        MftBitmap[Number >> 3] &= (UCHAR)~(1 << (Number & 7));
        MftBitmapChanged = TRUE;
        Out->FreedRecords++;
        Out->Errors -= Corrupt[Index].Faults;
        Event(NtfsCheckRecordFreed, Number, 0);
    }
    delete[] Record;
    V->FlushVolume();

    /* The MFT bitmap itself is written by CommitMftBitmap, next. */
}

/*
 * Index entries first, MFT bitmap second: if the check stops in between,
 * an index entry can only point at a record that is still marked in use,
 * never at a free record that a later allocation could hand to another
 * file. Bits past the end of the $MFT data are cleared only when every
 * dangling index entry was removed, for the same reason.
 */
void
VolumeCheck::CommitMftBitmap(_In_ BOOLEAN IndexesRepaired)
{
    ULONG BeyondFixes = 0;

    if (IndexesRepaired && BeyondRanges && DanglingFailures == 0)
    {
        for (ULONGLONG Number = RecordCount; Number < BitmapBits; Number++)
        {
            if (TestBit(MftBitmap, Number) && !IsLiveBeyondMft(Number))
            {
                MftBitmap[Number >> 3] &= (UCHAR)~(1 << (Number & 7));
                BeyondFixes++;
            }
        }
        if (BeyondFixes)
            MftBitmapChanged = TRUE;
    }

    if (!MftBitmapChanged)
        return;
    {
        NTSTATUS WriteStatus = WriteMftBitmap();

        if (!NT_SUCCESS(WriteStatus))
        {
            Event(NtfsCheckMftBitmapNotWritten, (ULONG)WriteStatus, MftBitmapLength);
            return;
        }
    }

    Out->Errors -= MftBitmapFixes;
    Out->FixedRecordBitmapBits += MftBitmapFixes + BeyondFixes;
    if (BeyondFixes)
        Out->Errors -= BeyondRanges;
    if (MftBitmapFixes + BeyondFixes)
        Event(NtfsCheckRecordBitmapFixed, MftBitmapFixes + BeyondFixes, 0);
}

/* What a lost name is next to one that the file has or gets back. A folder has one parent and one name there, or a
 * long and a short one. */
VolumeCheck::NameMatch
VolumeCheck::CompareNames(_In_ const FileNameEx* Known, _In_ const FileNameEx* Name, _In_ BOOLEAN IsDirectory)
{
    ULONG Bytes = Name->NameLength * sizeof(WCHAR);

    if (Known->ParentFileReference == Name->ParentFileReference && Known->NameLength == Name->NameLength &&
        RtlCompareMemory(Known->Name, Name->Name, Bytes) == Bytes)
    {
        return NameRepeated;
    }
    if (IsDirectory && (Known->ParentFileReference != Name->ParentFileReference ||
                        (Known->NameType | Name->NameType) != NAME_TYPE_WIN32_AND_DOS ||
                        (Known->NameType & Name->NameType) != 0))
    {
        return NameAbsent;
    }
    return NameFresh;
}

/* TRUE if the folder is the one with this number, or below it. */
BOOLEAN
VolumeCheck::IsInside(_In_ ULONGLONG Folder, _In_ ULONGLONG Number)
{
    /* No path has more folders */
    for (ULONG Depth = 0; Depth < 0x8000; Depth++)
    {
        PAttribute Attr;
        PFileNameEx Name;
        PFileRecord File;
        ULONG Offset = 0;

        if (Folder == Number)
            return TRUE;
        if (Folder < CHECK_FIRST_USER_RECORD)
            return FALSE;
        if (Names[Folder].Expected)
        {
            if (!NT_SUCCESS(LoadLiveRecord(Folder, &File)))
                return FALSE;
            if (!NT_SUCCESS(V->MFT->EnumerateFileNames(File, &Offset, &Attr, &Name)) || !Attr)
            {
                delete File;
                return FALSE;
            }
            Folder = Name->ParentFileReference & 0x0000FFFFFFFFFFFFULL;
            delete File;
        }
        else
        {
            ULONG Index = 0;

            while (Index < LostNameCount && LostNames[Index].Number != Folder)
                Index++;
            if (Index == LostNameCount)
                return FALSE;
            Folder = reinterpret_cast<const FileNameEx*>(LostNames[Index].Value)->ParentFileReference &
                     0x0000FFFFFFFFFFFFULL;
        }
        if (Folder >= RecordCount)
            return FALSE;
    }
    return TRUE;
}

/* For an index entry whose name the file does not have. NameFresh: the file had it, because it has none at all or fewer
 * than its link count; a repair keeps the entry. NameRepeated: a second entry for a name that comes back. */
VolumeCheck::NameMatch
VolumeCheck::MatchLostName(_In_ ULONGLONG Number, _In_ const FileNameEx* Name, _In_ ULONG Length)
{
    NameMatch Match = NameFresh;
    BOOLEAN IsDirectory;
    PAttribute Attr;
    PFileNameEx Known;
    PFileRecord File;
    ULONG Offset = 0;
    NTSTATUS Status;

    if (Number < CHECK_FIRST_USER_RECORD || !Name->NameLength || Length > NTFS_FILE_NAME_VALUE_MAX)
        return NameAbsent;
    Status = LoadLiveRecord(Number, &File);
    if (!NT_SUCCESS(Status))
    {
        /* Nothing is known about the file: the entry stays. */
        if (Status == STATUS_INSUFFICIENT_RESOURCES)
            LostNameStatus = Status;
        return NameFresh;
    }
    IsDirectory = (File->Header->Flags & FR_IS_DIRECTORY) != 0;
    if (File->Header->BaseFileRecord != 0 ||
        (Names[Number].Expected && File->Header->HardLinkCount <= Names[Number].Expected + Names[Number].Lost))
    {
        Match = NameAbsent;
    }
    while (Match == NameFresh && Names[Number].Expected)
    {
        Status = V->MFT->EnumerateFileNames(File, &Offset, &Attr, &Known);
        if (!NT_SUCCESS(Status))
            Match = NameAbsent;
        else if (!Attr)
            break;
        /* With another type it is not the same key: the entry goes and the name is linked again. */
        else if (CompareNames(Known, Name, IsDirectory) != NameFresh)
            Match = NameAbsent;
    }
    delete File;
    for (ULONG Index = 0; Match != NameRepeated && Names[Number].Lost && Index < LostNameCount; Index++)
    {
        NameMatch Other;

        if (LostNames[Index].Number != Number)
            continue;
        Other = CompareNames(reinterpret_cast<const FileNameEx*>(LostNames[Index].Value), Name, IsDirectory);
        if (Other != NameFresh)
            Match = Other;
    }
    if (Match == NameFresh && IsDirectory && IsInside(Name->ParentFileReference & 0x0000FFFFFFFFFFFFULL, Number))
        Match = NameAbsent;
    if (Match != NameFresh)
        return Match;

    if (LostNameCount == LostNameCapacity)
    {
        ULONG Capacity = LostNameCapacity ? LostNameCapacity * 2 : 8;
        LostName* Grown = new(PagedPool, TAG_NTFS) LostName[Capacity];

        if (!Grown)
        {
            LostNameStatus = STATUS_INSUFFICIENT_RESOURCES;
            return NameFresh;
        }
        if (LostNames)
            RtlCopyMemory(Grown, LostNames, LostNameCount * sizeof(LostName));
        delete[] LostNames;
        LostNames = Grown;
        LostNameCapacity = Capacity;
    }
    LostNames[LostNameCount].Number = Number;
    LostNames[LostNameCount].Length = Length;
    RtlCopyMemory(LostNames[LostNameCount++].Value, Name, Length);
    Names[Number].Lost++;
    return NameFresh;
}

void
VolumeCheck::RestoreLostNames()
{
    for (ULONG Index = 0; Index < LostNameCount; Index++)
    {
        const FileNameEx* Name = reinterpret_cast<const FileNameEx*>(LostNames[Index].Value);
        ULONGLONG Number = LostNames[Index].Number;
        PFileRecord File;

        if (!NT_SUCCESS(V->MFT->GetFileRecord((ULONG)Number, &File)))
            continue;
        if (NT_SUCCESS(V->MFT->RestoreFileName(File, Name, (USHORT)(Names[Number].Expected + Names[Number].Lost))))
        {
            Out->Errors--;
            Out->RelinkedNames++;
            if (StaleSizeMap)
                SetBit(StaleSizeMap, Number);
            Event(NtfsCheckNameRestored, Number, Name->ParentFileReference & 0x0000FFFFFFFFFFFFULL);
        }
        delete File;
    }
    if (LostNameCount)
        V->FlushVolume();
}

/* A replace cut short leaves two files with one name. The index says whose it is; the other file loses the name. */
void
VolumeCheck::DropTakenNames()
{
    PUCHAR Buffer = new(PagedPool, TAG_NTFS) UCHAR[NTFS_FILE_NAME_VALUE_MAX];
    PFileNameEx Name = reinterpret_cast<PFileNameEx>(Buffer);

    for (ULONG Index = 0; Buffer && Index < OrphanCount; Index++)
    {
        ULONGLONG Number = Orphans[Index];
        ULONG Removed, Missing;
        PFileRecord File;
        NTSTATUS Status;

        if (!NT_SUCCESS(V->MFT->GetFileRecord((ULONG)Number, &File)))
            continue;
        Status = V->MFT->DropTakenNames(File, &Removed, &Missing, Name);
        delete File;
        if (Removed)
        {
            Out->RemovedNames += Removed;
            Event(NtfsCheckLostNameRemoved, Number, Removed);
        }
        if (!NT_SUCCESS(Status))
            continue;
        if (Name->NameLength)
        {
            RememberLost(Number, Name);
            Orphans[Index] = ~0ULL;
        }
        else if (Removed && !Missing)
        {
            Out->Errors--;
            Orphans[Index] = ~0ULL;
        }
    }
    delete[] Buffer;
}

void
VolumeCheck::RelinkOrphans()
{
    PUCHAR Record = new(PagedPool, TAG_NTFS) UCHAR[RecordSize];
    PFileRecordHeader Header = reinterpret_cast<PFileRecordHeader>(Record);
    WCHAR NameBuffer[256];

    if (!Record)
        return;

    for (ULONG Index = 0; Index < OrphanCount; Index++)
    {
        ULONGLONG Number = Orphans[Index];
        ULONGLONG DiskOffset;
        ULONG Offset, Relinked = 0, NameCount = 0, DeadNames = 0, DeadParentCount = 0;
        ULONGLONG DeadParents[8];
        PFileNameEx DeadName = NULL;
        BOOLEAN Failed = FALSE, OtherFailures = FALSE;

        if (Number == ~0ULL ||
            !NT_SUCCESS(V->MFT->GetFileRecordDiskOffset(Number, &DiskOffset)) ||
            !NT_SUCCESS(V->ReadVolume(DiskOffset, RecordSize, Record)) ||
            RtlCompareMemory(Header->Header.TypeID, "FILE", 4) != 4 ||
            !NT_SUCCESS(NtfsApplyFixup(&Header->Header, RecordSize, V->BytesPerSector)) ||
            Header->ActualSize > RecordSize)
        {
            continue;
        }

        for (Offset = Header->AttributeOffset; Offset + FIELD_OFFSET(Attribute, Resident) + 8 <= Header->ActualSize;)
        {
            PAttribute Attr = reinterpret_cast<PAttribute>(Record + Offset);
            PFileNameEx Name;
            ULONGLONG Parent;
            PFileRecord ParentFile, Found;

            if (Attr->AttributeType == TypeAttributeEndMarker || Attr->Length == 0 ||
                Attr->Length > Header->ActualSize - Offset)
            {
                break;
            }
            Offset += Attr->Length;
            if (Attr->AttributeType != TypeFileName || Attr->IsNonResident)
                continue;

            Name = reinterpret_cast<PFileNameEx>(reinterpret_cast<PUCHAR>(Attr) + Attr->Resident.DataOffset);
            Parent = Name->ParentFileReference & 0x0000FFFFFFFFFFFFULL;
            NameCount++;
            if (Parent >= RecordCount || !TestBit(InUseMap, Parent) || !TestBit(DirectoryMap, Parent) ||
                Sequence[Parent] != (USHORT)(Name->ParentFileReference >> 48))
            {
                ULONG Known;

                if (!DeadName || (DeadName->NameType == NAME_TYPE_DOS &&
                                  Name->ParentFileReference == DeadName->ParentFileReference))
                {
                    DeadName = Name;
                }
                for (Known = 0; Known < DeadParentCount && DeadParents[Known] != Name->ParentFileReference; Known++)
                {
                }
                if (Known == DeadParentCount)
                {
                    if (DeadParentCount < RTL_NUMBER_OF(DeadParents))
                        DeadParents[DeadParentCount++] = Name->ParentFileReference;
                    else
                        OtherFailures = TRUE;
                }
                DeadNames++;
                Failed = TRUE;
                continue;
            }
            NTSTATUS Status = V->MFT->GetFileRecord((ULONG)Parent, &ParentFile);

            if (!NT_SUCCESS(Status))
            {
                Event(NtfsCheckNameRelinkFailed, Number, ((ULONGLONG)(ULONG)Status << 32) | (ULONG)Parent);
                Failed = TRUE;
                OtherFailures = TRUE;
                continue;
            }

            RtlCopyMemory(NameBuffer, Name->Name, Name->NameLength * sizeof(WCHAR));
            NameBuffer[Name->NameLength] = 0;
            if (NT_SUCCESS(V->MFT->GetFileRecordInDirectory(ParentFile, NameBuffer, &Found)))
            {
                BOOLEAN Same = Found->RecordNumber == (UINT32)Number;

                delete Found;
                if (Same)
                {
                    Event(NtfsCheckNameFoundUncounted, Number, Parent);
                    delete ParentFile;
                    continue;
                }
            }

            {
                Directory ParentIndex(V);

                Status = ParentIndex.AddFileToDirectory(ParentFile,
                                                        Number | ((ULONGLONG)Sequence[Number] << 48),
                                                        Name);
                if (NT_SUCCESS(Status))
                {
                    Relinked++;
                    Event(NtfsCheckNameRelinked, Number, Parent);
                    if (StaleSizeMap)
                        SetBit(StaleSizeMap, Number);
                }
                else
                {
                    Event(NtfsCheckNameRelinkFailed, Number, ((ULONGLONG)(ULONG)Status << 32) | (ULONG)Parent);
                    Failed = TRUE;
                    OtherFailures = TRUE;
                }
            }
            delete ParentFile;
        }

        if (DeadNames && DeadNames < NameCount && !OtherFailures)
        {
            ULONG RemovedTotal = 0, Removed;
            PFileRecord File;

            if (NT_SUCCESS(V->MFT->GetFileRecord((ULONG)Number, &File)))
            {
                for (ULONG Dead = 0; Dead < DeadParentCount; Dead++)
                {
                    if (NT_SUCCESS(V->MFT->RemoveFileNamesUnderParent(File, DeadParents[Dead], &Removed)))
                        RemovedTotal += Removed;
                }
                delete File;
            }
            if (RemovedTotal == DeadNames)
            {
                Out->Errors--;
                Out->RemovedNames += RemovedTotal;
                Out->RelinkedNames += Relinked;
                Event(NtfsCheckLostNameRemoved, Number, RemovedTotal);
            }
        }
        else if (Relinked && !Failed)
        {
            Out->Errors--;
            Out->RelinkedNames += Relinked;
        }
        else if (!Relinked && DeadName && DeadNames == NameCount)
        {
            RememberLost(Number, DeadName);
        }
    }

    delete[] Record;
    if (OrphanCount)
        V->FlushVolume();
}

void
VolumeCheck::RememberNameKey(_In_ ULONGLONG Owner, _In_ ULONG Hash)
{
    if (NameKeysIncomplete)
        return;
    if (NameKeyCount == NameKeyCapacity)
    {
        ULONG Capacity = NameKeyCapacity ? NameKeyCapacity * 2 : 1024;
        ULONGLONG* Grown = Capacity > NameKeyCapacity ? new(PagedPool, TAG_NTFS) ULONGLONG[Capacity] : NULL;

        if (!Grown)
        {
            NameKeysIncomplete = TRUE;
            return;
        }
        if (NameKeys)
            RtlCopyMemory(Grown, NameKeys, NameKeyCount * sizeof(ULONGLONG));
        delete[] NameKeys;
        NameKeys = Grown;
        NameKeyCapacity = Capacity;
    }
    NameKeys[NameKeyCount++] = (Owner << 32) | Hash;
}

void
VolumeCheck::SortNameKeys()
{
    ULONG Count = NameKeyCount;

    if (Count < 2)
        return;
    for (ULONG Start = Count / 2; Start-- > 0;)
    {
        for (ULONG Root = Start; 2 * Root + 1 < Count;)
        {
            ULONG Child = 2 * Root + 1;

            if (Child + 1 < Count && NameKeys[Child] < NameKeys[Child + 1])
                Child++;
            if (NameKeys[Root] >= NameKeys[Child])
                break;
            ULONGLONG Swap = NameKeys[Root];
            NameKeys[Root] = NameKeys[Child];
            NameKeys[Child] = Swap;
            Root = Child;
        }
    }
    for (ULONG End = Count - 1; End > 0; End--)
    {
        ULONGLONG Swap = NameKeys[0];
        NameKeys[0] = NameKeys[End];
        NameKeys[End] = Swap;
        for (ULONG Root = 0; 2 * Root + 1 < End;)
        {
            ULONG Child = 2 * Root + 1;

            if (Child + 1 < End && NameKeys[Child] < NameKeys[Child + 1])
                Child++;
            if (NameKeys[Root] >= NameKeys[Child])
                break;
            Swap = NameKeys[Root];
            NameKeys[Root] = NameKeys[Child];
            NameKeys[Child] = Swap;
            Root = Child;
        }
    }
}

BOOLEAN
VolumeCheck::HasNameKey(_In_ ULONGLONG Owner, _In_ ULONG Hash)
{
    ULONGLONG Key = (Owner << 32) | Hash;
    ULONG Low = 0, High = NameKeyCount;

    if (NameKeysIncomplete)
        return TRUE;
    while (Low < High)
    {
        ULONG Middle = Low + (High - Low) / 2;

        if (NameKeys[Middle] < Key)
            Low = Middle + 1;
        else
            High = Middle;
    }
    return Low < NameKeyCount && NameKeys[Low] == Key;
}

/* Matches an index entry to one name of the file. Each name is counted once:
 * an entry for a name that is counted already is a second copy. */
VolumeCheck::NameMatch
VolumeCheck::ConsumeNameKey(_In_ ULONGLONG Owner, _In_ ULONG Hash)
{
    ULONGLONG Key = (Owner << 32) | Hash;
    ULONG Low = 0, High = NameKeyCount;

    if (NameKeysIncomplete || !NameKeyUsed)
        return HasNameKey(Owner, Hash) ? NameFresh : NameAbsent;
    while (Low < High)
    {
        ULONG Middle = Low + (High - Low) / 2;

        if (NameKeys[Middle] < Key)
            Low = Middle + 1;
        else
            High = Middle;
    }
    if (Low >= NameKeyCount || NameKeys[Low] != Key)
        return NameAbsent;
    for (ULONG Index = Low; Index < NameKeyCount && NameKeys[Index] == Key; Index++)
    {
        if (!TestBit(NameKeyUsed, Index))
        {
            SetBit(NameKeyUsed, Index);
            return NameFresh;
        }
    }
    return NameRepeated;
}

struct ListFilterContext
{
    VolumeCheck* Check;
    ULONGLONG Base;
};

BOOLEAN
VolumeCheck::KeepListEntry(_In_ void* Context, _In_ const AttributeListEx* Entry)
{
    ListFilterContext* Filter = static_cast<ListFilterContext*>(Context);
    VolumeCheck* Check = Filter->Check;
    ULONGLONG Record = Entry->BaseFileRef & 0x0000FFFFFFFFFFFFULL;
    USHORT SequenceNumber = (USHORT)(Entry->BaseFileRef >> 48);

    if (Record == Filter->Base)
        return TRUE;
    if (Record >= Check->RecordCount || Check->ExtensionOwner[Record] != (ULONG)Filter->Base + 1)
        return FALSE;
    return SequenceNumber == 0 || Check->Sequence[Record] == SequenceNumber;
}

BOOLEAN
VolumeCheck::MarkListedRecord(_In_ void* Context, _In_ const AttributeListEx* Entry)
{
    ListFilterContext* Filter = static_cast<ListFilterContext*>(Context);

    if (KeepListEntry(Context, Entry))
        SetBit(Filter->Check->ListedMap, Entry->BaseFileRef & 0x0000FFFFFFFFFFFFULL);
    return TRUE;
}

/* A record that this check made for a file is not in our copy of the bitmap, which is written back later. */
BOOLEAN
VolumeCheck::AddNewRecord(_In_ void* Context, _In_ const AttributeListEx* Entry)
{
    ListFilterContext* Filter = static_cast<ListFilterContext*>(Context);
    VolumeCheck* Check = Filter->Check;
    ULONGLONG Record = Entry->BaseFileRef & 0x0000FFFFFFFFFFFFULL;

    if (Record / 8 < Check->MftBitmapLength)
        SetBit(Check->MftBitmap, Record);
    if (Record != Filter->Base && Record < Check->RecordCount)
    {
        Check->ExtensionOwner[Record] = (ULONG)Filter->Base + 1;
        Check->Sequence[Record] = (USHORT)(Entry->BaseFileRef >> 48);
    }
    return TRUE;
}

/* A stop while a list was written leaves its old length: the last entries are missing, or are there twice. */
void
VolumeCheck::FindUnlistedRecords()
{
    ULONG Dropped, DroppedNames;
    BOOLEAN DroppedData;

    ListedMap = AllocateMap(RecordCount);
    UnlistedMap = AllocateMap(RecordCount);
    if (!ListedMap || !UnlistedMap)
        return;
    for (ULONGLONG Number = CHECK_FIRST_USER_RECORD; Number < RecordCount; Number++)
    {
        ListFilterContext Filter = { this, Number };
        PFileRecord File;

        if (!TestBit(AttrListMap, Number) || !TestBit(InUseMap, Number) || !NT_SUCCESS(LoadLiveRecord(Number, &File)))
            continue;
        File->FilterAttributeList(MarkListedRecord, &Filter, FALSE, &Dropped, &DroppedNames, &DroppedData);
        delete File;
    }
    for (ULONGLONG Number = CHECK_FIRST_USER_RECORD; Number < RecordCount; Number++)
    {
        if (ExtensionOwner[Number] && !TestBit(ListedMap, Number))
            SetBit(UnlistedMap, ExtensionOwner[Number] - 1);
    }
}

/* TRUE if some record names Base as its base: an in-use one, valid or
 * faulted, or a FILE record whose fixup fails. */
BOOLEAN
VolumeCheck::HasExtensions(_In_ ULONGLONG Base)
{
    return TestBit(ExtendedMap, Base);
}

/* Removes a list that names only its own record. Its clusters are free then, except those another file uses too. */
BOOLEAN
VolumeCheck::CollapseList(_In_ PFileRecord File)
{
    PAttribute List = File->GetAttribute(TypeAttributeList, NULL);
    PDataRun Runs = List && List->IsNonResident ? File->FindNonResidentData(List) : NULL;
    BOOLEAN Done = NT_SUCCESS(File->CollapseUnneededAttributeList());

    for (PDataRun Run = Runs; Done && Run; Run = Run->NextRun)
    {
        for (ULONGLONG Lcn = Run->LCN; !Run->IsSparse && Lcn < Run->LCN + Run->Length && Lcn < ClusterCount; Lcn++)
        {
            if (TestBit(UsedMap, Lcn) && !TestBit(CrossMap, Lcn))
            {
                ClearBit(UsedMap, Lcn);
                Out->UsedClusters--;
            }
        }
    }
    FreeDataRun(Runs);
    return Done;
}

void
VolumeCheck::CheckAttributeLists()
{
    ULONGLONG Rebuild[CHECK_LIST_REBUILDS];
    ULONG RebuildCount = 0;

    FindUnlistedRecords();
    for (ULONGLONG Number = 0; Number < RecordCount; Number++)
    {
        ListFilterContext Filter = { this, Number };
        ULONG Dropped, DroppedNames;
        BOOLEAN DroppedData;
        BOOLEAN Unneeded, Consistent, NotCleaned, Repaired = FALSE;
        ULONG Known;
        PFileRecord File;
        NTSTATUS Status;

        if (!TestBit(AttrListMap, Number) || !TestBit(InUseMap, Number))
            continue;
        if (!NT_SUCCESS(LoadLiveRecord(Number, &File)))
            continue;

        Status = File->FilterAttributeList(KeepListEntry, &Filter, FALSE, &Dropped, &DroppedNames, &DroppedData);
        if (!NT_SUCCESS(Status) && Status != STATUS_INSUFFICIENT_RESOURCES)
        {
            /* With no extension record, every attribute is in the base record
             * and the list carries nothing: removing it makes the attributes
             * readable again. A list with extensions is written again from
             * the records once they are all known. */
            Event(NtfsCheckAttributeListUnreadable, Number, (ULONG)Status);
            if (RepairRecords && !HasExtensions(Number) && NT_SUCCESS(File->RemoveAttributeList()))
            {
                Out->Errors--;
                Out->RepairedAttributeLists++;
                Event(NtfsCheckAttributeListRemoved, Number, 0);
            }
            else if (RepairRecords && HasExtensions(Number) && RebuildCount < CHECK_LIST_REBUILDS)
            {
                Rebuild[RebuildCount++] = Number;
            }
        }
        Known = LostPartCount;
        NotCleaned = NT_SUCCESS(Status) && Dropped != 0;
        Consistent = NT_SUCCESS(Status) && FindLostParts(File, Number);
        if (NT_SUCCESS(Status) && Dropped)
        {
            Event(NtfsCheckAttributeListBad, Number, Dropped);
            if (RepairRecords &&
                NT_SUCCESS(File->FilterAttributeList(KeepListEntry, &Filter, TRUE, &Dropped, &DroppedNames, &DroppedData)))
            {
                Out->Errors--;
                Out->RepairedAttributeLists++;
                NotCleaned = FALSE;
                Repaired = TRUE;
                Event(NtfsCheckAttributeListFixed, Number, Dropped);
                if (DroppedData && !(File->Header->Flags & FR_IS_DIRECTORY))
                {
                    Event(NtfsCheckDataAttributeInserted, Number, 0);
                    File->FilterAttributeList(AddNewRecord, &Filter, FALSE, &Dropped, &DroppedNames, &DroppedData);
                }
            }
        }
        if (NT_SUCCESS(Status))
        {
            CheckLostParts(File, Number, Known, Consistent);
            /* The list still names records of other files. */
            for (ULONG Index = Known; NotCleaned && Index < LostPartCount; Index++)
                LostParts[Index].Blocked = TRUE;
        }

        /* Windows 11 26100.10251 cannot open a file whose unnamed entries carry name offset 0. */
        if (NT_SUCCESS(File->NormalizeAttributeList(FALSE, &Dropped)) && Dropped)
        {
            Event(NtfsCheckAttributeListOffsetBad, Number, Dropped);
            if (!RepairRecords)
                Out->CorrectableEntries += Dropped;
            if (RepairRecords && NT_SUCCESS(File->NormalizeAttributeList(TRUE, &Dropped)))
            {
                Out->RepairedAttributeLists++;
                Repaired = TRUE;
                Event(NtfsCheckAttributeListOffsetFixed, Number, Dropped);
            }
        }

        /* A list that names only the base record is no error, Windows leaves such lists itself. After a repair it goes,
         * with its clusters. */
        if (Repaired && NT_SUCCESS(File->DropUnneededAttributeList(FALSE, &Unneeded)) && Unneeded &&
            CollapseList(File))
        {
            Event(NtfsCheckAttributeListRemoved, Number, 0);
        }
        delete File;
    }
    if (RebuildCount)
        RebuildAttributeLists(Rebuild, RebuildCount);
    if (RepairRecords)
        V->FlushVolume();
}

struct StreamPiece
{
    ULONGLONG FirstVcn;
    ULONGLONG Record;
    PCWSTR Name;        /* In the list that the file record holds */
    USHORT AttributeId;
    UCHAR NameLength;
    BOOLEAN Kept;
};

struct PieceList
{
    ListFilterContext Filter;
    StreamPiece* Pieces;
    ULONG Count;
    ULONG Capacity;
    BOOLEAN Failed;
};

BOOLEAN
VolumeCheck::CollectPiece(_In_ void* Context, _In_ const AttributeListEx* Entry)
{
    PieceList* List = static_cast<PieceList*>(Context);
    StreamPiece* Piece;

    if (Entry->Type != TypeData || List->Failed)
        return TRUE;
    if (List->Count == List->Capacity)
    {
        ULONG Capacity = List->Capacity ? List->Capacity * 2 : 32;
        StreamPiece* Grown = new(PagedPool, TAG_NTFS) StreamPiece[Capacity];

        if (!Grown)
        {
            List->Failed = TRUE;
            return TRUE;
        }
        if (List->Count)
            RtlCopyMemory(Grown, List->Pieces, List->Count * sizeof(StreamPiece));
        delete[] List->Pieces;
        List->Pieces = Grown;
        List->Capacity = Capacity;
    }
    Piece = &List->Pieces[List->Count++];
    Piece->FirstVcn = Entry->FirstVCN;
    Piece->Record = Entry->BaseFileRef & 0x0000FFFFFFFFFFFFULL;
    Piece->Name = reinterpret_cast<PCWSTR>(reinterpret_cast<const UCHAR*>(Entry) + Entry->NameOffset);
    Piece->AttributeId = Entry->AttributeId;
    Piece->NameLength = Entry->NameLength;
    Piece->Kept = KeepListEntry(&List->Filter, Entry);
    return TRUE;
}

static BOOLEAN
IsSameStream(_In_ const StreamPiece* Left, _In_ const StreamPiece* Right)
{
    return Left->NameLength == Right->NameLength &&
           RtlCompareMemory(Left->Name, Right->Name, Left->NameLength * sizeof(WCHAR)) == Left->NameLength * sizeof(WCHAR);
}

/* TRUE if the name and, for $FILE_NAME, the value lie inside the attribute. */
static BOOLEAN
IsNameInside(_In_ PAttribute Attr)
{
    const FileNameEx* Name;

    if (Attr->NameLength && (ULONG)Attr->NameOffset + Attr->NameLength * sizeof(WCHAR) > Attr->Length)
        return FALSE;
    if (Attr->AttributeType != TypeFileName)
        return TRUE;
    if (Attr->IsNonResident || Attr->Resident.DataLength < FIELD_OFFSET(FileNameEx, Name) ||
        Attr->Resident.DataLength > Attr->Length || Attr->Resident.DataOffset > Attr->Length - Attr->Resident.DataLength)
        return FALSE;
    Name = reinterpret_cast<const FileNameEx*>(reinterpret_cast<PUCHAR>(Attr) + Attr->Resident.DataOffset);
    return FIELD_OFFSET(FileNameEx, Name) + Name->NameLength * sizeof(WCHAR) <= Attr->Resident.DataLength;
}

/* Looks for streams of a file whose list no longer covers all clusters. Folders and system files are left alone.
 * FALSE if the list contradicts itself. */
BOOLEAN
VolumeCheck::FindLostParts(_In_ PFileRecord File, _In_ ULONGLONG Number)
{
    PieceList List = { { this, Number }, NULL, 0, 0, FALSE };
    ULONG Dropped, DroppedNames, Next;
    ULONG Before = LostPartCount;
    BOOLEAN DroppedData, Consistent = TRUE, Repeated = FALSE;
    NTSTATUS Status;

    if (Number < CHECK_FIRST_USER_RECORD || (File->Header->Flags & FR_IS_DIRECTORY) || File->Header->BaseFileRecord)
        return TRUE;
    Status = File->FilterAttributeList(CollectPiece, &List, FALSE, &Dropped, &DroppedNames, &DroppedData);
    if (!NT_SUCCESS(Status) || List.Failed)
        List.Count = 0;

    for (ULONG First = 0; First < List.Count; First = Next)
    {
        const StreamPiece* Start = &List.Pieces[First];
        LostPart Part = {};
        ULONG Known = LostPartCount, Kept = 0;
        ULONGLONG Covered = 0, Clusters = 0;
        BOOLEAN Usable = TRUE, Resident = FALSE;

        Part.Number = Number;
        Part.Name = const_cast<PWSTR>(Start->Name);
        Part.NameLength = Start->NameLength;
        /* Its attributes are found by a name that ends at the first zero. */
        for (ULONG Index = 0; Index < Start->NameLength; Index++)
            Part.Blocked |= Start->Name[Index] == 0;
        /* In a sound list the entries of one stream stand together. */
        ListWork += First;
        /* Out of work: the list is left as it is. */
        if (ListWork > CHECK_LIST_WORK)
            Repeated = TRUE;
        for (ULONG Index = 0; Index < First && !Repeated; Index++)
            Repeated = IsSameStream(&List.Pieces[Index], Start);
        for (Next = First; Next < List.Count; Next++)
        {
            const StreamPiece* Piece = &List.Pieces[Next];
            PFileRecord Owner = File;
            BOOLEAN Found = FALSE;

            if (!IsSameStream(Piece, Start))
                break;
            if (!Piece->Kept || !Usable)
                continue;
            Kept++;
            if (Kept == 1 && Piece->FirstVcn != 0)
                Part.Kind = LostPartStart;
            if (Part.Kind == LostPartStart)
                continue;
            if (Resident)
            {
                /* An older check put an empty stream in the place of the lost start. */
                Part.Kind = LostPartStart;
                continue;
            }
            if (Piece->Record != Number && !NT_SUCCESS(LoadLiveRecord(Piece->Record, &Owner)))
            {
                Usable = FALSE;
                continue;
            }
            for (ULONG Offset = Owner->Header->AttributeOffset;
                 Offset + FIELD_OFFSET(Attribute, Resident) + 8 <= Owner->Header->ActualSize;)
            {
                PAttribute Attr = reinterpret_cast<PAttribute>(Owner->Data + Offset);

                if (Attr->AttributeType == TypeAttributeEndMarker || Attr->Length < FIELD_OFFSET(Attribute, Resident) + 8)
                    break;
                Offset += Attr->Length;
                if (Attr->AttributeType != TypeData || Attr->AttributeID != Piece->AttributeId)
                    continue;
                if (!Attr->IsNonResident)
                {
                    Resident = Found = Piece->FirstVcn == 0;
                    break;
                }
                Found = Attr->NonResident.FirstVCN == Piece->FirstVcn && Piece->FirstVcn >= Covered &&
                        Attr->NonResident.LastVCN + 1 >= Piece->FirstVcn;
                if (!Found)
                    break;
                if (Piece->FirstVcn == 0)
                {
                    Clusters = Attr->NonResident.AllocatedSize / ClusterSize;
                    Part.DataSize = Attr->NonResident.DataSize;
                    Part.Flags = Attr->Flags;
                    Part.CompressionUnitSize = Attr->NonResident.CompressionUnitSize;
                    Found = Attr->NonResident.AllocatedSize % ClusterSize == 0 && Part.DataSize <= Attr->NonResident.AllocatedSize;
                }
                else if (Piece->FirstVcn > Covered)
                {
                    Part.Kind = LostPartGap;
                    Part.FirstVcn = Covered;
                    Part.Length = Piece->FirstVcn - Covered;
                    RememberLostPart(&Part);
                }
                Covered = Attr->NonResident.LastVCN + 1;
                break;
            }
            if (Owner != File)
                delete Owner;
            Usable = Found;
        }

        if (Usable && Kept == 0)
        {
            Part.Kind = LostPartAll;
            RememberLostPart(&Part);
        }
        else if (Usable && Part.Kind == LostPartStart)
        {
            RememberLostPart(&Part);
        }
        else if (Usable && !Resident && Covered < Clusters)
        {
            Part.Kind = LostPartGap;
            Part.AtEnd = TRUE;
            Part.FirstVcn = Covered;
            Part.Length = Clusters - Covered;
            RememberLostPart(&Part);
        }
        /* A list that contradicts itself is not repaired; the shape check reports it. */
        if (!Usable || (Part.Kind == LostPartGap && Covered > Clusters))
        {
            Consistent = FALSE;
            ForgetLostParts(Known);
        }
        else if (LostPartCount == Known + 1 && Part.Kind == LostPartGap && (Part.Flags & ~ATTR_SPARSE) && Part.AtEnd &&
                 Part.FirstVcn * ClusterSize >= Part.DataSize)
        {
            /* All data is there. A cut inside a compression unit is only reported. */
            if (Part.CompressionUnitSize && (Part.CompressionUnitSize > 16 ||
                                             (Part.FirstVcn & ((1ULL << Part.CompressionUnitSize) - 1))))
                LostParts[Known].Blocked = TRUE;
        }
        else if (LostPartCount > Known && Part.Kind == LostPartGap && (Part.Flags & ~ATTR_SPARSE))
        {
            ForgetLostParts(Known + 1);
            LostParts[Known].Kind = LostPartUnusable;
        }
    }
    delete[] List.Pieces;
    if (Repeated)
        ForgetLostParts(Before);
    return Consistent && !Repeated;
}

void
VolumeCheck::ForgetLostParts(_In_ ULONG Keep)
{
    while (LostPartCount > Keep)
        delete[] LostParts[--LostPartCount].Name;
}

/* TRUE if both records hold the same part of one attribute, or one name twice, or if that cannot be told. */
static BOOLEAN
RecordsOverlap(_In_ PFileRecord Left, _In_ PFileRecord Right, _Inout_ PULONGLONG Work)
{
    for (ULONG Offset = Left->Header->AttributeOffset;
         Offset + FIELD_OFFSET(Attribute, Resident) + 8 <= Left->Header->ActualSize;)
    {
        PAttribute First = reinterpret_cast<PAttribute>(Left->Data + Offset);

        if (First->AttributeType == TypeAttributeEndMarker || First->Length < FIELD_OFFSET(Attribute, Resident) + 8)
            break;
        if (First->Length > Left->Header->ActualSize - Offset || !IsNameInside(First))
            return TRUE;
        Offset += First->Length;
        if (First->AttributeType == TypeAttributeList)
            continue;
        for (ULONG Other = Right->Header->AttributeOffset;
             Other + FIELD_OFFSET(Attribute, Resident) + 8 <= Right->Header->ActualSize;)
        {
            PAttribute Second = reinterpret_cast<PAttribute>(Right->Data + Other);

            *Work += CHECK_LIST_PAIR;
            if (Second->AttributeType == TypeAttributeEndMarker || Second->Length < FIELD_OFFSET(Attribute, Resident) + 8)
                break;
            if (Second->Length > Right->Header->ActualSize - Other || !IsNameInside(Second))
                return TRUE;
            Other += Second->Length;
            if (First->AttributeType != Second->AttributeType || First->NameLength != Second->NameLength ||
                RtlCompareMemory(reinterpret_cast<PUCHAR>(First) + First->NameOffset,
                                 reinterpret_cast<PUCHAR>(Second) + Second->NameOffset,
                                 First->NameLength * sizeof(WCHAR)) != First->NameLength * sizeof(WCHAR))
                continue;
            if (First->AttributeType == TypeFileName && !First->IsNonResident && !Second->IsNonResident)
            {
                const FileNameEx* Name = reinterpret_cast<const FileNameEx*>(reinterpret_cast<PUCHAR>(First) + First->Resident.DataOffset);
                const FileNameEx* Twin = reinterpret_cast<const FileNameEx*>(reinterpret_cast<PUCHAR>(Second) + Second->Resident.DataOffset);

                if (Name->ParentFileReference == Twin->ParentFileReference && Name->NameLength == Twin->NameLength &&
                    RtlCompareMemory(Name->Name, Twin->Name, Name->NameLength * sizeof(WCHAR)) == Name->NameLength * sizeof(WCHAR))
                    return TRUE;
                continue;
            }
            if (!First->IsNonResident || !Second->IsNonResident ||
                (First->NonResident.FirstVCN <= Second->NonResident.LastVCN &&
                 Second->NonResident.FirstVCN <= First->NonResident.LastVCN))
                return TRUE;
        }
    }
    return FALSE;
}

/* Writes the list again from the listed records and those that only the list does not know. FALSE if such a record
 * exists, but the list could not be written: what it holds must not count as lost. */
BOOLEAN
VolumeCheck::RestoreListEntries(_In_ PFileRecord File, _In_ ULONGLONG Number)
{
    PFileRecord* Parts;
    ULONG Count = 0, Loaded = 0, Added = 0;
    BOOLEAN Overlap = FALSE, Restored = TRUE;
    NTSTATUS Status = STATUS_SUCCESS;

    if (ListWork > CHECK_LIST_WORK)
        return FALSE;
    for (ULONGLONG Record = 0; Record < RecordCount; Record++)
        Count += ExtensionOwner[Record] == (ULONG)Number + 1;
    ListWork += 3 * RecordCount;
    if (ListWork > CHECK_LIST_WORK)
        return FALSE;
    Parts = new(PagedPool, TAG_NTFS) PFileRecord[Count + 1];
    if (!Parts)
        return FALSE;

    /* The listed ones first */
    for (ULONG Pass = 0; Pass < 2 && NT_SUCCESS(Status); Pass++)
    {
        for (ULONGLONG Record = 0; Record < RecordCount && NT_SUCCESS(Status); Record++)
        {
            BOOLEAN Clash;

            if (ExtensionOwner[Record] != (ULONG)Number + 1 || !TestBit(ListedMap, Record) != (Pass == 1))
                continue;
            Status = LoadLiveRecord(Record, &Parts[Loaded]);
            if (!NT_SUCCESS(Status))
                break;
            Clash = RecordsOverlap(File, Parts[Loaded], &ListWork);
            for (ULONG Index = 0; Index < Loaded && !Clash && ListWork <= CHECK_LIST_WORK; Index++)
                Clash = RecordsOverlap(Parts[Index], Parts[Loaded], &ListWork);
            if (ListWork > CHECK_LIST_WORK)
            {
                delete Parts[Loaded];
                Status = STATUS_INSUFFICIENT_RESOURCES;
                break;
            }
            if (Clash && Pass == 1)
            {
                /* An old copy; it is freed once the file is complete without it. */
                delete Parts[Loaded];
                continue;
            }
            Overlap |= Clash;
            Added += Pass;
            Loaded++;
        }
    }
    if (!NT_SUCCESS(Status))
    {
        Restored = FALSE;
    }
    else if (!Overlap)
    {
        Status = RepairRecords ? File->RebuildAttributeList(Parts, Loaded) : STATUS_MEDIA_WRITE_PROTECTED;
        Restored = NT_SUCCESS(Status);
        if (Status != STATUS_ALREADY_COMPLETE)
            Event(NtfsCheckAttributeListIncomplete, Number, Added);
        if (Restored && Status != STATUS_ALREADY_COMPLETE)
        {
            Out->Errors--;
            Out->RepairedAttributeLists++;
            Event(NtfsCheckAttributeListRebuilt, Number, Loaded);
        }
        for (ULONG Index = 0; Restored && Index < Loaded; Index++)
            SetBit(ListedMap, Parts[Index]->RecordNumber);
    }
    else
    {
        Restored = Added == 0;
    }
    while (Loaded)
        delete Parts[--Loaded];
    delete[] Parts;
    return Restored;
}

/* TRUE if a record of the file that is not in the list holds a part of that stream. */
BOOLEAN
VolumeCheck::IsPartElsewhere(_In_ const LostPart* Part)
{
    BOOLEAN Found = FALSE;

    ListWork += RecordCount;
    if (ListWork > CHECK_LIST_WORK)
        return TRUE;
    for (ULONGLONG Record = 0; Record < RecordCount && !Found; Record++)
    {
        PFileRecord Extension;

        if (ExtensionOwner[Record] != (ULONG)Part->Number + 1 || TestBit(ListedMap, Record))
            continue;
        if (!NT_SUCCESS(LoadLiveRecord(Record, &Extension)))
            return TRUE;
        for (ULONG Offset = Extension->Header->AttributeOffset;
             !Found && Offset + FIELD_OFFSET(Attribute, Resident) + 8 <= Extension->Header->ActualSize;)
        {
            PAttribute Attr = reinterpret_cast<PAttribute>(Extension->Data + Offset);

            if (Attr->AttributeType == TypeAttributeEndMarker || Attr->Length < FIELD_OFFSET(Attribute, Resident) + 8)
                break;
            Offset += Attr->Length;
            if (Attr->AttributeType != TypeData || !Attr->IsNonResident)
                continue;
            Found = !IsNameInside(Attr) ||
                    (Attr->NameLength == Part->NameLength &&
                     RtlCompareMemory(reinterpret_cast<PUCHAR>(Attr) + Attr->NameOffset, Part->Name,
                                      Part->NameLength * sizeof(WCHAR)) == Part->NameLength * sizeof(WCHAR) &&
                     (Part->Kind != LostPartGap || (Attr->NonResident.FirstVCN < Part->FirstVcn + Part->Length &&
                                                    Attr->NonResident.LastVCN >= Part->FirstVcn)));
        }
        delete Extension;
    }
    return Found;
}

/* Known = lost parts before those of this file */
void
VolumeCheck::CheckLostParts(_In_ PFileRecord File, _In_ ULONGLONG Number, _In_ ULONG Known, _In_ BOOLEAN Consistent)
{
    BOOLEAN Unlisted = FALSE;

    if (Number < CHECK_FIRST_USER_RECORD || (File->Header->Flags & FR_IS_DIRECTORY) || File->Header->BaseFileRecord)
        return;
    if (!ListedMap || !UnlistedMap)
    {
        ForgetLostParts(Known);
        return;
    }
    if (!Consistent || TestBit(UnlistedMap, Number))
    {
        Unlisted = TRUE;
        ULONG Keep = Known;
        BOOLEAN Restored = RestoreListEntries(File, Number);

        /* Streams with nothing left are not in the new list. */
        for (ULONG Index = Known; Index < LostPartCount; Index++)
        {
            if (LostParts[Index].Kind == LostPartAll)
            {
                LostPart Part = LostParts[Index];

                LostParts[Index] = LostParts[Keep];
                LostParts[Keep++] = Part;
            }
        }
        ForgetLostParts(Keep);
        /* A list that still contradicts itself is left alone. */
        if (Restored && !FindLostParts(File, Number))
            ForgetLostParts(Keep);
    }
    for (ULONG Index = Known; Index < LostPartCount; Index++)
    {
        /* What such a record holds is not lost: nothing of the file may be changed. */
        if (Unlisted && IsPartElsewhere(&LostParts[Index]))
        {
            for (ULONG Other = Known; Other < LostPartCount; Other++)
                LostParts[Other].Blocked = TRUE;
        }
    }
    for (ULONG Index = Known; Index < LostPartCount; Index++)
        ReportLostPart(NtfsCheckStreamPartLost, &LostParts[Index]);
}

void
VolumeCheck::RememberLostPart(_In_ const LostPart* Part)
{
    LostPart* Entry;

    if (LostPartCount == LostPartCapacity)
    {
        ULONG Capacity = LostPartCapacity ? LostPartCapacity * 2 : 16;
        LostPart* Grown = new(PagedPool, TAG_NTFS) LostPart[Capacity];

        if (!Grown)
            return;
        if (LostPartCount)
            RtlCopyMemory(Grown, LostParts, LostPartCount * sizeof(LostPart));
        delete[] LostParts;
        LostParts = Grown;
        LostPartCapacity = Capacity;
    }
    Entry = &LostParts[LostPartCount];
    *Entry = *Part;
    Entry->Name = new(PagedPool, TAG_NTFS) WCHAR[Part->NameLength + 1];
    if (!Entry->Name)
        return;
    RtlCopyMemory(Entry->Name, Part->Name, Part->NameLength * sizeof(WCHAR));
    Entry->Name[Part->NameLength] = 0;
    LostPartCount++;
}

/* The path of a file from the root of the volume, as far as the folders can be read. */
PCWSTR
VolumeCheck::BuildPath(_In_ ULONGLONG Number)
{
    ULONG Position = CHECK_PATH_LENGTH;
    BOOLEAN IsRoot = FALSE;

    if (!PathBuffer)
        PathBuffer = new(PagedPool, TAG_NTFS) WCHAR[CHECK_PATH_LENGTH + 1];
    if (!PathBuffer)
        return L"";
    PathBuffer[Position] = 0;

    for (ULONG Depth = 0; Depth < CHECK_FOLDER_DEPTH && !IsRoot; Depth++)
    {
        const FileNameEx* Best = NULL;
        PFileRecord File;
        PAttribute Attr;

        if (Number >= RecordCount || !NT_SUCCESS(LoadLiveRecord(Number, &File)))
            break;
        for (ULONG Offset = File->Header->AttributeOffset; Offset + sizeof(ULONG) * 2 <= File->Header->ActualSize;)
        {
            Attr = reinterpret_cast<PAttribute>(File->Data + Offset);
            if (Attr->AttributeType == TypeAttributeEndMarker || Attr->Length < FIELD_OFFSET(Attribute, Resident) + 8)
                break;
            Offset += Attr->Length;
            if (Attr->AttributeType != TypeFileName || Offset > File->Header->ActualSize ||
                !IsNameInside(Attr))
                continue;
            if (!Best || Best->NameType == CHECK_DOS_NAME)
                Best = reinterpret_cast<const FileNameEx*>(reinterpret_cast<PUCHAR>(Attr) + Attr->Resident.DataOffset);
        }
        if (!Best && (Attr = File->GetAttribute(TypeFileName, NULL)) != NULL && IsNameInside(Attr))
            Best = reinterpret_cast<const FileNameEx*>(reinterpret_cast<PUCHAR>(Attr) + Attr->Resident.DataOffset);
        if (!Best || Best->NameLength + 1u > Position)
        {
            delete File;
            break;
        }
        Position -= Best->NameLength;
        RtlCopyMemory(PathBuffer + Position, Best->Name, Best->NameLength * sizeof(WCHAR));
        PathBuffer[--Position] = L'\\';
        Number = Best->ParentFileReference & 0x0000FFFFFFFFFFFFULL;
        IsRoot = Number == _Root;
        delete File;
    }
    return PathBuffer + Position;
}

void
VolumeCheck::ReportLostPart(_In_ NtfsCheckEvent Kind, _In_ const LostPart* Part)
{
    NtfsCheckStreamPart Info;

    /* Behind the data: only the allocated size is wrong. */
    if (Part->Kind == LostPartGap && Part->AtEnd && Part->FirstVcn * ClusterSize >= Part->DataSize)
    {
        Event(NtfsCheckAttributeSizeInvalid, Part->Number, TypeData);
        return;
    }
    Info.Path = BuildPath(Part->Number);
    Info.Stream = Part->Name;
    Info.FirstByte = 0;
    Info.LastByte = ~0ULL;
    if (Part->Kind == LostPartGap)
    {
        Info.FirstByte = Part->FirstVcn * ClusterSize;
        Info.LastByte = min(Info.FirstByte + Part->Length * ClusterSize,
                            Part->DataSize > Info.FirstByte ? Part->DataSize : Info.FirstByte) - 1;
    }
    Event(Kind, Part->Number, reinterpret_cast<ULONG_PTR>(&Info));
}

/* The zeros are on the disk before the file maps them. */
NTSTATUS
VolumeCheck::FillLostPart(_In_ PFileRecord File, _In_ const LostPart* Part)
{
    PWSTR Name = Part->NameLength ? Part->Name : NULL;
    ULONGLONG Published = 0;
    DataRun Hole = {};
    PDataRun Runs = NULL;
    PUCHAR Zeros;
    LARGE_INTEGER Free;
    NTSTATUS Status;

    if (Part->Flags & ATTR_SPARSE)
    {
        Hole.Length = Part->Length;
        Hole.IsSparse = TRUE;
        return File->FillMappingGap(Name, &Hole, Part->FirstVcn, Part->Flags, Part->CompressionUnitSize, &Published);
    }

    Status = V->GetFreeClusters(&Free);
    if (NT_SUCCESS(Status) && (Part->Length > MAXULONG || Part->Length > (ULONGLONG)Free.QuadPart))
        Status = STATUS_DISK_FULL;
    if (NT_SUCCESS(Status))
        Status = V->AllocateClusters(0, (ULONG)Part->Length, MAXULONG, &Runs);
    if (!NT_SUCCESS(Status))
        return Status;
    Zeros = new(PagedPool, TAG_NTFS) UCHAR[CHECK_ZERO_CHUNK];
    if (!Zeros)
        Status = STATUS_INSUFFICIENT_RESOURCES;
    else
        RtlZeroMemory(Zeros, CHECK_ZERO_CHUNK);
    for (PDataRun Run = Runs; Run && NT_SUCCESS(Status); Run = Run->NextRun)
    {
        ULONGLONG Offset = Run->LCN * ClusterSize, End = Offset + Run->Length * ClusterSize;

        while (NT_SUCCESS(Status) && Offset < End)
        {
            ULONG Chunk = (ULONG)min(End - Offset, (ULONGLONG)CHECK_ZERO_CHUNK);

            Status = V->WriteVolume(Offset, Chunk, Zeros);
            Offset += Chunk;
        }
    }
    delete[] Zeros;
    if (NT_SUCCESS(Status))
        Status = V->FlushVolume();
    if (NT_SUCCESS(Status))
        Status = File->FillMappingGap(Name, Runs, Part->FirstVcn, 0, 0, &Published);
    /* With a part of them in the file already, the next check frees the others. */
    if (!NT_SUCCESS(Status) && !Published)
        V->ReleaseClusters(Runs);
    FreeDataRun(Runs);
    return Status;
}

void
VolumeCheck::RepairLostParts()
{
    for (ULONG Index = 0; Index < LostPartCount; Index++)
    {
        const LostPart* Part = &LostParts[Index];
        NTSTATUS Status = STATUS_SUCCESS;
        BOOLEAN Unused = Part->Kind == LostPartGap && Part->AtEnd && Part->FirstVcn * ClusterSize >= Part->DataSize;
        PFileRecord File;

        if (Part->Blocked)
            continue;
        /* The entries of this one are out of the list already. */
        if (Part->Kind != LostPartAll)
        {
            if (!NT_SUCCESS(LoadLiveRecord(Part->Number, &File)))
                continue;
            if (Unused)
                Status = File->LowerAllocatedSize(Part->NameLength ? Part->Name : NULL, Part->FirstVcn * ClusterSize);
            else if (Part->Kind == LostPartGap)
                Status = FillLostPart(File, Part);
            else
            {
                PAttribute Data = Part->NameLength ? NULL : File->GetAttribute(TypeData, NULL);

                /* The empty stream may be there already, or a stop came before it was made. */
                Status = File->RemoveStreamPieces(Part->Name, Part->NameLength, Data && !Data->IsNonResident ? 1 : 0);
            }
            delete File;
        }
        if (!NT_SUCCESS(Status))
            continue;
        Out->Errors--;
        Out->RepairedAttributes++;
        if (!Part->NameLength && (Unused || Part->Kind != LostPartGap) && StaleSizeMap)
            SetBit(StaleSizeMap, Part->Number);
        if (Unused)
        {
            Event(NtfsCheckAttributesCorrected, Part->Number, 1);
            continue;
        }
        ReportLostPart(Part->Kind == LostPartGap ? NtfsCheckStreamPartZeroed : NtfsCheckStreamEmptied, Part);
    }
    if (LostPartCount)
        V->FlushVolume();
}

void
VolumeCheck::RebuildAttributeLists(_In_reads_(Count) const ULONGLONG* Bases, _In_ ULONG Count)
{
    ULONGLONG* Extensions = new(PagedPool, TAG_NTFS) ULONGLONG[Count * CHECK_LIST_EXTENSIONS];
    ULONG ExtensionCount[CHECK_LIST_REBUILDS] = {};
    ULONG Reported = LostPartCount;
    BOOLEAN Usable[CHECK_LIST_REBUILDS];

    if (!Extensions)
        return;
    for (ULONG Base = 0; Base < Count; Base++)
        Usable[Base] = TRUE;

    /* One pass over the MFT finds every record that names one of the bases.
     * A list is only rebuilt when all of them can be read: a torn extension
     * held attributes that a new list would drop. */
    for (ULONGLONG First = 0; First < RecordCount; First += CHECK_RECORD_CHUNK)
    {
        ULONG Chunk = (ULONG)min((ULONGLONG)CHECK_RECORD_CHUNK, RecordCount - First);

        if (!NT_SUCCESS(ReadRecords(First, Chunk)))
        {
            for (ULONG Base = 0; Base < Count; Base++)
                Usable[Base] = FALSE;
            break;
        }
        for (ULONG Index = 0; Index < Chunk; Index++)
        {
            PFileRecordHeader Header = reinterpret_cast<PFileRecordHeader>(Records + Index * RecordSize);
            BOOLEAN IsFile = RtlCompareMemory(Header->Header.TypeID, "FILE", 4) == 4;
            ULONGLONG Owner;

            if (!IsFile && RtlCompareMemory(Header->Header.TypeID, "BAAD", 4) != 4)
                continue;
            Owner = Header->BaseFileRecord & 0x0000FFFFFFFFFFFFULL;
            if (Owner == 0)
                continue;
            for (ULONG Base = 0; Base < Count; Base++)
            {
                if (Bases[Base] != Owner)
                    continue;
                if (!IsFile || !NT_SUCCESS(NtfsApplyFixup(&Header->Header, RecordSize, V->BytesPerSector)))
                {
                    Usable[Base] = FALSE;
                }
                else if ((Header->Flags & FR_IN_USE) && (USHORT)(Header->BaseFileRecord >> 48) == Sequence[Owner])
                {
                    if (ExtensionCount[Base] == CHECK_LIST_EXTENSIONS)
                        Usable[Base] = FALSE;
                    else
                        Extensions[Base * CHECK_LIST_EXTENSIONS + ExtensionCount[Base]++] = First + Index;
                }
                break;
            }
        }
    }

    for (ULONG Base = 0; Base < Count; Base++)
    {
        PFileRecord Parts[CHECK_LIST_EXTENSIONS] = {};
        PFileRecord File = NULL;
        ULONG Loaded = 0;
        NTSTATUS Status;

        if (!Usable[Base] || ExtensionCount[Base] == 0)
            continue;
        Status = LoadLiveRecord(Bases[Base], &File);
        while (NT_SUCCESS(Status) && Loaded < ExtensionCount[Base])
        {
            Status = V->MFT->GetFileRecord((ULONG)Extensions[Base * CHECK_LIST_EXTENSIONS + Loaded], &Parts[Loaded]);
            if (NT_SUCCESS(Status))
                Loaded++;
        }
        if (NT_SUCCESS(Status))
            Status = File->RebuildAttributeList(Parts, Loaded);
        if (NT_SUCCESS(Status))
        {
            Out->Errors--;
            Out->RepairedAttributeLists++;
            Event(NtfsCheckAttributeListRebuilt, Bases[Base], Loaded);
            FindLostParts(File, Bases[Base]);
            while (Reported < LostPartCount)
                ReportLostPart(NtfsCheckStreamPartLost, &LostParts[Reported++]);
        }
        for (ULONG Index = 0; Index < Loaded; Index++)
            delete Parts[Index];
        delete File;
    }
    delete[] Extensions;
}

void
VolumeCheck::RememberLost(_In_ ULONGLONG Number, _In_ const FileNameEx* Name)
{
    if (LostCount == LostCapacity)
    {
        ULONG Capacity = LostCapacity ? LostCapacity * 2 : 16;
        LostFile* Grown = new(PagedPool, TAG_NTFS) LostFile[Capacity];

        if (!Grown)
            return;
        if (Lost)
            RtlCopyMemory(Grown, Lost, LostCount * sizeof(LostFile));
        delete[] Lost;
        Lost = Grown;
        LostCapacity = Capacity;
    }
    Lost[LostCount].Number = Number;
    Lost[LostCount].Parent = Name->ParentFileReference;
    Lost[LostCount].NameLength = Name->NameLength;
    RtlCopyMemory(Lost[LostCount].Name, Name->Name, Name->NameLength * sizeof(WCHAR));
    Lost[LostCount].Name[Name->NameLength] = 0;
    LostCount++;
}

static const UCHAR LostAndFoundSecurity[] =
{
    0x01, 0x00, 0x04, 0x90, 0x48, 0x00, 0x00, 0x00, 0x58, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x14, 0x00, 0x00, 0x00,
    0x02, 0x00, 0x34, 0x00, 0x02, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x14, 0x00, 0xFF, 0x01, 0x1F, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05,
    0x12, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x18, 0x00, 0xFF, 0x01, 0x1F, 0x00, 0x01, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05,
    0x20, 0x00, 0x00, 0x00, 0x20, 0x02, 0x00, 0x00,
    0x01, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x20, 0x00, 0x00, 0x00, 0x20, 0x02, 0x00, 0x00,
    0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x05, 0x12, 0x00, 0x00, 0x00
};

static void
FormatDecimal(_Out_ PWCHAR Out, _In_ ULONG Value, _In_ ULONG Digits)
{
    while (Digits--)
    {
        Out[Digits] = (WCHAR)(L'0' + Value % 10);
        Value /= 10;
    }
}

static NTSTATUS
CreateLostDirectory(_In_ PVolume V,
                    _In_ PFileRecord Parent,
                    _In_ PWCHAR Name,
                    _In_ ULONG FileAttributes,
                    _In_ UCHAR Control,
                    _Out_ PFileRecord* Directory)
{
    UCHAR Security[sizeof(LostAndFoundSecurity)];
    NTSTATUS Status;

    Status = V->MFT->CreateFileInDirectory(Parent, Name, (ULONG)NtfsWcsLen(Name), TRUE,
                                           FileAttributes, FALSE, Directory);
    if (!NT_SUCCESS(Status))
        return Status;

    RtlCopyMemory(Security, LostAndFoundSecurity, sizeof(Security));
    Security[3] = Control;
    Status = (*Directory)->SetSecurityDescriptor(Security, sizeof(Security));
    if (!NT_SUCCESS(Status))
    {
        delete *Directory;
        *Directory = NULL;
    }
    return Status;
}

/* One entry for each object ID and reparse point. As with Windows' chkdsk the first file keeps an ID that occurs twice. */
NTSTATUS
VolumeCheck::FillLinkIndexes(_In_ BOOLEAN ObjectIds, _In_ BOOLEAN ReparsePoints)
{
    for (ULONGLONG Number = 0; Number < RecordCount; Number++)
    {
        ULONGLONG Reference;
        ObjectIdEx ObjectId;
        PAttribute Attr;
        PFileRecord File;
        NTSTATUS Status = STATUS_SUCCESS;
        ULONG Tag = 0, Length = sizeof(Tag);

        if (!TestBit(InUseMap, Number) || !NT_SUCCESS(V->MFT->GetFileRecord((ULONG)Number, &File)))
            continue;
        if (File->Header->BaseFileRecord == 0 && (File->Header->Flags & FR_IN_USE))
        {
            Reference = ((ULONGLONG)File->Header->SequenceNumber << 48) | Number;
            if (ObjectIds && NT_SUCCESS(File->ReadObjectId(&ObjectId)))
            {
                Status = NtfsUpdateObjectIdIndex(V, &ObjectId, Reference, FALSE);
                if (Status == STATUS_DUPLICATE_NAME)
                {
                    Status = File->RemoveObjectIdAttribute();
                    if (NT_SUCCESS(Status))
                        Event(NtfsCheckObjectIdDeleted, Number, 0);
                }
            }
            Attr = ReparsePoints && NT_SUCCESS(Status) ? File->GetAttribute(TypeReparsePoint, NULL) : NULL;
            if (Attr && NT_SUCCESS(File->CopyData(Attr, reinterpret_cast<PUCHAR>(&Tag), &Length, 0)) && Length == 0)
                Status = NtfsUpdateReparseIndex(V, Tag, Reference, FALSE);
        }
        delete File;
        if (!NT_SUCCESS(Status))
            return Status;
    }
    return STATUS_SUCCESS;
}

NTSTATUS
VolumeCheck::DeleteExtendFile(_In_ PCWSTR Name)
{
    WCHAR Path[24] = L"\\$Extend\\";

    RtlCopyMemory(Path + 9, Name, sizeof(WCHAR) * (NtfsWcsLen(Name) + 1));
    return V->MFT->DeleteFile(Path, FALSE);
}

/*
 * Windows marks a volume dirty that has no $ObjId or $Reparse, and new
 * reparse points and object IDs need them. FN_INDEX_VIEW is set in the
 * $STANDARD_INFORMATION last: a file without it was not filled to the end,
 * so it is made again. One that cannot be filled is deleted, and the volume
 * stays dirty.
 */
void
VolumeCheck::MakeLinkIndexes()
{
    static const PCWSTR FileNames[2] = { L"$ObjId", L"$Reparse" };
    static const PCWSTR IndexNames[2] = { L"$O", L"$R" };
    PFileRecord Extend, Files[2] = { NULL, NULL };
    PAttribute Attr;
    NTSTATUS Filled;

    if (!TestBit(InUseMap, _Extend) || !TestBit(DirectoryMap, _Extend))
        return;
    for (ULONG Index = 0; Index < 2; Index++)
    {
        WCHAR Name[16];
        NTSTATUS Status;

        /* A volume of an old version has no $Extend here. Read it again, the first file changes it. */
        Status = V->MFT->GetFileRecord(_Extend, &Extend);
        if (!NT_SUCCESS(Status))
        {
            Event(NtfsCheckIndexFileNotMade, Index, (ULONG)Status);
            break;
        }
        RtlCopyMemory(Name, FileNames[Index], (NtfsWcsLen(FileNames[Index]) + 1) * sizeof(WCHAR));
        Status = V->MFT->GetFileRecordInDirectory(Extend, Name, &Files[Index]);
        if (NT_SUCCESS(Status))
        {
            BOOLEAN Unfinished;

            Attr = Files[Index]->GetAttribute(TypeStandardInformation, NULL);
            Unfinished = Attr && !Attr->IsNonResident &&
                !(reinterpret_cast<PStandardInformationEx>(GetResidentDataPointer(Attr))->FilePermissions & FN_INDEX_VIEW);
            delete Files[Index];
            Files[Index] = NULL;
            if (Unfinished)
            {
                delete Extend;
                Status = DeleteExtendFile(Name);
                if (!NT_SUCCESS(Status))
                {
                    Event(NtfsCheckIndexFileNotMade, Index, (ULONG)Status);
                    continue;
                }
                Status = V->MFT->GetFileRecord(_Extend, &Extend);
                if (!NT_SUCCESS(Status))
                {
                    Event(NtfsCheckIndexFileNotMade, Index, (ULONG)Status);
                    break;
                }
                Status = STATUS_NOT_FOUND;
            }
        }
        if (Status == STATUS_NOT_FOUND || Status == STATUS_OBJECT_NAME_NOT_FOUND)
        {
            Files[Index] = NULL;
            Status = V->MFT->CreateViewIndexFile(Extend, FileNames[Index], IndexNames[Index], &Files[Index]);
            if (!NT_SUCCESS(Status))
                Event(NtfsCheckIndexFileNotMade, Index, (ULONG)Status);
        }
        delete Extend;
    }

    if (!Files[0] && !Files[1])
        return;
    Filled = V->FlushVolume();
    /* Each on its own: without room for one of them the other can still be complete. */
    for (ULONG Index = 0; Index < 2; Index++)
    {
        PFileRecord File;
        NTSTATUS Status = Filled;

        if (!Files[Index])
            continue;
        if (NT_SUCCESS(Status))
            Status = FillLinkIndexes(Index == 0, Index == 1);
        if (NT_SUCCESS(Status))
            Status = V->FlushVolume();
        /* Filling the index changed the record. */
        if (NT_SUCCESS(Status))
            Status = V->MFT->GetFileRecord(Files[Index]->RecordNumber, &File);
        if (NT_SUCCESS(Status))
        {
            Attr = File->GetAttribute(TypeStandardInformation, NULL);
            Status = STATUS_FILE_CORRUPT_ERROR;
            if (Attr && !Attr->IsNonResident)
            {
                reinterpret_cast<PStandardInformationEx>(GetResidentDataPointer(Attr))->FilePermissions |= FN_INDEX_VIEW;
                Status = V->MFT->WriteFileRecordToMFT(File);
            }
            delete File;
        }
        if (NT_SUCCESS(Status))
        {
            Event(NtfsCheckIndexFileMade, Files[Index]->RecordNumber, Index);
            Out->ResetIndexes++;
        }
        else
        {
            Event(NtfsCheckIndexFileNotMade, Index, (ULONG)Status);
            DeleteExtendFile(FileNames[Index]);
        }
        delete Files[Index];
    }
}

/* Before the repairs that make files: those need security IDs. */
NTSTATUS
VolumeCheck::CheckSecurityIndexes()
{
    NtfsSecurityIndexCheck Result;
    NTSTATUS Status = V->CheckSecurityIndexes(RepairIndexes, &Result);

    if (Status == STATUS_INSUFFICIENT_RESOURCES)
        return Status;
    /* Not readable, so not proven sound */
    if (!NT_SUCCESS(Status) && !Result.Damaged[0] && !Result.Damaged[1] && !Result.Missing[0] && !Result.Missing[1])
        Result.Damaged[0] = Result.Damaged[1] = TRUE;
    for (ULONG Which = 0; Which < 2; Which++)
    {
        if (!Result.Damaged[Which] && !Result.Missing[Which] && !Result.Unlinked[Which])
            continue;
        Event(NtfsCheckSecurityIndexBad, Which, Result.Missing[Which]);
        if (!RepairIndexes || !NT_SUCCESS(Status))
            continue;
        Out->Errors--;
        Out->ResetIndexes++;
        Event(NtfsCheckSecurityIndexFixed, Which, Result.Added[Which]);
    }
    return STATUS_SUCCESS;
}

/* A new journal starts at 0, and Windows' chkdsk reports files with a higher USN than its end. */
void
VolumeCheck::ClearUsns()
{
    WCHAR Name[] = L"$UsnJrnl";
    PFileRecord Extend, File;
    ULONGLONG Cleared = 0, Failed = 0;
    NTSTATUS Status;

    if (!UsnSeen || !TestBit(InUseMap, _Extend) || !TestBit(DirectoryMap, _Extend) ||
        !NT_SUCCESS(V->MFT->GetFileRecord(_Extend, &Extend)))
        return;
    Status = V->MFT->GetFileRecordInDirectory(Extend, Name, &File);
    delete Extend;
    if (NT_SUCCESS(Status))
        delete File;
    if (Status != STATUS_NOT_FOUND && Status != STATUS_OBJECT_NAME_NOT_FOUND)
        return;

    for (ULONGLONG Number = 0; Number < RecordCount; Number++)
    {
        PStandardInformationEx Standard;
        PAttribute Attr;

        if (!TestBit(InUseMap, Number) || !NT_SUCCESS(V->MFT->GetFileRecord((ULONG)Number, &File)))
            continue;
        Attr = File->Header->BaseFileRecord == 0 ? File->GetAttribute(TypeStandardInformation, NULL) : NULL;
        if (Attr && !Attr->IsNonResident && Attr->Resident.DataLength >= sizeof(StandardInformationEx))
        {
            Standard = reinterpret_cast<PStandardInformationEx>(GetResidentDataPointer(Attr));
            if (Standard->UpdateSequenceNumber != 0)
            {
                Standard->UpdateSequenceNumber = 0;
                if (NT_SUCCESS(V->MFT->WriteFileRecordToMFT(File)))
                    Cleared++;
                else
                    Failed++;
            }
        }
        delete File;
    }
    if (Cleared)
        Event(NtfsCheckUsnCleared, Cleared, 0);
    if (Failed)
        Event(NtfsCheckUsnNotCleared, Failed, 0);
}

void
VolumeCheck::RecoverLostFiles()
{
    static const WCHAR Hex[] = L"0123456789ABCDEF";
    WCHAR FoundName[] = L"found.000";
    WCHAR GroupName[] = L"dir0000.chk";
    WCHAR NameBuffer[NTFS_MAX_FILE_NAME_LENGTH + 1];
    PFileRecord Root, Found = NULL, Existing;
    ULONG FoundIndex, Singles = 0, Groups = 0, Nameless[2] = {};

    if (!LostCount || !NT_SUCCESS(V->MFT->GetFileRecord(_Root, &Root)))
        return;

    for (FoundIndex = 0; FoundIndex < 1000; FoundIndex++)
    {
        FormatDecimal(FoundName + 6, FoundIndex, 3);
        if (!NT_SUCCESS(V->MFT->GetFileRecordInDirectory(Root, FoundName, &Existing)))
            break;
        delete Existing;
    }
    if (FoundIndex == 1000 ||
        !NT_SUCCESS(CreateLostDirectory(V, Root, FoundName, FILE_PERM_HIDDEN | FILE_PERM_SYSTEM, 0x90, &Found)))
    {
        delete Root;
        return;
    }
    delete Root;
    Event(NtfsCheckLostAndFound, Found->RecordNumber, FoundIndex);

    for (ULONG Index = 0; Index < LostCount; Index++)
    {
        ULONG Members = 0, First;
        PFileRecord Target = NULL;

        for (First = 0; First < Index && (!Lost[Index].Parent || Lost[First].Parent != Lost[Index].Parent); First++)
        {
        }
        if (First < Index)
            continue;
        for (ULONG Other = Index; Other < LostCount; Other++)
        {
            if (Other == Index || (Lost[Index].Parent && Lost[Other].Parent == Lost[Index].Parent))
                Members++;
        }

        if (Members > 1)
        {
            PFileRecord Refreshed;

            FormatDecimal(GroupName + 3, Groups++, 4);
            if (!NT_SUCCESS(V->MFT->GetFileRecord(Found->RecordNumber, &Refreshed)))
                continue;
            if (!NT_SUCCESS(CreateLostDirectory(V, Refreshed, GroupName, 0, 0x80, &Target)))
            {
                delete Refreshed;
                continue;
            }
            delete Refreshed;
        }

        for (ULONG Other = Index; Other < LostCount; Other++)
        {
            PFileRecord File, Parent;
            PWCHAR NewName = NULL;
            NTSTATUS Status;

            if (Other != Index && (!Lost[Index].Parent || Lost[Other].Parent != Lost[Index].Parent))
                continue;
            if (!Lost[Index].Parent)
            {
                BOOLEAN IsDirectory = TestBit(DirectoryMap, Lost[Index].Number) != 0;
                ULONG Ordinal = Nameless[IsDirectory]++;

                /* As Windows' chkdsk names them */
                RtlCopyMemory(NameBuffer, IsDirectory ? L"00000000_dir.chk" : L"00000000file.chk", 17 * sizeof(WCHAR));
                for (ULONG Digit = 0; Digit < 8; Digit++)
                    NameBuffer[Digit] = Hex[(Ordinal >> (Digit * 4)) & 15];
                NewName = NameBuffer;
            }
            else if (Members == 1)
            {
                for (ULONG Digit = 0; Digit < 8; Digit++)
                    NameBuffer[Digit] = Hex[(Singles >> (Digit * 4)) & 15];
                NameBuffer[8] = L'-';
                RtlCopyMemory(NameBuffer + 9, Lost[Other].Name,
                              min((ULONG)Lost[Other].NameLength, (ULONG)NTFS_MAX_FILE_NAME_LENGTH - 9) * sizeof(WCHAR));
                NameBuffer[9 + min((ULONG)Lost[Other].NameLength, (ULONG)NTFS_MAX_FILE_NAME_LENGTH - 9)] = 0;
                NewName = NameBuffer;
                Singles++;
            }

            if (!NT_SUCCESS(V->MFT->GetFileRecord((ULONG)Lost[Other].Number, &File)))
                continue;
            if (!NT_SUCCESS(V->MFT->GetFileRecord(Target ? Target->RecordNumber
                                                         : Found->RecordNumber,
                                                  &Parent)))
            {
                delete File;
                continue;
            }
            Status = V->MFT->ReconnectFile(File, Lost[Other].Parent, Parent, NewName);
            delete Parent;
            delete File;
            if (NT_SUCCESS(Status))
            {
                Out->Errors--;
                Out->RecoveredFiles++;
                if (StaleSizeMap)
                    SetBit(StaleSizeMap, Lost[Other].Number);
                Event(NtfsCheckFileRecovered, Lost[Other].Number,
                      Target ? Target->RecordNumber : Found->RecordNumber);
            }
        }
        delete Target;
    }

    delete Found;
    V->FlushVolume();
}

NTSTATUS
VolumeCheck::RepairRange(_In_ BOOLEAN Claim, _In_ ULONGLONG Lcn, _In_ ULONGLONG Count, _In_ BOOLEAN Account)
{
    DataRun Run;
    NTSTATUS Status;

    Run.NextRun = NULL;
    Run.LCN = Lcn;
    Run.Length = Count;
    Run.IsSparse = FALSE;
    Status = Claim ? V->ClaimClusters(&Run) : V->ReleaseClusters(&Run);
    if (NT_SUCCESS(Status) && Account)
    {
        if (Claim)
        {
            Out->ClaimedClusters += Count;
            Event(NtfsCheckUsedClustersClaimed, Lcn, Count);
        }
        else
        {
            Out->FreedClusters += Count;
            Event(NtfsCheckLostClustersFreed, Lcn, Count);
        }
    }
    return Status;
}

BOOLEAN
VolumeCheck::AddRange(_Inout_ RangeList* List, _In_ ULONGLONG Lcn)
{
    if (List->Count && List->Ranges[List->Count - 1].Lcn + List->Ranges[List->Count - 1].Length == Lcn)
    {
        List->Ranges[List->Count - 1].Length++;
        return TRUE;
    }
    if (List->Count == List->Capacity)
    {
        ULONG Capacity = List->Capacity ? List->Capacity * 2 : 64;
        ClusterRange* Grown = new(PagedPool, TAG_NTFS) ClusterRange[Capacity];

        if (!Grown)
            return FALSE;
        if (List->Ranges)
            RtlCopyMemory(Grown, List->Ranges, List->Count * sizeof(ClusterRange));
        delete[] List->Ranges;
        List->Ranges = Grown;
        List->Capacity = Capacity;
    }
    List->Ranges[List->Count].Lcn = Lcn;
    List->Ranges[List->Count].Length = 1;
    List->Count++;
    return TRUE;
}

NTSTATUS
VolumeCheck::CheckBitmap(_In_ BOOLEAN Repair)
{
    PUCHAR Chunk;
    ULONGLONG Lcn = 0;
    RangeList Lost = {}, Missing = {};
    NTSTATUS Status = STATUS_SUCCESS;

    Chunk = new(PagedPool, TAG_NTFS) UCHAR[CHECK_BITMAP_CHUNK];
    if (!Chunk)
        return STATUS_INSUFFICIENT_RESOURCES;

    while (NT_SUCCESS(Status) && Lcn < ClusterCount)
    {
        ULONGLONG Returned, Size;
        ULONG Length = CHECK_BITMAP_CHUNK;

        Status = V->ReadBitmap(Lcn, &Returned, &Size, Chunk, &Length);
        if (!NT_SUCCESS(Status) && Status != STATUS_BUFFER_OVERFLOW)
            break;
        Status = STATUS_SUCCESS;
        if (Returned != Lcn || Length == 0)
        {
            Status = STATUS_FILE_CORRUPT_ERROR;
            break;
        }

        for (ULONG Bit = 0; Bit < Length * 8 && Lcn < ClusterCount && NT_SUCCESS(Status); Bit++, Lcn++)
        {
            BOOLEAN Marked = TestBit(Chunk, Bit);
            BOOLEAN Used = TestBit(UsedMap, Lcn);

            if (Marked != Used && !AddRange(Used ? &Missing : &Lost, Lcn))
                Status = STATUS_INSUFFICIENT_RESOURCES;
            if (Marked && !Used)
                Out->LostClusters++;
        }
    }
    delete[] Chunk;

    if (NT_SUCCESS(Status))
    {
        /*
         * Claiming only ever sets bits: at worst it keeps space a damaged
         * record named, while a clear bit under live data lets the allocator
         * hand that data's clusters to another file. So the claim does not
         * wait for the structural findings. Freeing is safe only when every
         * run list was parsed, so it still does.
         */
        BOOLEAN Claim = Repair && !V->IsReadOnly;
        BOOLEAN Free = Claim && StructuralErrors == 0 && !NextPassNeeded;

        /* Lost ranges wait for the structural findings; say so rather than skip them silently. */
        if (Claim && StructuralErrors != 0 && Lost.Count)
            Event(NtfsCheckBitmapRepairDeferred, StructuralErrors, Lost.Count);

        for (ULONG Index = 0; Index < Missing.Count; Index++)
            Event(NtfsCheckUsedClustersFree, Missing.Ranges[Index].Lcn, Missing.Ranges[Index].Length);
        if (Out->LostClusters)
            Event(NtfsCheckLostClusters, Out->LostClusters, Lost.Count);

        /*
         * Each range is repaired on its own: a range that fails is reported
         * with its status and the rest still run, so one bad range cannot
         * silently stop the repair (and everything that runs after it).
         */
        ULONG MissingFixed = 0;
        BOOLEAN LostFixed = TRUE;

        for (ULONG Index = 0; Claim && Index < Missing.Count; Index++)
        {
            if (RepairRangeOrReport(TRUE, Missing.Ranges[Index].Lcn, Missing.Ranges[Index].Length))
                MissingFixed++;
        }
        if (Claim)
            Out->Errors -= MissingFixed;
        for (ULONG Index = 0; Free && Index < Lost.Count; Index++)
        {
            if (!RepairRangeOrReport(FALSE, Lost.Ranges[Index].Lcn, Lost.Ranges[Index].Length))
                LostFixed = FALSE;
        }
        if (Free && LostFixed && Out->LostClusters)
            Out->Errors--;
    }

    delete[] Lost.Ranges;
    delete[] Missing.Ranges;
    return Status;
}

/*
 * Repairs one range. If the volume bitmap refuses the whole range (for
 * example because part of it is already in the wanted state, which
 * SetClusterRunBits treats as corruption), the failure is reported and a
 * range of reasonable size is retried one cluster at a time, so every
 * cluster that can be fixed is. TRUE when the whole range was fixed.
 */
BOOLEAN
VolumeCheck::RepairRangeOrReport(_In_ BOOLEAN Claim, _In_ ULONGLONG Lcn, _In_ ULONGLONG Count)
{
    NTSTATUS Status = RepairRange(Claim, Lcn, Count, TRUE);
    ULONGLONG Done = 0;

    if (NT_SUCCESS(Status))
        return TRUE;

    Event(NtfsCheckClusterRangeNotRepaired, Lcn,
          ((ULONGLONG)(ULONG)Status << 32) | (ULONG)min(Count, (ULONGLONG)MAXULONG));
    if (Count > 1 && Count <= CHECK_RETRY_CLUSTERS)
    {
        for (ULONGLONG Cluster = Lcn; Cluster < Lcn + Count; Cluster++)
        {
            if (NT_SUCCESS(RepairRange(Claim, Cluster, 1, FALSE)))
                Done++;
        }
        if (Done)
        {
            if (Claim)
                Out->ClaimedClusters += Done;
            else
                Out->FreedClusters += Done;
            Event(Claim ? NtfsCheckUsedClustersClaimed : NtfsCheckLostClustersFreed, Lcn, Done);
        }
    }
    return FALSE;
}

BOOLEAN
VolumeCheck::RecordHasName(_In_ ULONGLONG Ordinal, _In_ const FileNameEx* Key, _In_ ULONG KeyLength)
{
    PUCHAR Record = new(PagedPool, TAG_NTFS) UCHAR[RecordSize];
    PFileRecordHeader Header = reinterpret_cast<PFileRecordHeader>(Record);
    ULONGLONG DiskOffset;
    ULONG Offset, NameBytes = FIELD_OFFSET(FileNameEx, Name) + Key->NameLength * sizeof(WCHAR);
    BOOLEAN Found = FALSE;

    if (!Record)
        return FALSE;
    if (NameBytes > KeyLength ||
        !NT_SUCCESS(V->MFT->GetFileRecordDiskOffset(Ordinal, &DiskOffset)) ||
        !NT_SUCCESS(V->ReadVolume(DiskOffset, RecordSize, Record)) ||
        RtlCompareMemory(Header->Header.TypeID, "FILE", 4) != 4 ||
        !NT_SUCCESS(NtfsApplyFixup(&Header->Header, RecordSize, V->BytesPerSector)) ||
        Header->ActualSize > RecordSize)
    {
        delete[] Record;
        return FALSE;
    }

    for (Offset = Header->AttributeOffset; !Found && Offset + FIELD_OFFSET(Attribute, Resident) + 8 <= Header->ActualSize;)
    {
        PAttribute Attr = reinterpret_cast<PAttribute>(Record + Offset);

        if (Attr->AttributeType == TypeAttributeEndMarker || Attr->Length == 0 ||
            Attr->Length > Header->ActualSize - Offset)
        {
            break;
        }
        if (Attr->AttributeType == TypeFileName && !Attr->IsNonResident &&
            Attr->Resident.DataLength >= NameBytes &&
            (ULONG)Attr->Resident.DataOffset + NameBytes <= Attr->Length)
        {
            const FileNameEx* Name =
                reinterpret_cast<const FileNameEx*>(reinterpret_cast<PUCHAR>(Attr) + Attr->Resident.DataOffset);

            Found = Name->ParentFileReference == Key->ParentFileReference &&
                    Name->NameLength == Key->NameLength &&
                    Name->NameType == Key->NameType &&
                    RtlCompareMemory(Name->Name, Key->Name, Key->NameLength * sizeof(WCHAR)) ==
                        Key->NameLength * sizeof(WCHAR);
        }
        Offset += Attr->Length;
    }

    delete[] Record;
    return Found;
}

NTSTATUS
VolumeCheck::WriteStreamRange(_In_ PDataRun Runs, _In_ ULONGLONG Offset, _In_ ULONG Length, _In_ PUCHAR Data)
{
    ULONGLONG RunStart = 0;
    NTSTATUS Status;

    for (PDataRun Run = Runs; Run && Length; Run = Run->NextRun)
    {
        ULONGLONG RunBytes = Run->Length * ClusterSize;

        if (Offset < RunStart + RunBytes)
        {
            ULONGLONG Within = Offset - RunStart;
            ULONG Chunk = (ULONG)min((ULONGLONG)Length, RunBytes - Within);

            if (Run->IsSparse)
                return STATUS_FILE_CORRUPT_ERROR;
            Status = V->WriteVolume(Run->LCN * ClusterSize + Within, Chunk, Data);
            if (!NT_SUCCESS(Status))
                return Status;
            Offset += Chunk;
            Data += Chunk;
            Length -= Chunk;
        }
        RunStart += RunBytes;
    }
    return Length ? STATUS_FILE_CORRUPT_ERROR : STATUS_SUCCESS;
}

ULONG
VolumeCheck::CheckIndexEntries(_In_ ULONGLONG Directory,
                               _In_ PIndexNodeHeader Node,
                               _In_ ULONG Available,
                               _In_ ULONGLONG Vcn,
                               _In_ BOOLEAN AllowFix,
                               _In_ BOOLEAN AllowCut)
{
    PUCHAR Base = reinterpret_cast<PUCHAR>(Node);
    ULONG Offset = Node->IndexOffset;
    ULONG End = Node->TotalIndexSize;
    ULONG Fixed = 0;
    BOOLEAN Dangles;

    if (End > Available || Offset >= End || (Offset & 7) != 0)
    {
        Event(NtfsCheckIndexCorrupt, Directory, Vcn);
        return 0;
    }

    while (Offset + FIELD_OFFSET(IndexEntry, IndexStream) <= End)
    {
        PIndexEntry Entry = reinterpret_cast<PIndexEntry>(Base + Offset);
        const FileNameEx* Key = reinterpret_cast<const FileNameEx*>(Entry->IndexStream);
        ULONGLONG Target, Ordinal;

        if (Entry->EntryLength < FIELD_OFFSET(IndexEntry, IndexStream) || (Entry->EntryLength & 7) != 0 ||
            Entry->EntryLength > End - Offset ||
            Entry->StreamLength > Entry->EntryLength - FIELD_OFFSET(IndexEntry, IndexStream))
        {
            Event(NtfsCheckIndexCorrupt, Directory, Vcn);
            return Fixed;
        }
        if (Entry->Flags & INDEX_ENTRY_END)
            return Fixed;
        if (Entry->StreamLength < FIELD_OFFSET(FileNameEx, Name) ||
            Entry->StreamLength < FIELD_OFFSET(FileNameEx, Name) + Key->NameLength * sizeof(WCHAR))
        {
            Event(NtfsCheckIndexCorrupt, Directory, Vcn);
            return Fixed;
        }

        Out->IndexEntries++;
        Dangles = FALSE;
        Target = Entry->Data.Directory.IndexedFile;
        Ordinal = Target & 0x0000FFFFFFFFFFFFULL;
        if (Ordinal < RecordCount && TestBit(InUseMap, Ordinal) &&
            Sequence[Ordinal] == (USHORT)(Target >> 48) &&
            (Key->ParentFileReference & 0x0000FFFFFFFFFFFFULL) == Directory)
        {
            NameMatch Match = ConsumeNameKey(Ordinal, HashName(Key));
            BOOLEAN Counted = Match != NameAbsent;

            if (!Counted)
                Match = MatchLostName(Ordinal, Key, FIELD_OFFSET(FileNameEx, Name) + Key->NameLength * sizeof(WCHAR));
            if (Match == NameRepeated)
            {
                /* This name is counted already: a second copy, which a cut
                 * can leave in a node and an ancestor. */
                Event(NtfsCheckIndexDuplicateEntry, Directory, Target);
                if (RepairIndexes)
                    RememberDangling(Directory, Target, Key);
            }
            else if (Counted)
            {
                Names[Ordinal].Found++;
                Names[Ordinal].FoundHash += HashName(Key);
            }
            else
            {
                Event(NtfsCheckIndexNameMissing, Directory, Target);
                Dangles = Match == NameAbsent;
            }
        }
        else if (Ordinal < RecordCount && TestBit(InUseMap, Ordinal) &&
                 (Key->ParentFileReference & 0x0000FFFFFFFFFFFFULL) == Directory &&
                 RecordHasName(Ordinal, Key, Entry->StreamLength))
        {
            Names[Ordinal].Found++;
            Names[Ordinal].FoundHash += HashName(Key);
            Event(NtfsCheckIndexStaleEntry, Directory, Target);
            if (AllowFix && RepairIndexes)
            {
                Entry->Data.Directory.IndexedFile = Ordinal | ((ULONGLONG)Sequence[Ordinal] << 48);
                Fixed++;
            }
        }
        else if (IsLiveBeyondMft(Ordinal))
        {
            /* The file exists but lies past the $MFT data; keep its name. */
            Event(NtfsCheckIndexBadEntry, Directory, Target);
        }
        else
        {
            Event(NtfsCheckIndexBadEntry, Directory, Target);
            Dangles = TRUE;
        }

        /*
         * A dangling leaf entry in an index block is cut where it stands:
         * the block is written back by the caller. That needs no lookup by
         * name, which a damaged or duplicate-name index can defeat. Entries
         * in the root and in internal nodes (they carry a child pointer)
         * go through RemoveDangling and the B+ tree code instead.
         */
        if (Dangles && RepairIndexes)
        {
            ULONG Length = Entry->EntryLength;

            if (RememberDangling(Directory, Target, Key) &&
                AllowCut && !(Entry->Flags & INDEX_ENTRY_NODE))
            {
                Dangling[DanglingCount - 1].Pending = TRUE;
                RtlMoveMemory(Base + Offset, Base + Offset + Length, End - Offset - Length);
                RtlZeroMemory(Base + End - Length, Length);
                End -= Length;
                Node->TotalIndexSize = End;
                PendingCuts++;
                continue;
            }
        }
        Offset += Entry->EntryLength;
    }

    Event(NtfsCheckIndexCorrupt, Directory, Vcn);
    return Fixed;
}

BOOLEAN
VolumeCheck::RememberDangling(_In_ ULONGLONG Directory, _In_ ULONGLONG Target, _In_ const FileNameEx* Key)
{
    if (DanglingCount == DanglingCapacity)
    {
        ULONG Capacity = DanglingCapacity ? DanglingCapacity * 2 : 16;
        DanglingEntry* Grown = new(PagedPool, TAG_NTFS) DanglingEntry[Capacity];

        if (!Grown)
        {
            DanglingFailures++;
            return FALSE;
        }
        if (Dangling)
            RtlCopyMemory(Grown, Dangling, DanglingCount * sizeof(DanglingEntry));
        delete[] Dangling;
        Dangling = Grown;
        DanglingCapacity = Capacity;
    }

    Dangling[DanglingCount].Directory = Directory;
    Dangling[DanglingCount].Target = Target;
    Dangling[DanglingCount].NameLength = Key->NameLength;
    Dangling[DanglingCount].Pending = FALSE;
    Dangling[DanglingCount].Removed = FALSE;
    RtlCopyMemory(Dangling[DanglingCount].Name, Key->Name, Key->NameLength * sizeof(WCHAR));
    DanglingCount++;
    return TRUE;
}

/*
 * Called once the index block holding the entries cut by CheckIndexEntries
 * was written (or failed to be). A failed write leaves them on disk, so
 * RemoveDangling tries them again by name.
 */
void
VolumeCheck::SettlePendingCuts(_In_ BOOLEAN Written)
{
    for (ULONG Index = DanglingCount; PendingCuts && Index-- > 0;)
    {
        DanglingEntry* Entry = &Dangling[Index];

        if (!Entry->Pending)
            continue;
        Entry->Pending = FALSE;
        PendingCuts--;
        if (!Written)
            continue;
        Entry->Removed = TRUE;
        Out->Errors--;
        Out->RemovedIndexEntries++;
        Event(NtfsCheckIndexEntryRemoved, Entry->Directory, Entry->Target);
    }
    PendingCuts = 0;
}

void
VolumeCheck::RemoveDangling()
{
    ULONG Attempted = 0;

    for (ULONG Index = 0; Index < DanglingCount; Index++)
    {
        DanglingEntry* Entry = &Dangling[Index];
        UNICODE_STRING Name;
        PFileRecord File;
        NTSTATUS Status;

        if (Entry->Removed)
            continue;
        Attempted++;
        Status = LoadLiveRecord(Entry->Directory, &File);
        if (!NT_SUCCESS(Status))
        {
            DanglingFailures++;
            Event(NtfsCheckIndexEntryNotRemoved, Entry->Directory, Entry->Target);
            continue;
        }

        Name.Buffer = Entry->Name;
        Name.Length = Name.MaximumLength = (USHORT)(Entry->NameLength * sizeof(WCHAR));
        {
            Directory Index(V);

            Status = Index.RemoveFileFromDirectory(File, Entry->Target, &Name);
        }
        delete File;

        if (NT_SUCCESS(Status))
        {
            Entry->Removed = TRUE;
            Out->Errors--;
            Out->RemovedIndexEntries++;
            Event(NtfsCheckIndexEntryRemoved, Entry->Directory, Entry->Target);
        }
        else
        {
            DanglingFailures++;
            Event(NtfsCheckIndexEntryNotRemoved, Entry->Directory, Entry->Target);
        }
    }
    if (Attempted)
        V->FlushVolume();
}

BOOLEAN
VolumeCheck::KeyName(_In_ PIndexEntry Entry, _Out_ PUNICODE_STRING Name)
{
    const FileNameEx* Key = reinterpret_cast<const FileNameEx*>(Entry->IndexStream);

    if (Entry->StreamLength < FIELD_OFFSET(FileNameEx, Name) ||
        Entry->StreamLength > Entry->EntryLength - FIELD_OFFSET(IndexEntry, IndexStream) ||
        Entry->StreamLength < FIELD_OFFSET(FileNameEx, Name) + Key->NameLength * sizeof(WCHAR))
    {
        return FALSE;
    }
    Name->Buffer = const_cast<PWSTR>(Key->Name);
    Name->Length = Name->MaximumLength = (USHORT)(Key->NameLength * sizeof(WCHAR));
    return TRUE;
}

BOOLEAN
VolumeCheck::KeyInRange(_In_ IndexWalk* Walk, _In_ PUNICODE_STRING Name, _In_opt_ PIndexEntry Low, _In_opt_ PIndexEntry High)
{
    UNICODE_STRING Bound;
    LONG Result;

    /* Bounds are inclusive: a cut can leave the same key in a node and in
     * one of its ancestors for a while, and that is not a broken tree. */
    if (Low && KeyName(Low, &Bound) &&
        NT_SUCCESS(V->CollateFileNames(Name, &Bound, Walk->CaseSensitive, &Result)) && Result < 0)
    {
        return FALSE;
    }
    if (High && KeyName(High, &Bound) &&
        NT_SUCCESS(V->CollateFileNames(Name, &Bound, Walk->CaseSensitive, &Result)) && Result > 0)
    {
        return FALSE;
    }
    return TRUE;
}

BOOLEAN
VolumeCheck::KeyCompare(_In_ IndexWalk* Walk, _In_ PUNICODE_STRING Name, _In_opt_ PIndexEntry Bound, _Out_ LONG* Result)
{
    UNICODE_STRING BoundName;

    return Bound && KeyName(Bound, &BoundName) &&
           NT_SUCCESS(V->CollateFileNames(Name, &BoundName, Walk->CaseSensitive, Result));
}

BOOLEAN
VolumeCheck::KeyAbove(_In_ IndexWalk* Walk, _In_ PUNICODE_STRING Name, _In_opt_ PIndexEntry High)
{
    LONG Result;

    return KeyCompare(Walk, Name, High, &Result) && Result > 0;
}

/* A tail that starts at the first entry leaves nothing in range: the split
 * took the first entry as its median and the left node was not rewritten.
 * Such a tail is only a candidate, and only if the node's keys are above
 * Low like any key of its range; VerifyWholeCuts then asks that every one
 * of them is held elsewhere. */
ULONG
VolumeCheck::AcceptTail(_In_ IndexWalk* Walk, _In_ PIndexNodeHeader Node, _In_opt_ PIndexEntry Low, _In_ ULONG Start)
{
    PIndexEntry First = reinterpret_cast<PIndexEntry>(reinterpret_cast<PUCHAR>(Node) + Node->IndexOffset);
    UNICODE_STRING Name;
    LONG Result;

    if (Start > Node->IndexOffset)
        return Start;
    /* The first entry was validated by the caller. */
    if (!Low)
        return Start;
    return KeyName(First, &Name) && KeyCompare(Walk, &Name, Low, &Result) && Result > 0 ? Start : 0;
}

/* Finds where a node that a split cut short starts holding its right
 * sibling's entries: the first key above High, or the copy of High just
 * before it (the separator the split moved up). A copy of High that is the
 * last entry is the separator too, when the split took the last entry as
 * its median. 0 if there is none. When the tail is the whole node, the
 * result is the first entry's offset. */
ULONG
VolumeCheck::FindSplitTail(_In_ IndexWalk* Walk,
                           _In_ PIndexNodeHeader Node,
                           _In_opt_ PIndexEntry Low,
                           _In_opt_ PIndexEntry High)
{
    PUCHAR Base = reinterpret_cast<PUCHAR>(Node);
    ULONG Offset = Node->IndexOffset;
    ULONG End = Node->TotalIndexSize;
    ULONG PreviousOffset = 0;
    BOOLEAN PreviousEqual = FALSE;

    if (!High)
        return 0;
    while (Offset + FIELD_OFFSET(IndexEntry, IndexStream) <= End)
    {
        PIndexEntry Entry = reinterpret_cast<PIndexEntry>(Base + Offset);
        UNICODE_STRING Name;
        LONG Result;

        if (Entry->EntryLength < FIELD_OFFSET(IndexEntry, IndexStream) || (Entry->EntryLength & 7) != 0 ||
            Entry->EntryLength > End - Offset)
        {
            return 0;
        }
        if (Entry->Flags & INDEX_ENTRY_END)
            return PreviousEqual ? AcceptTail(Walk, Node, Low, PreviousOffset) : 0;
        if (!KeyName(Entry, &Name) || !KeyCompare(Walk, &Name, High, &Result))
            return 0;
        if (Result > 0)
        {
            ULONG Start = PreviousEqual ? PreviousOffset : Offset;

            return AcceptTail(Walk, Node, Low, Start);
        }
        PreviousOffset = Offset;
        PreviousEqual = Result == 0;
        Offset += Entry->EntryLength;
    }
    return 0;
}

void
VolumeCheck::LinkChild(_Inout_ IndexWalk* Walk, _In_ ULONGLONG Vcn, _In_opt_ PIndexEntry Low, _In_opt_ PIndexEntry High)
{
    ULONGLONG Bytes = Vcn * Walk->VcnSize;
    ULONG Block;

    if (Vcn > MAXULONG || (Bytes % Walk->BlockSize) != 0 || Bytes / Walk->BlockSize >= Walk->Blocks)
    {
        /* The node lies outside the allocation. */
        Walk->Unwalkable = TRUE;
        Walk->Problems++;
        Event(NtfsCheckIndexCorrupt, Walk->Directory, Vcn);
        return;
    }
    Block = (ULONG)(Bytes / Walk->BlockSize);
    if (TestBit(Walk->Linked, Block))
    {
        /* Linked twice. */
        Walk->Unwalkable = TRUE;
        Walk->Problems++;
        Event(NtfsCheckIndexCorrupt, Walk->Directory, Vcn);
        return;
    }
    SetBit(Walk->Linked, Block);
    if (TestBit(Walk->Valid, Block))
    {
        Walk->Stack[Walk->Depth].Block = Block;
        Walk->Stack[Walk->Depth].Low = Low;
        Walk->Stack[Walk->Depth].High = High;
        Walk->Depth++;
        return;
    }
    /* A linked block that is free, or in use but not a valid INDX block
     * (that one was reported already). */
    Walk->Unwalkable = TRUE;
    if (!(Block < Walk->BitmapBits && TestBit(Walk->Bitmap, Block)))
    {
        Walk->Problems++;
        Event(NtfsCheckIndexCorrupt, Walk->Directory, Vcn);
    }
}

void
VolumeCheck::WalkIndexNode(_Inout_ IndexWalk* Walk,
                           _In_ PIndexNodeHeader Node,
                           _In_ ULONG Available,
                           _In_ ULONG NodeBlock,
                           _In_ ULONGLONG NodeVcn,
                           _In_opt_ PIndexEntry Low,
                           _In_opt_ PIndexEntry High)
{
    PUCHAR Base = reinterpret_cast<PUCHAR>(Node);
    ULONG Offset = Node->IndexOffset;
    ULONG End = Node->TotalIndexSize;
    PIndexEntry Previous = Low;
    ULONG TrimFrom = 0;
    BOOLEAN Branch = FALSE;

    if (End > Available || Offset >= End || (Offset & 7) != 0)
    {
        Walk->Unwalkable = TRUE;
        return;
    }
    if (NodeBlock != MAXULONG)
        TrimFrom = FindSplitTail(Walk, Node, Low, High);

    while (Offset + FIELD_OFFSET(IndexEntry, IndexStream) <= End)
    {
        PIndexEntry Entry = reinterpret_cast<PIndexEntry>(Base + Offset);
        UNICODE_STRING Name;

        if (Entry->EntryLength < FIELD_OFFSET(IndexEntry, IndexStream) || (Entry->EntryLength & 7) != 0 ||
            Entry->EntryLength > End - Offset)
        {
            Walk->Unwalkable = TRUE;
            return;
        }
        if (TrimFrom && Offset == TrimFrom)
        {
            /* A split whose parent and right node landed before the rewritten
             * left node: from here on this node holds the right node's
             * entries. Cut them; an internal node keeps the child of the
             * first cut entry as its END child, as the rewrite would. */
            BOOLEAN Internal = (Entry->Flags & INDEX_ENTRY_NODE) != 0;
            ULONG Tail = Offset;

            while (Tail + FIELD_OFFSET(IndexEntry, IndexStream) <= End)
            {
                PIndexEntry Cut = reinterpret_cast<PIndexEntry>(Base + Tail);

                if (Cut->EntryLength < FIELD_OFFSET(IndexEntry, IndexStream) || (Cut->EntryLength & 7) != 0 ||
                    Cut->EntryLength > End - Tail || ((Cut->Flags & INDEX_ENTRY_NODE) != 0) != Internal ||
                    (Internal && Cut->EntryLength < FIELD_OFFSET(IndexEntry, IndexStream) + sizeof(ULONGLONG)) ||
                    (Tail != Offset && !(Cut->Flags & INDEX_ENTRY_END) &&
                     !(KeyName(Cut, &Name) && KeyAbove(Walk, &Name, High))))
                {
                    break;
                }
                if (Cut->Flags & INDEX_ENTRY_END)
                {
                    Tail = 0;
                    break;
                }
                Tail += Cut->EntryLength;
            }
            if (Tail != 0 || (TrimFrom != Node->IndexOffset && Internal != Branch))
            {
                Walk->Unwalkable = TRUE;
                Walk->Problems++;
                Event(NtfsCheckIndexCorrupt, Walk->Directory, NodeVcn);
                return;
            }
            Walk->Trim[NodeBlock] = TrimFrom;
            Walk->TrimChild[NodeBlock] = Internal ? *GetSubnodeVCN(Entry) : ~0ULL;
            if (Internal)
                LinkChild(Walk, *GetSubnodeVCN(Entry), Previous, High);
            return;
        }
        if (!(Entry->Flags & INDEX_ENTRY_END))
        {
            if (!KeyName(Entry, &Name))
            {
                Walk->Unwalkable = TRUE;
                return;
            }
            if (!KeyInRange(Walk, &Name, Low, High))
            {
                /* The parent links a node of another key range, for example
                 * one whose slot was freed and reused. */
                Walk->Unwalkable = TRUE;
                Walk->Problems++;
                Event(NtfsCheckIndexCorrupt, Walk->Directory, NodeVcn);
                return;
            }
        }
        if (Entry->Flags & INDEX_ENTRY_NODE)
        {
            Branch = TRUE;
            if (Entry->EntryLength < FIELD_OFFSET(IndexEntry, IndexStream) + sizeof(ULONGLONG))
            {
                Walk->Unwalkable = TRUE;
                return;
            }
            LinkChild(Walk, *GetSubnodeVCN(Entry), Previous, (Entry->Flags & INDEX_ENTRY_END) ? High : Entry);
        }
        if (Entry->Flags & INDEX_ENTRY_END)
            return;
        Previous = Entry;
        Offset += Entry->EntryLength;
    }
    Walk->Unwalkable = TRUE;
}

/* Whether a lookup of the name from the root finds it, in the tree as the
 * trims will leave it: a trimmed node is read up to its cut and goes on at
 * the child its END keeps. */
BOOLEAN
VolumeCheck::KeyReachable(_In_ IndexWalk* Walk, _In_ PUNICODE_STRING Name)
{
    PIndexNodeHeader Node = Walk->RootHeader;
    ULONG Block = MAXULONG;

    for (ULONG Level = 0; Node && Level <= Walk->Blocks; Level++)
    {
        PUCHAR Base = reinterpret_cast<PUCHAR>(Node);
        ULONG Offset = Node->IndexOffset;
        ULONG End = Node->TotalIndexSize;
        ULONGLONG Child = ~0ULL;
        ULONGLONG Bytes;

        if (Block != MAXULONG && Walk->Trim[Block])
        {
            End = Walk->Trim[Block];
            Child = Walk->TrimChild[Block];
        }
        while (Offset + FIELD_OFFSET(IndexEntry, IndexStream) <= End)
        {
            PIndexEntry Entry = reinterpret_cast<PIndexEntry>(Base + Offset);
            LONG Result;

            if (Entry->EntryLength < FIELD_OFFSET(IndexEntry, IndexStream) || (Entry->EntryLength & 7) != 0 ||
                Entry->EntryLength > End - Offset)
            {
                return FALSE;
            }
            if (!(Entry->Flags & INDEX_ENTRY_END))
            {
                if (!KeyCompare(Walk, Name, Entry, &Result))
                    return FALSE;
                if (Result == 0)
                    return TRUE;
            }
            else
            {
                Result = -1;
            }
            if (Result < 0)
            {
                Child = ~0ULL;
                if ((Entry->Flags & INDEX_ENTRY_NODE) &&
                    Entry->EntryLength >= FIELD_OFFSET(IndexEntry, IndexStream) + sizeof(ULONGLONG))
                {
                    Child = *GetSubnodeVCN(Entry);
                }
                break;
            }
            Offset += Entry->EntryLength;
        }
        if (Child == ~0ULL)
            return FALSE;
        Bytes = Child * Walk->VcnSize;
        if (Child > MAXULONG || (Bytes % Walk->BlockSize) != 0 || Bytes / Walk->BlockSize >= Walk->Blocks)
            return FALSE;
        Block = (ULONG)(Bytes / Walk->BlockSize);
        if (!TestBit(Walk->Valid, Block) || !TestBit(Walk->Linked, Block))
            return FALSE;
        Node = &reinterpret_cast<PIndexBuffer>(Walk->Allocation + (ULONGLONG)Block * Walk->BlockSize)->IndexHeader;
    }
    return FALSE;
}

/* A node whose every entry sits above its range is cut whole, as the split
 * that left it would have rewritten it. That is safe only if each name it
 * holds is found by a lookup somewhere else, in the right sibling or the
 * parent; if one is not, the node is not a split cut short and the tree is
 * left unwalkable, to be reset as before. */
void
VolumeCheck::VerifyWholeCuts(_Inout_ IndexWalk* Walk)
{
    if (Walk->Unwalkable || !Walk->Allocation || !Walk->RootHeader)
        return;
    for (ULONG Block = 0; Block < Walk->Blocks; Block++)
    {
        PIndexNodeHeader Node =
            &reinterpret_cast<PIndexBuffer>(Walk->Allocation + (ULONGLONG)Block * Walk->BlockSize)->IndexHeader;
        PUCHAR Base = reinterpret_cast<PUCHAR>(Node);
        ULONG Offset;

        if (!TestBit(Walk->Linked, Block) || !Walk->Trim[Block] || Walk->Trim[Block] != Node->IndexOffset)
            continue;
        for (Offset = Walk->Trim[Block]; Offset + FIELD_OFFSET(IndexEntry, IndexStream) <= Node->TotalIndexSize;)
        {
            PIndexEntry Entry = reinterpret_cast<PIndexEntry>(Base + Offset);
            UNICODE_STRING Name;

            if (Entry->Flags & INDEX_ENTRY_END)
                break;
            if (!KeyName(Entry, &Name) || !KeyReachable(Walk, &Name))
            {
                Walk->Trim[Block] = 0;
                Walk->Unwalkable = TRUE;
                Walk->Problems++;
                Event(NtfsCheckIndexCorrupt,
                      Walk->Directory,
                      (ULONGLONG)Block * Walk->BlockSize / Walk->VcnSize);
                return;
            }
            Offset += Entry->EntryLength;
        }
    }
}

/*
 * A base record the record pass found in use by its own header flag. Its
 * $MFT:$Bitmap bit can still be clear: a record is committed before its bit,
 * so a cut in between leaves exactly that, and the repaired bitmap is only
 * written after the index passes (CommitMftBitmap). Reading such a record
 * through the bitmap failed, so the check reported its index corrupt at
 * VCN 0 without walking it, and every name in it as missing from its
 * parent (Lab04 DOR OFF1, BB4).
 */
NTSTATUS
VolumeCheck::LoadLiveRecord(_In_ ULONGLONG Number, _Out_ PFileRecord* File)
{
    return V->MFT->GetFileRecord((ULONG)Number, File, Number < RecordCount && TestBit(InUseMap, Number));
}

void
VolumeCheck::CheckDirectory(_In_ ULONGLONG Directory)
{
    PFileRecord File;
    PAttribute RootAttr, AllocationAttr, BitmapAttr;
    PIndexRootEx Root;
    PUCHAR Allocation = NULL, Bitmap = NULL;
    ULONG AllocationLength = 0, BitmapLength = 0;
    PDataRun Runs = NULL;
    ULONG Fixed;
    BOOLEAN RootInBase, Written;
    IndexWalk Walk;
    NTSTATUS Status;

    RtlZeroMemory(&Walk, sizeof(Walk));
    Walk.Directory = Directory;
    Out->Directories++;
    Status = LoadLiveRecord(Directory, &File);
    if (!NT_SUCCESS(Status))
    {
        Event(NtfsCheckIndexCorrupt, Directory, 0);
        return;
    }

    RootAttr = File->GetAttribute(TypeIndexRoot, const_cast<PWSTR>(L"$I30"));
    if (!RootAttr || RootAttr->IsNonResident ||
        RootAttr->Resident.DataLength < sizeof(IndexRootEx))
    {
        Event(NtfsCheckIndexCorrupt, Directory, 0);
        delete File;
        return;
    }
    Root = reinterpret_cast<PIndexRootEx>(reinterpret_cast<PUCHAR>(RootAttr) + RootAttr->Resident.DataOffset);
    RootInBase = reinterpret_cast<PUCHAR>(RootAttr) >= File->Data &&
                 reinterpret_cast<PUCHAR>(RootAttr) + RootAttr->Length <= File->Data + RecordSize;

    /* Check every block in use, then walk the tree from the root: only the
     * blocks the walk reaches hold names a lookup can find. */
    AllocationAttr = File->GetAttribute(TypeIndexAllocation, const_cast<PWSTR>(L"$I30"));
    BitmapAttr = File->GetAttribute(TypeBitmap, const_cast<PWSTR>(L"$I30"));
    if (AllocationAttr)
    {
        Walk.BlockSize = Root->BytesPerIndexRec;
        if (!BitmapAttr || Walk.BlockSize < sizeof(IndexBuffer) || (Walk.BlockSize % 512) != 0 ||
            !NT_SUCCESS(File->ReadAttributeAlloc(AllocationAttr, &Allocation, &AllocationLength)) ||
            !NT_SUCCESS(File->ReadAttributeAlloc(BitmapAttr, &Bitmap, &BitmapLength)))
        {
            /* The blocks cannot be read (an attribute list that could not be
             * rebuilt hides their extents): no name in them can be found, so
             * the tree is emptied and refilled like any other. */
            Event(NtfsCheckIndexCorrupt, Directory, 0);
            Walk.Problems++;
            Walk.Unwalkable = TRUE;
        }
        else
        {
            Walk.Blocks = AllocationLength / Walk.BlockSize;
            Walk.VcnSize = Walk.BlockSize >= ClusterSize ? ClusterSize : 512;
            Walk.Bitmap = Bitmap;
            Walk.BitmapBits = (ULONGLONG)BitmapLength * 8;
            Walk.Valid = AllocateMap((ULONGLONG)Walk.Blocks + 1);
            Walk.Linked = AllocateMap((ULONGLONG)Walk.Blocks + 1);
            Walk.Stack = new(PagedPool, TAG_NTFS) WalkFrame[Walk.Blocks + 1];
            Walk.Trim = new(PagedPool, TAG_NTFS) ULONG[Walk.Blocks + 1];
            if (Walk.Trim)
                RtlZeroMemory(Walk.Trim, (Walk.Blocks + 1) * sizeof(ULONG));
            Walk.TrimChild = new(PagedPool, TAG_NTFS) ULONGLONG[Walk.Blocks + 1];
            Walk.CaseSensitive = File->IsCaseSensitiveDirectory();
            Walk.Allocation = Allocation;
            Walk.RootHeader = &Root->Header;
            if (!Walk.Valid || !Walk.Linked || !Walk.Stack || !Walk.Trim || !Walk.TrimChild)
            {
                Event(NtfsCheckIndexCorrupt, Directory, 0);
                delete[] Walk.Valid;
                Walk.Valid = NULL;
            }
        }
    }
    else if (Root->Header.Flags & 1)
    {
        Event(NtfsCheckIndexCorrupt, Directory, 0);
        Walk.Problems++;
        Walk.Unwalkable = TRUE;
    }

    if (Walk.Valid)
    {
        for (ULONG Block = 0; Block < Walk.Blocks && Block < Walk.BitmapBits; Block++)
        {
            PIndexBuffer Buffer = reinterpret_cast<PIndexBuffer>(Allocation + Block * Walk.BlockSize);
            ULONGLONG Vcn = (ULONGLONG)Block * Walk.BlockSize / Walk.VcnSize;

            if (!TestBit(Bitmap, Block))
                continue;
            Walk.InUse++;
            if (RtlCompareMemory(Buffer->RecordHeader.TypeID, "INDX", 4) != 4 ||
                !NT_SUCCESS(NtfsApplyFixup(&Buffer->RecordHeader, Walk.BlockSize, V->BytesPerSector)) ||
                Buffer->VCN != Vcn)
            {
                Walk.Problems++;
                Event(NtfsCheckIndexCorrupt, Directory, Vcn);
                continue;
            }
            SetBit(Walk.Valid, Block);
        }
        /* A bit past the end of the allocation names a block that is not there. */
        for (ULONGLONG Block = Walk.Blocks; Block < Walk.BitmapBits; Block++)
        {
            if (TestBit(Bitmap, Block))
            {
                Walk.Problems++;
                Walk.Unwalkable = TRUE;
                Event(NtfsCheckIndexCorrupt, Directory, Block * Walk.BlockSize / Walk.VcnSize);
                break;
            }
        }

        WalkIndexNode(&Walk,
                      &Root->Header,
                      RootAttr->Resident.DataLength - FIELD_OFFSET(IndexRootEx, Header),
                      MAXULONG,
                      0,
                      NULL,
                      NULL);
        while (Walk.Depth)
        {
            WalkFrame Frame = Walk.Stack[--Walk.Depth];
            PIndexBuffer Buffer = reinterpret_cast<PIndexBuffer>(Allocation + Frame.Block * Walk.BlockSize);

            WalkIndexNode(&Walk,
                          &Buffer->IndexHeader,
                          Walk.BlockSize - FIELD_OFFSET(IndexBuffer, IndexHeader),
                          Frame.Block,
                          (ULONGLONG)Frame.Block * Walk.BlockSize / Walk.VcnSize,
                          Frame.Low,
                          Frame.High);
        }
        VerifyWholeCuts(&Walk);
        /* Windows takes a linked block without entries for damage: rebuild such an index. */
        for (ULONG Block = 0; Block < Walk.Blocks && !Walk.Unwalkable; Block++)
        {
            PIndexNodeHeader Node = &reinterpret_cast<PIndexBuffer>(Allocation + (ULONGLONG)Block * Walk.BlockSize)->IndexHeader;

            if (TestBit(Walk.Linked, Block) &&
                (Walk.Trim[Block] == Node->IndexOffset ||
                 (reinterpret_cast<PIndexEntry>(reinterpret_cast<PUCHAR>(Node) + Node->IndexOffset)->Flags & INDEX_ENTRY_END)))
            {
                Walk.Problems++;
                Walk.Unwalkable = TRUE;
                Event(NtfsCheckIndexCorrupt, Directory, (ULONGLONG)Block * Walk.BlockSize / Walk.VcnSize);
            }
        }
    }

    /* A tree that cannot be walked is emptied; every name in it is then
     * missing and is added back from the files' own $FILE_NAME. */
    if (Walk.Unwalkable && RepairIndexes && RootInBase)
    {
        class Directory Index(V);

        Status = Index.ResetIndex(File, L"$I30");
        if (NT_SUCCESS(Status))
        {
            Out->Errors -= Walk.Problems;
            Out->ResetIndexes++;
            Event(NtfsCheckIndexReset, Directory, Walk.InUse);
            goto Done;
        }
    }

    Fixed = CheckIndexEntries(Directory,
                              &Root->Header,
                              RootAttr->Resident.DataLength - FIELD_OFFSET(IndexRootEx, Header),
                              0,
                              RootInBase,
                              FALSE);
    if (Fixed && NT_SUCCESS(V->MFT->WriteFileRecordToMFT(File)))
    {
        Out->Errors -= Fixed;
        Out->FixedIndexEntries += Fixed;
        Event(NtfsCheckIndexEntryFixed, Directory, Fixed);
    }

    if (Walk.Valid)
    {
        PUCHAR Scratch = NULL;
        ULONG Released = 0;
        BOOLEAN Trimmed;

        if (RepairIndexes)
        {
            Runs = File->FindNonResidentData(AllocationAttr);
            Scratch = new(PagedPool, TAG_NTFS) UCHAR[Walk.BlockSize];
        }

        for (ULONG Block = 0; Block < Walk.Blocks && Block < Walk.BitmapBits; Block++)
        {
            PIndexBuffer Buffer = reinterpret_cast<PIndexBuffer>(Allocation + Block * Walk.BlockSize);
            ULONGLONG Vcn = (ULONGLONG)Block * Walk.BlockSize / Walk.VcnSize;

            if (!TestBit(Bitmap, Block))
                continue;
            if (!TestBit(Walk.Valid, Block))
            {
                /* In use but not a valid block. If nothing links it, it was
                 * never written: its corruption was counted, release it.
                 * A linked one made the tree unwalkable. */
                if (!TestBit(Walk.Linked, Block) && RepairIndexes && !Walk.Unwalkable)
                {
                    Bitmap[Block >> 3] &= (UCHAR)~(1 << (Block & 7));
                    Released++;
                }
                continue;
            }
            if (!TestBit(Walk.Linked, Block))
            {
                /* No lookup reaches it, so its names are not counted; they
                 * are relinked into the tree and the block is released. */
                Event(NtfsCheckIndexBlockUnreferenced, Directory, Vcn);
                if (RepairIndexes && !Walk.Unwalkable)
                {
                    Bitmap[Block >> 3] &= (UCHAR)~(1 << (Block & 7));
                    Released++;
                }
                continue;
            }
            Trimmed = FALSE;
            if (Walk.Trim[Block])
            {
                /* End the node before the entries its right sibling holds;
                 * they are not counted here. An internal node's END keeps
                 * the child of the first entry cut. */
                PIndexEntry Tail = reinterpret_cast<PIndexEntry>(
                    reinterpret_cast<PUCHAR>(&Buffer->IndexHeader) + Walk.Trim[Block]);
                ULONG TailLength = FIELD_OFFSET(IndexEntry, IndexStream);

                if (Walk.TrimChild[Block] != ~0ULL)
                    TailLength += sizeof(ULONGLONG);
                RtlZeroMemory(Tail, TailLength);
                Tail->EntryLength = (UINT16)TailLength;
                Tail->Flags = INDEX_ENTRY_END;
                if (Walk.TrimChild[Block] != ~0ULL)
                {
                    Tail->Flags |= INDEX_ENTRY_NODE;
                    *GetSubnodeVCN(Tail) = Walk.TrimChild[Block];
                }
                Buffer->IndexHeader.TotalIndexSize = Walk.Trim[Block] + TailLength;
                Event(NtfsCheckIndexTailTrimmed, Directory, Vcn);
                Trimmed = TRUE;
            }
            Fixed = CheckIndexEntries(Directory,
                                      &Buffer->IndexHeader,
                                      Walk.BlockSize - FIELD_OFFSET(IndexBuffer, IndexHeader),
                                      Vcn,
                                      Runs && Scratch,
                                      Runs && Scratch);
            if ((!Fixed && !Trimmed && !PendingCuts) || !Runs || !Scratch)
                continue;

            RtlCopyMemory(Scratch, Buffer, Walk.BlockSize);
            Written = NT_SUCCESS(NtfsCommitFixup(reinterpret_cast<PNTFSRecordHeader>(Scratch),
                                                 Walk.BlockSize,
                                                 V->BytesPerSector)) &&
                      NT_SUCCESS(WriteStreamRange(Runs, (ULONGLONG)Block * Walk.BlockSize, Walk.BlockSize, Scratch));
            SettlePendingCuts(Written);
            if (Written && (Fixed || Trimmed))
            {
                Out->Errors -= Fixed + (Trimmed ? 1 : 0);
                Out->FixedIndexEntries += Fixed + (Trimmed ? 1 : 0);
                if (Fixed)
                    Event(NtfsCheckIndexEntryFixed, Directory, Fixed);
            }
        }
        delete[] Scratch;

        if (Released)
        {
            ULONG Length = BitmapLength;
            LARGE_INTEGER Offset = {};

            if (NT_SUCCESS(File->WriteFileData(TypeBitmap, const_cast<PWSTR>(L"$I30"), Bitmap, &Length, &Offset)) &&
                Length == BitmapLength)
            {
                Out->Errors -= Released;
                Out->ReleasedIndexBlocks += Released;
            }
        }
    }

Done:
    if (Runs)
        FreeDataRun(Runs);
    if (RepairIndexes)
        V->FlushVolume();
    delete[] Walk.Valid;
    delete[] Walk.Linked;
    delete[] Walk.Trim;
    delete[] Walk.TrimChild;
    delete[] Walk.Stack;
    delete[] Allocation;
    delete[] Bitmap;
    delete File;
}

NTSTATUS
VolumeCheck::Run(_In_ BOOLEAN Repair)
{
    NtfsVolumeInformation Information;
    NTSTATUS Status;

    RtlZeroMemory(Out, sizeof(*Out));
    Status = V->QueryInformation(&Information);
    if (!NT_SUCCESS(Status))
        return Status;

    ClusterSize = Information.BytesPerCluster;
    RecordSize = Information.BytesPerFileRecordSegment;
    ClusterCount = V->ClustersInVolume;
    if (!ClusterSize || !RecordSize || RecordSize % 512)
        return STATUS_FILE_CORRUPT_ERROR;
    RecordCount = Information.MftValidDataLength / RecordSize;
    if (RecordCount <= CHECK_FIRST_USER_RECORD || RecordCount > MAXULONG)
        return STATUS_FILE_CORRUPT_ERROR;

    AllocatedAtStart = V->AllocatedClusters;
    UsedMap = AllocateMap(ClusterCount);
    DirectoryMap = AllocateMap(RecordCount);
    InUseMap = AllocateMap(RecordCount);
    Sequence = new(PagedPool, TAG_NTFS) USHORT[(ULONG)RecordCount];
    Names = new(PagedPool, TAG_NTFS) NameTally[(ULONG)RecordCount];
    Records = new(PagedPool, TAG_NTFS) UCHAR[CHECK_RECORD_CHUNK * RecordSize];
    ExtensionOwner = new(PagedPool, TAG_NTFS) ULONG[(ULONG)RecordCount];
    AttrListMap = AllocateMap(RecordCount);
    ExtendedMap = AllocateMap(RecordCount);
    if (!UsedMap || !DirectoryMap || !InUseMap || !Sequence || !Names || !Records || !ExtensionOwner || !AttrListMap ||
        !ExtendedMap)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(ExtensionOwner, (ULONG)RecordCount * sizeof(ULONG));
    RtlZeroMemory(Sequence, (ULONG)RecordCount * sizeof(USHORT));
    RtlZeroMemory(Names, (ULONG)RecordCount * sizeof(NameTally));

    Status = LoadMftBitmap();
    if (!NT_SUCCESS(Status))
        return Status;

    RepairRecords = Repair && !V->IsReadOnly;
    if (RepairRecords)
    {
        CrossMap = AllocateMap(ClusterCount);
        MendBuffer = new(PagedPool, TAG_NTFS) UCHAR[RecordSize + (NTFS_MAX_FILE_NAME_LENGTH + 1) * sizeof(WCHAR)];
        StaleSizeMap = AllocateMap(RecordCount);
        if (!CrossMap || !MendBuffer || !StaleSizeMap)
            return STATUS_INSUFFICIENT_RESOURCES;
        MendName = reinterpret_cast<PWSTR>(MendBuffer + RecordSize);
        LoadBitmapSize();
    }
    for (ULONGLONG First = 0; First < RecordCount; First += CHECK_RECORD_CHUNK)
    {
        ULONG Count = (ULONG)min((ULONGLONG)CHECK_RECORD_CHUNK, RecordCount - First);

        Status = ReadRecords(First, Count);
        if (!NT_SUCCESS(Status))
            return Status;
        for (ULONG Index = 0; Index < Count; Index++)
        {
            /* Volumes before NTFS 3.0 are left alone: their mapping pairs were not tested. */
            if (RepairRecords && Information.MajorVersion >= 3)
                MendRecord(First + Index, Records + Index * RecordSize);
            CheckRecord(First + Index, Records + Index * RecordSize);
        }
        Progress(First + Count, 0, 50);
    }

    Status = CheckRecordsBeyondMft();
    if (!NT_SUCCESS(Status))
        return Status;

    if (RepairRecords)
        PlanRecordFrees();

    SortNameKeys();
    if (NameKeyCount)
        NameKeyUsed = AllocateMap(NameKeyCount);
    CheckAttributeLists();

    RepairIndexes = Repair && StructuralErrors == 0 && !V->IsReadOnly;
    if (Repair && !V->IsReadOnly && StructuralErrors != 0)
    {
        ULONGLONG Blocker = ~0ULL;

        /* A corrupt record the record pass will free no longer holds
         * anything back (PlanRecordFrees took its faults out). */
        for (ULONG Index = 0; Index < BlockerCount && Blocker == ~0ULL; Index++)
        {
            BOOLEAN Planned = FALSE;

            for (ULONG Plan = 0; RepairRecords && Plan < CorruptCount; Plan++)
                Planned |= Corrupt[Plan].Number == Blockers[Index];
            if (Blockers[Index] < RecordCount && TestBit(MftBitmap, Blockers[Index]) && !Planned)
                Blocker = Blockers[Index];
        }
        Event(NtfsCheckRepairsBlocked, StructuralErrors, Blocker);
    }
    for (ULONGLONG Number = 0; Number < RecordCount; Number++)
    {
        if (TestBit(DirectoryMap, Number) && TestBit(InUseMap, Number))
            CheckDirectory(Number);
        Progress(Number + 1, 50, 50);
    }
    if (!NT_SUCCESS(LostNameStatus))
        return LostNameStatus;

    for (ULONGLONG Number = 0; Number < RecordCount; Number++)
    {
        if (TestBit(InUseMap, Number) &&
            (Names[Number].Expected != Names[Number].Found ||
             Names[Number].ExpectedHash != Names[Number].FoundHash))
        {
            Event(NtfsCheckNameNotIndexed, Number, Names[Number].Expected - Names[Number].Found);
            if (RepairIndexes && Names[Number].Expected > Names[Number].Found)
                RememberOrphan(Number);
        }
        else if (Number >= CHECK_FIRST_USER_RECORD && TestBit(InUseMap, Number) && !Names[Number].Expected)
        {
            PFileRecord File;
            BOOLEAN Named = Names[Number].Lost || !NT_SUCCESS(LoadLiveRecord(Number, &File));

            /* A record that cannot be read is reported already. */
            if (!Named)
            {
                FileNameEx None = {};

                delete File;
                /* No folder leads to it. */
                Event(NtfsCheckFileWithoutName, Number, 0);
                if (RepairIndexes)
                    RememberLost(Number, &None);
            }
        }
    }

    /*
     * Crash-safe order: index entries first (cut in place above, the rest
     * here), then the corrupt records they named, then the MFT bitmap,
     * then the volume bitmap. A stop at any point leaves at worst records
     * or clusters marked in use that nothing references, never an index
     * entry naming a free record or a record whose clusters are free.
     */
    if (RepairIndexes)
        RemoveDangling();
    if (RepairRecords)
    {
        RepairRecordsPass();
        CommitMftBitmap(RepairIndexes);
    }
    /* The clusters of a lost part are free only in the next pass, so that the new ones are others. */
    for (ULONG Index = 0; RepairIndexes && Stage == 1 && Index < LostPartCount; Index++)
        NextPassNeeded |= LostParts[Index].Kind == LostPartGap && !LostParts[Index].Blocked;
    /* Clusters a repair took in this pass, such as a grown MFT, are not in UsedMap. */
    NextPassNeeded |= V->AllocatedClusters != AllocatedAtStart;
    Status = CheckBitmap(Repair);
    if (NT_SUCCESS(Status))
        Status = CheckSecurityIndexes();
    if (NT_SUCCESS(Status) && RepairIndexes)
    {
        RepairLostParts();
        RestoreLostNames();
        DropTakenNames();
        RelinkOrphans();
        RecoverLostFiles();
        MakeLinkIndexes();
        ClearUsns();
    }
    else if (RepairIndexes && Out->ResetIndexes)
    {
        /* A directory that was emptied gets its names back even when the
         * bitmap check failed; it is never left empty. */
        DropTakenNames();
        RelinkOrphans();
    }
    if (NT_SUCCESS(Status) && RepairRecords && CrossLinkCount && StructuralErrors - WaitingFaults == CrossLinkCount)
        ResolveCrossLinks();
    if (NT_SUCCESS(Status) && RepairIndexes)
        UpdateEntrySizes();
    return Status;
}

}

/*
 * The shape invariants (src/verify) on what the check and its repairs left:
 * a broken one counts as a problem the check could not fix, so the volume is
 * not reported clean and its dirty flag is not cleared. It costs one more MFT
 * pass and one more walk of each index; an index with more than
 * NTFS_CHECK_SHAPE_INDEX_BYTES of allocation is not walked, and the skipped
 * ones are reported. When the verifier cannot run at all, that is reported
 * and the check's own verdict stands.
 */
static void
VerifyCheckedShape(
    _In_ PNtfsVolume DiskVolume,
    _In_opt_ PNtfsCheckCallback Callback,
    _In_opt_ void* Context,
    _Inout_ PNtfsCheckResult Result)
{
    NtfsShapeVolumeStats Stats;
    NtfsShapeFault Fault;
    NTSTATUS Status;

    Status = NtfsVerifyVolumeShapeBounded(DiskVolume, 0, NTFS_CHECK_SHAPE_INDEX_BYTES, Callback, Context, &Stats,
                                          &Fault);
    Result->ShapeFiles = Stats.FilesChecked;
    Result->ShapeSkippedIndexes = Stats.IndexesSkipped;
    if (Stats.IndexesSkipped && Callback)
        Callback(Context, NtfsCheckShapeIndexesSkipped, Stats.IndexesSkipped, NTFS_CHECK_SHAPE_INDEX_BYTES);
    if (Status == STATUS_FILE_CORRUPT_ERROR && Fault.Invariant != NtfsShapeOk)
    {
        if (Callback)
        {
            Callback(Context, NtfsCheckShapeFault,
                     ((UINT64)Fault.Invariant << 48) | (Fault.Record & 0x0000FFFFFFFFFFFFULL), Fault.Detail);
        }
        /* Found and left: the restart rule (Errors < FoundErrors) is unchanged. */
        Result->Errors++;
        Result->FoundErrors++;
    }
    else if (!NT_SUCCESS(Status) && Callback)
    {
        Callback(Context, NtfsCheckShapeNotRun, (ULONG)Status, 0);
    }
}

static NTSTATUS
CheckAndVerify(
    _In_ PNtfsVolume DiskVolume,
    _In_ BOOLEAN Repair,
    _In_opt_ PNtfsCheckCallback Callback,
    _In_opt_ void* Context,
    _Out_ PNtfsCheckResult Result)
{
    NtfsCheckResult Pass;
    BOOLEAN Again;
    NTSTATUS Status;

    if (!DiskVolume || !Result)
        return STATUS_INVALID_PARAMETER;

    {
        VolumeCheck Check(reinterpret_cast<PVolume>(DiskVolume), Callback, Context, Result);

        Status = Check.Run(Repair);
        Again = Check.NextPassNeeded;
    }
    /* Verify whenever anything was repaired, so Errors is always measured on
     * what the repairs left and not just counted down as they were written. */
    if (!NT_SUCCESS(Status) || !Repair ||
        !(Again || Result->RemovedIndexEntries || Result->RelinkedNames || Result->FreedRecords ||
          Result->ResolvedCrossLinks || Result->RecoveredFiles || Result->RepairedAttributeLists ||
          Result->RemovedNames || Result->FixedIndexEntries || Result->ClaimedClusters ||
          Result->FreedClusters || Result->FixedRecordBitmapBits || Result->ResetIndexes ||
          Result->ReleasedIndexBlocks || Result->RepairedAttributes))
    {
        if (NT_SUCCESS(Status))
            VerifyCheckedShape(DiskVolume, Callback, Context, Result);
        return Status;
    }

    {
        VolumeCheck Check(reinterpret_cast<PVolume>(DiskVolume), Callback, Context, &Pass, 2);

        Status = Check.Run(Repair);
    }
    if (NT_SUCCESS(Status))
    {
        Pass.FreedClusters += Result->FreedClusters;
        Pass.ClaimedClusters += Result->ClaimedClusters;
        Pass.FixedIndexEntries += Result->FixedIndexEntries;
        Pass.RemovedIndexEntries += Result->RemovedIndexEntries;
        Pass.RelinkedNames += Result->RelinkedNames;
        Pass.FreedRecords += Result->FreedRecords;
        Pass.ResolvedCrossLinks += Result->ResolvedCrossLinks;
        Pass.RecoveredFiles += Result->RecoveredFiles;
        Pass.RepairedAttributeLists += Result->RepairedAttributeLists;
        Pass.RemovedNames += Result->RemovedNames;
        Pass.FixedRecordBitmapBits += Result->FixedRecordBitmapBits;
        Pass.ResetIndexes += Result->ResetIndexes;
        Pass.ReleasedIndexBlocks += Result->ReleasedIndexBlocks;
        Pass.RepairedAttributes += Result->RepairedAttributes;
        /* The verify pass only sees what the repairs left behind. */
        Pass.FoundErrors = Result->FoundErrors;
        *Result = Pass;
    }
    if (NT_SUCCESS(Status))
        VerifyCheckedShape(DiskVolume, Callback, Context, Result);
    return Status;
}

struct SystemListContext
{
    PVolume DiskVolume;
    PUCHAR Buffer;
    BOOLEAN Torn;
};

static BOOLEAN
IsRecordReadable(_In_ PVolume DiskVolume, _In_ ULONGLONG Number, _Out_ PUCHAR Buffer)
{
    ULONG Size = DiskVolume->MFT->FileRecordSize;
    ULONGLONG Offset;

    RtlZeroMemory(Buffer, Size);
    return NT_SUCCESS(DiskVolume->MFT->GetFileRecordDiskOffset(Number, &Offset)) &&
           NT_SUCCESS(DiskVolume->ReadVolume(Offset, Size, Buffer)) &&
           RtlCompareMemory(Buffer, "FILE", 4) == 4 &&
           NT_SUCCESS(NtfsApplyFixup(reinterpret_cast<PNTFSRecordHeader>(Buffer), Size, DiskVolume->BytesPerSector));
}

static BOOLEAN
FindTornExtension(_In_ void* Context, _In_ const AttributeListEx* Entry)
{
    SystemListContext* List = static_cast<SystemListContext*>(Context);

    if (!IsRecordReadable(List->DiskVolume, Entry->BaseFileRef & 0x0000FFFFFFFFFFFFULL, List->Buffer))
        List->Torn = TRUE;
    return TRUE;
}

BOOLEAN
NtfsSystemRecordsReadable(_In_ PVolume DiskVolume)
{
    const ULONG LastRecord = DiskVolume->NtfsMajorVersion >= 3 ? 11 : 10;    /* $Extend came with NTFS 3.0 */
    PUCHAR Buffer = new(PagedPool, TAG_NTFS) UCHAR[DiskVolume->MFT->FileRecordSize];
    BOOLEAN Readable = Buffer != NULL;

    for (ULONG Number = 0; Readable && Number <= LastRecord; Number++)
    {
        SystemListContext List = { DiskVolume, Buffer, FALSE };
        PFileRecord File = NULL;
        ULONG Dropped, DroppedNames;
        BOOLEAN DroppedData;

        Readable = IsRecordReadable(DiskVolume, Number, Buffer) &&
                   NT_SUCCESS(DiskVolume->MFT->GetFileRecord(Number, &File));
        if (Readable)
        {
            NTSTATUS Status = File->FilterAttributeList(FindTornExtension, &List, FALSE, &Dropped, &DroppedNames, &DroppedData);

            /* No list, or a damaged one, which the check writes again from the records. */
            Readable = !List.Torn && (NT_SUCCESS(Status) || Status == STATUS_NOT_FOUND || Status == STATUS_FILE_CORRUPT_ERROR);
            delete File;
        }
    }
    delete[] Buffer;
    return Readable;
}

/* Other NTFS tools refuse a volume whose $MFTMirr is not a copy of the first records of $MFT. */
static NTSTATUS
RepairMirror(_In_ PVolume Volume, _In_opt_ PNtfsCheckCallback Callback, _In_opt_ void* Context)
{
    const ULONG Records = 4;
    ULONG Size = Volume->MFT->FileRecordSize;
    PUCHAR Buffer = new(PagedPool, TAG_NTFS) UCHAR[3 * Size];
    PUCHAR Copy = Buffer + Size, Raw = Buffer + 2 * Size;
    NTSTATUS Status = Buffer ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
    BOOLEAN Reported = FALSE;

    for (ULONG Number = 0; Number < Records && NT_SUCCESS(Status); Number++)
    {
        PFileRecordHeader Header = reinterpret_cast<PFileRecordHeader>(Buffer);
        PNTFSRecordHeader Mirror = reinterpret_cast<PNTFSRecordHeader>(Copy);
        ULONGLONG Offset, MirrorOffset = Volume->MFT->GetMirrorDiskOffset() + Number * Size;
        BOOLEAN Same;
        ULONG Usa, UsaEnd;

        Status = Volume->MFT->GetFileRecordDiskOffset(Number, &Offset);
        if (NT_SUCCESS(Status))
            Status = Volume->ReadVolume(Offset, Size, Buffer);
        if (NT_SUCCESS(Status))
            Status = Volume->ReadVolume(MirrorOffset, Size, Copy);
        if (!NT_SUCCESS(Status))
            break;
        RtlCopyMemory(Raw, Buffer, Size);
        /* $MFT wins, but only a sound record is copied. */
        if (RtlCompareMemory(Buffer, "FILE", 4) != 4 ||
            !NT_SUCCESS(NtfsApplyFixup(&Header->Header, Size, Volume->BytesPerSector)))
        {
            break;
        }
        Same = RtlCompareMemory(Copy, "FILE", 4) == 4 && NT_SUCCESS(NtfsApplyFixup(Mirror, Size, Volume->BytesPerSector)) &&
               Mirror->UpdateSequenceOffset == Header->Header.UpdateSequenceOffset;
        Usa = Header->Header.UpdateSequenceOffset;
        UsaEnd = Usa + Header->Header.SizeOfUpdateSequence * sizeof(USHORT);
        Same = Same && RtlCompareMemory(Buffer, Copy, Usa) == Usa &&
               RtlCompareMemory(Buffer + UsaEnd, Copy + UsaEnd, Size - UsaEnd) == Size - UsaEnd;
        if (Same)
            continue;
        if (!Reported && Callback)
            Callback(Context, NtfsCheckMirrorRepaired, Number, 0);
        Reported = TRUE;
        Status = Volume->WriteVolume(MirrorOffset, Size, Raw);
    }
    delete[] Buffer;
    return Status;
}

extern "C"
NTSTATUS
NtfsVolumeCheck(
    _In_ PNtfsVolume DiskVolume,
    _In_ BOOLEAN Repair,
    _In_opt_ PNtfsCheckCallback Callback,
    _In_opt_ void* Context,
    _Out_ PNtfsCheckResult Result)
{
    PVolume Volume = reinterpret_cast<PVolume>(DiskVolume);
    LogFileService* Log = Volume ? Volume->LFS : NULL;
    BOOLEAN Pending = Repair && Log && Log->RepairPending;
    NTSTATUS Status;

    /* Without a system record the check would remove names, streams and clusters of that file: write nothing. */
    if (Repair && Volume && !NtfsSystemRecordsReadable(Volume))
        Repair = Pending = FALSE;
    if (Pending && Callback)
        Callback(Context, Log->LeftOutCount ? NtfsCheckLogPartlyReplayed : NtfsCheckLogRepairResumed, Log->LeftOutCount, 0);
    Status = CheckAndVerify(DiskVolume, Repair, Callback, Context, Result);
    if (Repair && NT_SUCCESS(Status) && !Volume->IsReadOnly)
        Status = RepairMirror(Volume, Callback, Context);
    /* With errors left the volume stays dirty, but it gets its log back: only an unfinished check keeps it closed. */
    if (Pending && NT_SUCCESS(Status))
        Status = Log->FinishLogRepair();
    return Status;
}
