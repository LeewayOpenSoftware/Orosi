/*
 * PROJECT:     Orosi FS utility tool
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     FSutil file handling
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "fsutil.h"
#include <winternl.h>
#include <winioctl.h>
#include <errno.h>

#ifndef STATUS_NO_MORE_EAS
#define STATUS_NO_MORE_EAS ((NTSTATUS)0x80000012L)
#endif
#ifndef STATUS_BUFFER_OVERFLOW
#define STATUS_BUFFER_OVERFLOW ((NTSTATUS)0x80000005L)
#endif
#ifndef STATUS_NO_EAS_ON_FILE
#define STATUS_NO_EAS_ON_FILE ((NTSTATUS)0xC0000052L)
#endif
#ifndef FILE_OPEN_BY_FILE_ID
#define FILE_OPEN_BY_FILE_ID 0x00002000
#endif
#ifndef FILE_OPEN_FOR_BACKUP_INTENT
#define FILE_OPEN_FOR_BACKUP_INTENT 0x00004000
#endif
#ifndef FILE_SYNCHRONOUS_IO_NONALERT
#define FILE_SYNCHRONOUS_IO_NONALERT 0x00000020
#endif
#ifndef FILE_CS_FLAG_CASE_SENSITIVE_DIR
#define FILE_CS_FLAG_CASE_SENSITIVE_DIR 0x00000001
#endif
#ifndef FSCTL_SET_ZERO_DATA
#define FSCTL_SET_ZERO_DATA CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 50, METHOD_BUFFERED, FILE_WRITE_DATA)
#endif
#ifndef FSCTL_QUERY_FILE_REGIONS
#define FSCTL_QUERY_FILE_REGIONS CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 161, METHOD_BUFFERED, FILE_ANY_ACCESS)
#endif

#ifndef FSCTL_QUERY_FILE_LAYOUT
#define FSCTL_QUERY_FILE_LAYOUT CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 157, METHOD_NEITHER, FILE_ANY_ACCESS)
#endif

#ifndef FSCTL_FIND_FILES_BY_SID
#define FSCTL_FIND_FILES_BY_SID CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 35, METHOD_NEITHER, FILE_ANY_ACCESS)
#endif

#ifndef FSCTL_GET_RETRIEVAL_POINTERS_AND_REFCOUNT
#define FSCTL_GET_RETRIEVAL_POINTERS_AND_REFCOUNT CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 244, METHOD_NEITHER, FILE_ANY_ACCESS)
#endif

/* RETRIEVAL_POINTERS_AND_REFCOUNT_BUFFER as documented for winioctl.h */
typedef struct
{
    DWORD ExtentCount;
    LARGE_INTEGER StartingVcn;
    struct
    {
        LARGE_INTEGER NextVcn;
        LARGE_INTEGER Lcn;
        DWORDLONG ReferenceCount;
    } Extents[1];
} FSUTIL_RETRIEVAL_POINTERS_AND_REFCOUNT;

#define FileNameInfoClass          ((FILE_INFORMATION_CLASS)9)
#define FileProcessIdsUsingFileInfoClass ((FILE_INFORMATION_CLASS)47)
#define FileIdInfoClass            ((FILE_INFORMATION_CLASS)59)
#define FileCaseSensitiveInfoClass ((FILE_INFORMATION_CLASS)71)
#define FILE_REGION_USAGE_VALID_CACHED_DATA 0x00000001

NTSYSAPI NTSTATUS NTAPI NtQueryInformationFile(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, FILE_INFORMATION_CLASS);
NTSYSAPI NTSTATUS NTAPI NtQueryEaFile(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, BOOLEAN, PVOID, ULONG, PULONG, BOOLEAN);
NTSYSAPI NTSTATUS NTAPI NtSetInformationFile(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, FILE_INFORMATION_CLASS);

typedef struct
{
    ULONGLONG VolumeSerialNumber;
    BYTE FileId[16];
} FSUTIL_FILE_ID_INFORMATION;

typedef struct
{
    LARGE_INTEGER FileOffset;
    LARGE_INTEGER BeyondFinalZero;
} FSUTIL_FILE_ZERO_DATA_INFORMATION;

typedef struct
{
    ULONG FileNameLength;
    WCHAR FileName[1];
} FSUTIL_FILE_NAME_INFORMATION;

/* FILE_PROCESS_IDS_USING_FILE_INFORMATION */
typedef struct
{
    ULONG NumberOfProcessIdsInList;
    ULONG_PTR ProcessIdList[1];
} FSUTIL_PROCESS_IDS_USING_FILE;

#ifndef STATUS_INFO_LENGTH_MISMATCH
#define STATUS_INFO_LENGTH_MISMATCH ((NTSTATUS)0xC0000004L)
#endif
#ifndef PROCESS_QUERY_LIMITED_INFORMATION
#define PROCESS_QUERY_LIMITED_INFORMATION 0x1000
#endif

typedef struct
{
    ULONG NextEntryOffset;
    UCHAR Flags;
    UCHAR EaNameLength;
    USHORT EaValueLength;
    CHAR EaName[1];
} FSUTIL_FULL_EA_INFORMATION;

typedef struct
{
    LONGLONG FileOffset;
    LONGLONG Length;
    ULONG DesiredUsage;
    ULONG Reserved;
} FSUTIL_FILE_REGION_INPUT;

typedef struct
{
    LONGLONG FileOffset;
    LONGLONG Length;
    ULONG Usage;
    ULONG Reserved;
} FSUTIL_FILE_REGION_INFO;

typedef struct
{
    ULONG Flags;
    ULONG TotalRegionEntryCount;
    ULONG RegionEntryCount;
    ULONG Reserved;
    FSUTIL_FILE_REGION_INFO Region[1];
} FSUTIL_FILE_REGION_OUTPUT;

/* Add handlers here for subcommands */
static HandlerProc CreateNewMain;
static HandlerProc FindBySidMain;
static HandlerProc LayoutMain;
static HandlerProc QueryAllocRangesMain;
static HandlerProc QueryCaseSensitiveInfoMain;
static HandlerProc QueryEaMain;
static HandlerProc QueryExtentsMain;
static HandlerProc QueryExtentsAndRefCountsMain;
static HandlerProc QueryFileIdMain;
static HandlerProc QueryFileNameByIdMain;
static HandlerProc QueryProcessesUsingMain;
static HandlerProc QueryValidDataMain;
static HandlerProc SetCaseSensitiveInfoMain;
static HandlerProc SetStrictlySequentialMain;
static HandlerProc SetShortNameMain;
static HandlerProc SetValidDataMain;
static HandlerProc SetZeroDataMain;
static HandlerProc SetEofMain;
static HandlerItem HandlersList[] =
{
    /* Proc, name, help */
    { CreateNewMain, _T("createNew"), _T("Creates a new file of a specified size") },
    { FindBySidMain, _T("findBySID"), _T("Find a file by security identifier") },
    { LayoutMain, _T("layout"), _T("Query all the information available about the file") },
    { QueryAllocRangesMain, _T("queryAllocRanges"), _T("Queries the allocated ranges for a file") },
    { QueryCaseSensitiveInfoMain, _T("queryCaseSensitiveInfo"), _T("Queries the case sensitive information for a directory") },
    { QueryEaMain, _T("queryEA"), _T("Queries Extended Attribute (EA) information for a file") },
    { QueryExtentsMain, _T("queryExtents"), _T("Queries the extents for a file") },
    { QueryExtentsAndRefCountsMain, _T("queryExtentsAndRefCounts"), _T("Query the extents and their corresponding refcounts for a file") },
    { QueryFileIdMain, _T("queryFileID"), _T("Queries the file ID of the specified file") },
    { QueryFileNameByIdMain, _T("queryFileNameById"), _T("Displays a random link name for the file ID") },
    { QueryProcessesUsingMain, _T("queryProcessesUsing"), _T("Query the set of processes which have a file opened") },
    { QueryValidDataMain, _T("queryValidData"), _T("Queries the valid data length for a file") },
    { SetCaseSensitiveInfoMain, _T("setCaseSensitiveInfo"), _T("Sets the case sensitive information for a directory") },
    { SetShortNameMain, _T("setShortName"), _T("Sets the short name for a file") },
    { SetValidDataMain, _T("setValidData"), _T("Sets the valid data length for a file") },
    { SetZeroDataMain, _T("setZeroData"), _T("Sets the zero data for a file") },
    { SetEofMain, _T("setEOF"), _T("Sets the end of file for an existing file") },
    { SetStrictlySequentialMain, _T("setStrictlySequential"), _T("Sets ReFS SMR file as strictly sequential") },
};

static int
Usage(const TCHAR *Syntax, const TCHAR *Example, int Result)
{
    _ftprintf(stdout, _T("Usage: fsutil file %s\n   Eg: fsutil file %s\n"), Syntax, Example);
    return Result;
}

static int
LastError(void)
{
    PrintErrorMessage(GetLastError());
    return 1;
}

static int
StatusError(NTSTATUS Status)
{
    PrintErrorMessage(RtlNtStatusToDosError(Status));
    return 1;
}

static BOOL
ParseNumber(const TCHAR *String, ULONGLONG *Value)
{
    TCHAR *End;

    if (!*String || *String == _T('-'))
        return FALSE;
    errno = 0;
    *Value = _tcstoui64(String, &End, 0);
    /* An overflow saturates to _UI64_MAX with ERANGE */
    return !*End && errno != ERANGE;
}

/* Sizes, offsets and VCNs go to the file system as LONGLONG */
static BOOL
ParseSigned64(const TCHAR *String, ULONGLONG *Value)
{
    return ParseNumber(String, Value) && *Value <= (ULONGLONG)MAXLONGLONG;
}

/* "name=value" */
static BOOL
ParseNamedNumber(const TCHAR *String, const TCHAR *Name, ULONGLONG *Value)
{
    size_t Length = _tcslen(Name);

    if (_tcsnicmp(String, Name, Length) || String[Length] != _T('='))
        return FALSE;
    return ParseNumber(String + Length + 1, Value);
}

/* Up to 32 hex digits, with or without 0x */
static BOOL
ParseFileId(const TCHAR *String, ULONGLONG *High, ULONGLONG *Low)
{
    size_t Length;

    if (String[0] == _T('0') && (String[1] == _T('x') || String[1] == _T('X')))
        String += 2;
    Length = _tcslen(String);
    if (!Length || Length > 32)
        return FALSE;

    *High = *Low = 0;
    for (; *String; String++, Length--)
    {
        unsigned Digit;

        if (*String >= _T('0') && *String <= _T('9'))
            Digit = *String - _T('0');
        else if (*String >= _T('a') && *String <= _T('f'))
            Digit = *String - _T('a') + 10;
        else if (*String >= _T('A') && *String <= _T('F'))
            Digit = *String - _T('A') + 10;
        else
            return FALSE;

        if (Length > 16)
            *High = (*High << 4) | Digit;
        else
            *Low = (*Low << 4) | Digit;
    }
    return TRUE;
}

/* Leading /R opens a reparse point itself instead of its target */
static int
TakeReparseSwitch(int *argc, const TCHAR ***argv, DWORD *Flags)
{
    *Flags = FILE_FLAG_BACKUP_SEMANTICS;
    if (*argc > 1 && !_tcsicmp((*argv)[1], _T("/R")))
    {
        *Flags |= FILE_FLAG_OPEN_REPARSE_POINT;
        (*argc)--;
        (*argv)++;
    }
    return *argc;
}

static HANDLE
OpenTarget(const TCHAR *Path, DWORD Access, DWORD Flags)
{
    HANDLE Handle = CreateFile(Path, Access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               NULL, OPEN_EXISTING, Flags, NULL);
    if (Handle == INVALID_HANDLE_VALUE)
        PrintErrorMessage(GetLastError());
    return Handle;
}

static BOOL
EnablePrivilege(LPCTSTR Name)
{
    TOKEN_PRIVILEGES Privileges;
    HANDLE Token;
    BOOL Result;

    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &Token))
        return FALSE;
    Privileges.PrivilegeCount = 1;
    Privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    Result = LookupPrivilegeValue(NULL, Name, &Privileges.Privileges[0].Luid) &&
             AdjustTokenPrivileges(Token, FALSE, &Privileges, 0, NULL, NULL) &&
             GetLastError() == ERROR_SUCCESS;
    CloseHandle(Token);
    return Result;
}

static int
CreateNewMain(int argc, const TCHAR *argv[])
{
    LARGE_INTEGER Size;
    ULONGLONG Length;
    HANDLE Handle;

    if (argc < 3)
        return Usage(_T("createNew <filename> <length>"), _T("createNew C:\\testfile.txt 1000"), 0);
    if (!ParseSigned64(argv[2], &Length))
        return Usage(_T("createNew <filename> <length>"), _T("createNew C:\\testfile.txt 1000"), 1);

    Handle = CreateFile(argv[1], GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (Handle == INVALID_HANDLE_VALUE)
        return LastError();

    Size.QuadPart = (LONGLONG)Length;
    if (!SetFilePointerEx(Handle, Size, NULL, FILE_BEGIN) || !SetEndOfFile(Handle))
    {
        DWORD Error = GetLastError();
        CloseHandle(Handle);
        DeleteFile(argv[1]);
        PrintErrorMessage(Error);
        return 1;
    }
    CloseHandle(Handle);

    _ftprintf(stdout, _T("File %s is created\n"), argv[1]);
    return 0;
}

static int
SetEofMain(int argc, const TCHAR *argv[])
{
    LARGE_INTEGER Size;
    ULONGLONG Length;
    HANDLE Handle;
    DWORD Flags;

    if (TakeReparseSwitch(&argc, &argv, &Flags) < 3)
        return Usage(_T("setEOF [/R] <filename> <length>"), _T("setEOF C:\\testfile.txt 1000"), 0);
    if (!ParseSigned64(argv[2], &Length))
        return Usage(_T("setEOF [/R] <filename> <length>"), _T("setEOF C:\\testfile.txt 1000"), 1);

    Handle = OpenTarget(argv[1], GENERIC_WRITE, Flags);
    if (Handle == INVALID_HANDLE_VALUE)
        return 1;

    Size.QuadPart = (LONGLONG)Length;
    if (!SetFilePointerEx(Handle, Size, NULL, FILE_BEGIN) || !SetEndOfFile(Handle))
    {
        CloseHandle(Handle);
        return LastError();
    }
    CloseHandle(Handle);

    _ftprintf(stdout, _T("File %s eof set\n"), argv[1]);
    return 0;
}

static int
QueryFileIdMain(int argc, const TCHAR *argv[])
{
    FSUTIL_FILE_ID_INFORMATION IdInfo;
    BY_HANDLE_FILE_INFORMATION Info;
    ULONGLONG High = 0, Low = 0;
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status;
    HANDLE Handle;
    DWORD Flags;

    if (TakeReparseSwitch(&argc, &argv, &Flags) < 2)
        return Usage(_T("queryFileID [/R] <filename>"), _T("queryFileID C:\\testfile.txt"), 0);

    Handle = OpenTarget(argv[1], FILE_READ_ATTRIBUTES, Flags);
    if (Handle == INVALID_HANDLE_VALUE)
        return 1;

    /* The 128-bit id when the file system has one, the 64-bit index otherwise */
    Status = NtQueryInformationFile(Handle, &Iosb, &IdInfo, sizeof(IdInfo), FileIdInfoClass);
    if (NT_SUCCESS(Status))
    {
        RtlCopyMemory(&Low, &IdInfo.FileId[0], sizeof(Low));
        RtlCopyMemory(&High, &IdInfo.FileId[8], sizeof(High));
    }
    else if (GetFileInformationByHandle(Handle, &Info))
    {
        Low = ((ULONGLONG)Info.nFileIndexHigh << 32) | Info.nFileIndexLow;
    }
    else
    {
        CloseHandle(Handle);
        return LastError();
    }
    CloseHandle(Handle);

    _ftprintf(stdout, _T("File ID is 0x%016I64x%016I64x\n"), High, Low);
    return 0;
}

static int
QueryFileNameByIdMain(int argc, const TCHAR *argv[])
{
    BYTE NameBuffer[sizeof(ULONG) + 32768 * sizeof(WCHAR)];
    FSUTIL_FILE_NAME_INFORMATION *NameInfo = (FSUTIL_FILE_NAME_INFORMATION *)NameBuffer;
    OBJECT_ATTRIBUTES Attributes;
    UNICODE_STRING IdString;
    IO_STATUS_BLOCK Iosb;
    ULONGLONG High, Low;
    BYTE Id[16];
    TCHAR Root[MAX_PATH];
    HANDLE Volume, Handle;
    NTSTATUS Status;
    size_t Length;

    if (argc < 3)
        return Usage(_T("queryFileNameById <volume pathname> <fileid>"), _T("queryFileNameById C:\\ 0x00040000000001bf"), 0);
    if (!ParseFileId(argv[2], &High, &Low))
        return Usage(_T("queryFileNameById <volume pathname> <fileid>"), _T("queryFileNameById C:\\ 0x00040000000001bf"), 1);

    /* The volume root opens the file by id; the name is relative to it */
    Length = _tcslen(argv[1]);
    if (Length + 2 > _countof(Root))
        return Usage(_T("queryFileNameById <volume pathname> <fileid>"), _T("queryFileNameById C:\\ 0x00040000000001bf"), 1);
    _tcscpy(Root, argv[1]);
    if (Length && Root[Length - 1] != _T('\\'))
        _tcscat(Root, _T("\\"));

    Volume = OpenTarget(Root, FILE_READ_ATTRIBUTES, FILE_FLAG_BACKUP_SEMANTICS);
    if (Volume == INVALID_HANDLE_VALUE)
        return 1;

    RtlCopyMemory(&Id[0], &Low, sizeof(Low));
    RtlCopyMemory(&Id[8], &High, sizeof(High));
    IdString.Buffer = (PWSTR)Id;
    IdString.Length = IdString.MaximumLength = High ? 16 : 8;
    InitializeObjectAttributes(&Attributes, &IdString, 0, Volume, NULL);

    Status = NtCreateFile(&Handle, FILE_READ_ATTRIBUTES | SYNCHRONIZE, &Attributes, &Iosb, NULL, 0,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_OPEN,
                          FILE_OPEN_BY_FILE_ID | FILE_OPEN_FOR_BACKUP_INTENT | FILE_SYNCHRONOUS_IO_NONALERT,
                          NULL, 0);
    CloseHandle(Volume);
    if (!NT_SUCCESS(Status))
        return StatusError(Status);

    Status = NtQueryInformationFile(Handle, &Iosb, NameInfo, sizeof(NameBuffer) - sizeof(WCHAR), FileNameInfoClass);
    CloseHandle(Handle);
    if (!NT_SUCCESS(Status))
        return StatusError(Status);
    NameInfo->FileName[NameInfo->FileNameLength / sizeof(WCHAR)] = UNICODE_NULL;

    /* The returned name has no volume part */
    Root[_tcslen(Root) - 1] = UNICODE_NULL;
    _ftprintf(stdout, _T("A random link name to this file is %s%s%s\n"),
              (Root[1] == _T(':')) ? _T("\\\\?\\") : _T(""), Root, NameInfo->FileName);
    return 0;
}

static int
QueryExtentsMain(int argc, const TCHAR *argv[])
{
    BYTE Buffer[sizeof(RETRIEVAL_POINTERS_BUFFER) + 255 * 2 * sizeof(LARGE_INTEGER)];
    PRETRIEVAL_POINTERS_BUFFER Extents = (PRETRIEVAL_POINTERS_BUFFER)Buffer;
    STARTING_VCN_INPUT_BUFFER Start;
    ULONGLONG StartVcn = 0, VcnCount = 0, EndVcn;
    TCHAR Text[3][24];
    DWORD Returned, Error, Flags;
    HANDLE Handle;
    BOOL Ok;
    BOOL Printed = FALSE;

    if (TakeReparseSwitch(&argc, &argv, &Flags) < 2)
        return Usage(_T("queryExtents [/R] <filename> [<starting VCN> [<number of VCNs>]]"),
                     _T("queryExtents C:\\testfile.txt"), 0);
    if ((argc > 2 && !ParseSigned64(argv[2], &StartVcn)) || (argc > 3 && !ParseNumber(argv[3], &VcnCount)))
        return Usage(_T("queryExtents [/R] <filename> [<starting VCN> [<number of VCNs>]]"),
                     _T("queryExtents C:\\testfile.txt"), 1);
    /* A count past the end of the VCN space means "to the end" */
    EndVcn = (VcnCount && VcnCount <= MAXULONGLONG - StartVcn) ? StartVcn + VcnCount : MAXULONGLONG;

    Handle = OpenTarget(argv[1], FILE_READ_ATTRIBUTES, Flags);
    if (Handle == INVALID_HANDLE_VALUE)
        return 1;

    Start.StartingVcn.QuadPart = (LONGLONG)StartVcn;
    do
    {
        LONGLONG Vcn;

        Ok = DeviceIoControl(Handle, FSCTL_GET_RETRIEVAL_POINTERS, &Start, sizeof(Start),
                             Extents, sizeof(Buffer), &Returned, NULL);
        Error = Ok ? ERROR_SUCCESS : GetLastError();
        if (!Ok && Error != ERROR_MORE_DATA)
            break;

        if (Extents->ExtentCount == 0)
            break;
        Vcn = Extents->StartingVcn.QuadPart;
        for (DWORD i = 0; i < Extents->ExtentCount && (ULONGLONG)Vcn < EndVcn; i++)
        {
            LONGLONG Next = Extents->Extents[i].NextVcn.QuadPart;

            _stprintf(Text[0], _T("0x%I64x"), Vcn);
            _stprintf(Text[1], _T("0x%I64x"), Next - Vcn);
            _stprintf(Text[2], _T("0x%I64x"), Extents->Extents[i].Lcn.QuadPart);
            _ftprintf(stdout, _T("VCN: %-10s Clusters: %-10s LCN: %s\n"), Text[0], Text[1], Text[2]);
            Printed = TRUE;
            Vcn = Next;
        }
        Start.StartingVcn.QuadPart = Vcn;
    } while (Error == ERROR_MORE_DATA && (ULONGLONG)Start.StartingVcn.QuadPart < EndVcn);
    CloseHandle(Handle);

    /* A resident or empty file has no extents */
    if (Error != ERROR_SUCCESS && Error != ERROR_MORE_DATA && Error != ERROR_HANDLE_EOF)
    {
        PrintErrorMessage(Error);
        return 1;
    }
    if (!Printed)
        _ftprintf(stdout, _T("No extents match the specified range.\n"));
    return 0;
}

static int
QueryExtentsAndRefCountsMain(int argc, const TCHAR *argv[])
{
    DECLSPEC_ALIGN(8) BYTE Buffer[sizeof(FSUTIL_RETRIEVAL_POINTERS_AND_REFCOUNT) + 127 * 3 * sizeof(LARGE_INTEGER)];
    const DWORD Capacity = (sizeof(Buffer) - FIELD_OFFSET(FSUTIL_RETRIEVAL_POINTERS_AND_REFCOUNT, Extents)) /
                           sizeof(((FSUTIL_RETRIEVAL_POINTERS_AND_REFCOUNT *)0)->Extents[0]);
    FSUTIL_RETRIEVAL_POINTERS_AND_REFCOUNT *Extents = (FSUTIL_RETRIEVAL_POINTERS_AND_REFCOUNT *)Buffer;
    STARTING_VCN_INPUT_BUFFER Start;
    ULONGLONG StartVcn = 0, VcnCount = 0, EndVcn;
    DWORD Returned, Error, Flags;
    HANDLE Handle;
    BOOL Ok, Printed = FALSE;

    if (TakeReparseSwitch(&argc, &argv, &Flags) < 2 ||
        (argc > 2 && !ParseSigned64(argv[2], &StartVcn)) || (argc > 3 && !ParseNumber(argv[3], &VcnCount)))
    {
        _ftprintf(stdout, _T("Usage: fsutil file queryExtentsAndRefCounts [/R] <filename> [<startingvcn> [<numvcns>]]\n")
                          _T("   /R : If <filename> is a reparse point, open it rather than its target\n")
                          _T("   <startingvcn> : First VCN to query (if omitted, start at VCN 0)\n")
                          _T("   <numvcns> : Number of VCNs to query (if omitted or 0, query until EOF)\n")
                          _T(" Eg: fsutil file queryExtentsAndRefCounts C:\\Temp\\sample.txt\n"));
        return argc < 2 ? 0 : 1;
    }
    EndVcn = (VcnCount && VcnCount <= MAXULONGLONG - StartVcn) ? StartVcn + VcnCount : MAXULONGLONG;

    /* A path such as /? is not a switch here: the open reports it like Windows does */
    Handle = OpenTarget(argv[1], FILE_READ_ATTRIBUTES, Flags);
    if (Handle == INVALID_HANDLE_VALUE)
        return 1;

    /* Only block-cloning volumes answer; NTFS and FAT fail with Incorrect function */
    Start.StartingVcn.QuadPart = (LONGLONG)StartVcn;
    do
    {
        LONGLONG Vcn;

        Ok = DeviceIoControl(Handle, FSCTL_GET_RETRIEVAL_POINTERS_AND_REFCOUNT, &Start, sizeof(Start),
                             Extents, sizeof(Buffer), &Returned, NULL);
        Error = Ok ? ERROR_SUCCESS : GetLastError();
        if ((!Ok && Error != ERROR_MORE_DATA) || Extents->ExtentCount == 0)
            break;
        Vcn = Extents->StartingVcn.QuadPart;
        /* Never read past the buffer, whatever count the driver reports */
        for (DWORD i = 0; i < min(Extents->ExtentCount, Capacity) && (ULONGLONG)Vcn < EndVcn; i++)
        {
            LONGLONG Next = Extents->Extents[i].NextVcn.QuadPart;

            _ftprintf(stdout, _T("VCN: 0x%I64x Clusters: 0x%I64x LCN: 0x%I64x RefCount: 0x%I64x\n"),
                      Vcn, Next - Vcn, Extents->Extents[i].Lcn.QuadPart, Extents->Extents[i].ReferenceCount);
            Printed = TRUE;
            Vcn = Next;
        }
        Start.StartingVcn.QuadPart = Vcn;
    } while (Error == ERROR_MORE_DATA && (ULONGLONG)Start.StartingVcn.QuadPart < EndVcn);
    CloseHandle(Handle);

    if (Error != ERROR_SUCCESS && Error != ERROR_MORE_DATA && Error != ERROR_HANDLE_EOF)
    {
        PrintErrorMessage(Error);
        return 1;
    }
    if (!Printed)
        _ftprintf(stdout, _T("No extents match the specified range.\n"));
    return 0;
}

/* The files under a directory owned by a user, by their quota owner id; one relative path per line */
static int
FindBySidMain(int argc, const TCHAR *argv[])
{
    struct
    {
        DWORD Restart;
        BYTE Sid[SECURITY_MAX_SID_SIZE];
    } Input;
    static DECLSPEC_ALIGN(8) BYTE Output[64 * 1024];
    DWORD SidSize = sizeof(Input.Sid), DomainChars = 0, Returned;
    TCHAR Domain[256];
    SID_NAME_USE Use;
    HANDLE Handle;
    BOOL Found = FALSE;

    if (argc != 3 || !_tcscmp(argv[1], _T("/?")))
    {
        _ftprintf(stdout, _T("Usage: fsutil file findBySID <user> <directory>\n")
                          _T("   Eg: fsutil file findBySID scottb C:\\users\n"));
        return argc < 2 ? 0 : 1;
    }
    DomainChars = ARRAYSIZE(Domain);
    if (!LookupAccountName(NULL, argv[1], Input.Sid, &SidSize, Domain, &DomainChars, &Use))
        return LastError();
    Handle = OpenTarget(argv[2], FILE_READ_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE, FILE_FLAG_BACKUP_SEMANTICS);
    if (Handle == INVALID_HANDLE_VALUE)
        return 1;

    /* A volume that tracks no quotas answers every SID with no entry, which ends the list at once */
    Input.Restart = 1;
    for (;;)
    {
        DWORD Offset = 0;

        if (!DeviceIoControl(Handle, FSCTL_FIND_FILES_BY_SID, &Input, sizeof(DWORD) + GetLengthSid(Input.Sid),
                             Output, sizeof(Output), &Returned, NULL))
        {
            DWORD Error = GetLastError();

            CloseHandle(Handle);
            PrintErrorMessage(Error);
            return 1;
        }
        if (!Returned)
            break;
        while (Offset + FIELD_OFFSET(FSUTIL_FILE_NAME_INFORMATION, FileName) <= Returned)
        {
            FSUTIL_FILE_NAME_INFORMATION *Entry = (FSUTIL_FILE_NAME_INFORMATION *)(Output + Offset);
            DWORD Chars = min(Entry->FileNameLength, Returned - Offset - FIELD_OFFSET(FSUTIL_FILE_NAME_INFORMATION, FileName)) / sizeof(WCHAR);

            _ftprintf(stdout, _T("%.*ls\n"), (int)Chars, Entry->FileName);
            Found = TRUE;
            /* An entry that runs past the answer ends it */
            if (Entry->FileNameLength > Returned - Offset - FIELD_OFFSET(FSUTIL_FILE_NAME_INFORMATION, FileName))
                break;
            Offset += (FIELD_OFFSET(FSUTIL_FILE_NAME_INFORMATION, FileName) + Entry->FileNameLength + 7) & ~7;
        }
        Input.Restart = 0;
    }
    CloseHandle(Handle);
    if (!Found)
        _ftprintf(stdout, _T("No files were found\n"));
    return 0;
}

/* FSCTL_QUERY_FILE_LAYOUT records, by their offsets */
#define FSUTIL_LAYOUT_SELECTION 0x0000E1FF /* everything, with parsed information for each kind of stream */
#define FSUTIL_LAYOUT_FILTER_FILEID 2

typedef struct
{
    ULONG FilterEntryCount;
    ULONG Flags;
    ULONG FilterType;
    ULONG Reserved;
    ULONGLONG Start;
    ULONGLONG End;
} FSUTIL_LAYOUT_INPUT;

typedef struct
{
    ULONG FileEntryCount;
    ULONG FirstFileOffset;
    ULONG Flags;
    ULONG Reserved;
} FSUTIL_LAYOUT_OUTPUT;

typedef struct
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
} FSUTIL_LAYOUT_FILE;

typedef struct
{
    ULONG NextNameOffset;
    ULONG Flags;
    ULONGLONG ParentFileReferenceNumber;
    ULONG FileNameLength;
    ULONG Reserved;
    WCHAR FileName[1];
} FSUTIL_LAYOUT_NAME;

typedef struct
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
} FSUTIL_LAYOUT_STREAM;

typedef struct
{
    const WCHAR *Name;
    ULONG Bit;
} FSUTIL_BIT_NAME;

static const FSUTIL_BIT_NAME FsutilFileAttributeNames[] =
{
    { L"Read Only", FILE_ATTRIBUTE_READONLY }, { L"Hidden", FILE_ATTRIBUTE_HIDDEN }, { L"System", FILE_ATTRIBUTE_SYSTEM },
    { L"Directory", FILE_ATTRIBUTE_DIRECTORY }, { L"Archive", FILE_ATTRIBUTE_ARCHIVE }, { L"Device", FILE_ATTRIBUTE_DEVICE },
    { L"Normal", FILE_ATTRIBUTE_NORMAL }, { L"Temporary", FILE_ATTRIBUTE_TEMPORARY }, { L"Sparse", FILE_ATTRIBUTE_SPARSE_FILE },
    { L"Reparse Point", FILE_ATTRIBUTE_REPARSE_POINT }, { L"Compressed", FILE_ATTRIBUTE_COMPRESSED },
    { L"Offline", FILE_ATTRIBUTE_OFFLINE }, { L"Not Content Indexed", FILE_ATTRIBUTE_NOT_CONTENT_INDEXED },
    { L"Encrypted", FILE_ATTRIBUTE_ENCRYPTED }, { L"Integrity Stream", 0x8000 }, { L"Virtual", 0x10000 },
    { L"No Scrub Data", 0x20000 }, { NULL, 0 }
};

static const FSUTIL_BIT_NAME FsutilStreamFlagNames[] =
{
    { L"Immovable", 0x1 }, { L"Pinned", 0x2 }, { L"Resident", 0x4 }, { L"No clusters allocated", 0x8 },
    { L"Has Parsed Information", 0x10 }, { NULL, 0 }
};

/* "0x00000220: Archive | Sparse", or *NONE* */
static void
PrintBits(const WCHAR *Label, ULONG Value, const FSUTIL_BIT_NAME *Names)
{
    BOOL First = TRUE;

    _ftprintf(stdout, _T("%s: 0x%08lx: "), Label, Value);
    for (; Names->Name; Names++)
    {
        if (!(Value & Names->Bit))
            continue;
        _ftprintf(stdout, _T("%s%ls"), First ? _T("") : _T(" | "), Names->Name);
        First = FALSE;
    }
    _ftprintf(stdout, _T("%s\n"), First ? _T("*NONE*") : _T(""));
}

/* 6391104 as "6,391,104" */
static void
FormatThousands(ULONGLONG Value, WCHAR *Text, size_t Chars)
{
    WCHAR Digits[32];
    size_t Count, i, Out = 0;

    Count = swprintf(Digits, ARRAYSIZE(Digits), L"%I64u", Value);
    for (i = 0; i < Count && Out + 2 < Chars; i++)
    {
        if (i && (Count - i) % 3 == 0)
            Text[Out++] = L',';
        Text[Out++] = Digits[i];
    }
    Text[Out] = 0;
}

/* "1.0 MB": a tenth of the largest unit not above the value, kilobytes at least */
static void
FormatUnits(ULONGLONG Value, WCHAR *Number, size_t NumberChars, const WCHAR **Unit)
{
    static const WCHAR *Units[] = { L"KB", L"MB", L"GB", L"TB", L"PB" };
    double Scaled = (double)Value / 1024;
    int i = 0;

    while (Scaled >= 1024 && i + 1 < (int)ARRAYSIZE(Units))
    {
        Scaled /= 1024;
        i++;
    }
    swprintf(Number, NumberChars, L"%.1f", Scaled);
    *Unit = Units[i];
}

/* Data sizes right-aligned to the width of the stream size, as "        0 (0.0 KB)" */
static void
PrintDataSize(const TCHAR *Label, ULONGLONG Value, int Width, int UnitWidth)
{
    WCHAR Number[32], Scaled[32];
    const WCHAR *Unit;

    FormatThousands(Value, Number, ARRAYSIZE(Number));
    FormatUnits(Value, Scaled, ARRAYSIZE(Scaled), &Unit);
    _ftprintf(stdout, _T("    %-20s: %*ls (%*ls %ls)\n"), Label, Width, Number, UnitWidth, Scaled, Unit);
}

static void
PrintTime(const TCHAR *Label, LONGLONG Time)
{
    FILETIME File;
    SYSTEMTIME System;

    File.dwLowDateTime = (DWORD)Time;
    File.dwHighDateTime = (DWORD)(Time >> 32);
    if (!FileTimeToSystemTime(&File, &System))
        ZeroMemory(&System, sizeof(System));
    _ftprintf(stdout, _T("%-24s: %u/%u/%u %u:%02u:%02u\n"), Label, System.wMonth, System.wDay, System.wYear,
              System.wHour, System.wMinute, System.wSecond);
}

/* Whether Length bytes at Offset lie inside the answer */
#define FSUTIL_INSIDE(Base, Offset, Length, Size) ((Offset) <= (Size) && (Length) <= (Size) - (Offset) && !((Offset) & 3))

static void
PrintLayoutStream(const BYTE *Buffer, DWORD Size, DWORD Offset)
{
    const FSUTIL_LAYOUT_STREAM *Stream = (const FSUTIL_LAYOUT_STREAM *)(Buffer + Offset);
    DWORD IdChars = Stream->StreamIdentifierLength / sizeof(WCHAR);
    WCHAR Number[32], Scaled[32];
    const WCHAR *Unit;
    int Width, UnitWidth;

    if (!FSUTIL_INSIDE(Buffer, Offset + FIELD_OFFSET(FSUTIL_LAYOUT_STREAM, StreamIdentifier), Stream->StreamIdentifierLength, Size))
        IdChars = 0;
    _ftprintf(stdout, _T("Stream                  : 0x%03lx  "), Stream->AttributeTypeCode);
    if (IdChars)
        _ftprintf(stdout, _T("%.*ls\n"), (int)IdChars, Stream->StreamIdentifier);
    else if (Stream->AttributeTypeCode == 0xA0)
        _ftprintf(stdout, _T(":$I30:$INDEX_ALLOCATION\n"));
    else
        _ftprintf(stdout, _T("::$DATA\n"));
    PrintBits(_T("    Attributes          "), Stream->AttributeFlags, FsutilFileAttributeNames);
    PrintBits(_T("    Flags               "), Stream->Flags, FsutilStreamFlagNames);

    /* Data streams show their sizes with units too, and the valid data length when it was parsed */
    if (Stream->AttributeTypeCode == 0x80)
    {
        FormatThousands(Stream->EndOfFile, Number, ARRAYSIZE(Number));
        FormatUnits(Stream->EndOfFile, Scaled, ARRAYSIZE(Scaled), &Unit);
        Width = (int)wcslen(Number);
        UnitWidth = (int)wcslen(Scaled);
        PrintDataSize(_T("Size"), Stream->EndOfFile, Width, UnitWidth);
        PrintDataSize(_T("Allocated Size"), Stream->AllocationSize, Width, UnitWidth);
        if ((Stream->Flags & 0x10) && Stream->StreamInformationOffset &&
            FSUTIL_INSIDE(Buffer, Offset + Stream->StreamInformationOffset, 24, Size))
        {
            PrintDataSize(_T("Vdl"), *(const ULONGLONG *)(Buffer + Offset + Stream->StreamInformationOffset + 16), Width, UnitWidth);
        }
    }
    else
    {
        FormatThousands(Stream->EndOfFile, Number, ARRAYSIZE(Number));
        _ftprintf(stdout, _T("    Size                : %ls\n"), Number);
        FormatThousands(Stream->AllocationSize, Number, ARRAYSIZE(Number));
        _ftprintf(stdout, _T("    Allocated Size      : %ls\n"), Number);
    }
    if (Stream->ExtentInformationOffset && FSUTIL_INSIDE(Buffer, Offset + Stream->ExtentInformationOffset, 12, Size))
        _ftprintf(stdout, _T("    Extents             : %lu Extents\n"), *(const ULONG *)(Buffer + Offset + Stream->ExtentInformationOffset + 8));
}

static void
PrintLayoutFile(const BYTE *Buffer, DWORD Size, DWORD Offset)
{
    const FSUTIL_LAYOUT_FILE *File = (const FSUTIL_LAYOUT_FILE *)(Buffer + Offset);
    DWORD Next;
    unsigned Guard;

    _ftprintf(stdout, _T("\n********* File 0x%016I64x *********\n"), File->FileReferenceNumber);
    _ftprintf(stdout, _T("File reference number   : 0x%016I64x\n"), File->FileReferenceNumber);
    PrintBits(_T("File attributes         "), File->FileAttributes, FsutilFileAttributeNames);
    _ftprintf(stdout, _T("File entry flags        : 0x%08lx\n"), File->Flags);

    /* Names in record order: both namespaces, the long name, the short name, or another hard link */
    for (Next = File->FirstNameOffset ? Offset + File->FirstNameOffset : 0, Guard = 0;
         Next && Guard < 4096 && FSUTIL_INSIDE(Buffer, Next, FIELD_OFFSET(FSUTIL_LAYOUT_NAME, FileName), Size);
         Guard++)
    {
        const FSUTIL_LAYOUT_NAME *Name = (const FSUTIL_LAYOUT_NAME *)(Buffer + Next);
        static const TCHAR *Kinds[] = { _T("HLINK Name   "), _T("NTFS Name    "), _T("DOS Name     "), _T("NTFS+DOS Name") };
        DWORD Chars = FSUTIL_INSIDE(Buffer, Next + FIELD_OFFSET(FSUTIL_LAYOUT_NAME, FileName), Name->FileNameLength, Size) ?
                      Name->FileNameLength / sizeof(WCHAR) : 0;

        _ftprintf(stdout, _T("Link (ParentID: Name)   : 0x%016I64x: %s: %.*ls\n"), Name->ParentFileReferenceNumber,
                  Kinds[Name->Flags & 3], (int)Chars, Name->FileName);
        Next = Name->NextNameOffset ? Next + Name->NextNameOffset : 0;
    }

    /* Times, the change journal and the owner, from the extra information */
    if (File->ExtraInfoOffset && FSUTIL_INSIDE(Buffer, Offset + File->ExtraInfoOffset, 60, Size))
    {
        const BYTE *Info = Buffer + Offset + File->ExtraInfoOffset;
        WCHAR Number[32];

        PrintTime(_T("Creation Time"), *(const LONGLONG *)(Info + 0));
        PrintTime(_T("Last Access Time"), *(const LONGLONG *)(Info + 8));
        PrintTime(_T("Last Write Time"), *(const LONGLONG *)(Info + 16));
        PrintTime(_T("Change Time"), *(const LONGLONG *)(Info + 24));
        FormatThousands(*(const ULONGLONG *)(Info + 48), Number, ARRAYSIZE(Number));
        _ftprintf(stdout, _T("LastUsn                 : %ls\n"), Number);
        _ftprintf(stdout, _T("OwnerId                 : %lu\n"), *(const ULONG *)(Info + 40));
        _ftprintf(stdout, _T("SecurityId              : %lu\n"), *(const ULONG *)(Info + 44));
        _ftprintf(stdout, _T("StorageReserveId        : %lu\n"), *(const ULONG *)(Info + 56));
    }

    for (Next = File->FirstStreamOffset ? Offset + File->FirstStreamOffset : 0, Guard = 0;
         Next && Guard < 4096 && FSUTIL_INSIDE(Buffer, Next, FIELD_OFFSET(FSUTIL_LAYOUT_STREAM, StreamIdentifier), Size);
         Guard++)
    {
        PrintLayoutStream(Buffer, Size, Next);
        Next = ((const FSUTIL_LAYOUT_STREAM *)(Buffer + Next))->NextStreamOffset ?
               Next + ((const FSUTIL_LAYOUT_STREAM *)(Buffer + Next))->NextStreamOffset : 0;
    }
}

/* Everything the file system keeps about one file: names, times, owner, and each stream */
static int
LayoutMain(int argc, const TCHAR *argv[])
{
    static DECLSPEC_ALIGN(8) BYTE Output[64 * 1024];
    FSUTIL_LAYOUT_INPUT Input;
    BY_HANDLE_FILE_INFORMATION Info;
    TCHAR Full[MAX_PATH], Root[MAX_PATH], Device[MAX_PATH];
    const TCHAR *Path;
    HANDLE File, Volume;
    size_t DeviceChars;
    DWORD Returned;
    const FSUTIL_LAYOUT_OUTPUT *Header = (const FSUTIL_LAYOUT_OUTPUT *)Output;

    if (argc < 2)
    {
        _ftprintf(stdout, _T("Usage  : fsutil file layout [options] <filename>\n\n")
                          _T("Options:\n")
                          _T("   /v   Verbose mode - displays attribute buffer hex dump for $EA and\n")
                          _T("        $REPARSE_POINT.\n\n")
                          _T(" Eg: fsutil file layout C:\\testfile.txt\n")
                          _T("     fsutil file layout /v C:\\testfile.txt\n"));
        return argc == 1 ? 0 : 1;
    }
    /* Options come before the file name */
    if (argc == 3 && !_tcsicmp(argv[1], _T("/v")))
        Path = argv[2];
    else if (argc == 2)
        Path = argv[1];
    else
        return LayoutMain(0, argv);

    /* As on Windows 11, a volume root typed with its separator is refused; a bare drive names the current directory */
    if (!GetFullPathName(Path, ARRAYSIZE(Full), Full, NULL) || !GetVolumePathName(Full, Root, ARRAYSIZE(Root)))
        return LastError();
    if (!_tcsicmp(Path, Root))
    {
        PrintErrorMessage(ERROR_INVALID_NAME);
        return 1;
    }
    File = OpenTarget(Path, FILE_READ_ATTRIBUTES | SYNCHRONIZE, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT);
    if (File == INVALID_HANDLE_VALUE)
        return 1;
    if (!GetFileInformationByHandle(File, &Info))
    {
        DWORD Error = GetLastError();

        CloseHandle(File);
        PrintErrorMessage(Error);
        return 1;
    }
    CloseHandle(File);

    /* The query goes to the volume that holds the file, also when it is mounted in a folder */
    if (!GetVolumeNameForVolumeMountPoint(Root, Device, ARRAYSIZE(Device)))
        return LastError();
    DeviceChars = _tcslen(Device);
    if (DeviceChars && Device[DeviceChars - 1] == _T('\\'))
        Device[DeviceChars - 1] = _T('\0');
    Volume = OpenTarget(Device, GENERIC_READ, 0);
    if (Volume == INVALID_HANDLE_VALUE)
        return 1;
    ZeroMemory(&Input, sizeof(Input));
    Input.FilterEntryCount = 1;
    Input.Flags = FSUTIL_LAYOUT_SELECTION;
    Input.FilterType = FSUTIL_LAYOUT_FILTER_FILEID;
    Input.Start = Input.End = ((ULONGLONG)Info.nFileIndexHigh << 32) | Info.nFileIndexLow;
    if (!DeviceIoControl(Volume, FSCTL_QUERY_FILE_LAYOUT, &Input, sizeof(Input), Output, sizeof(Output), &Returned, NULL))
    {
        DWORD Error = GetLastError();

        CloseHandle(Volume);
        PrintErrorMessage(Error);
        return 1;
    }
    CloseHandle(Volume);
    if (Returned >= sizeof(*Header) && Header->FileEntryCount &&
        FSUTIL_INSIDE(Output, Header->FirstFileOffset, sizeof(FSUTIL_LAYOUT_FILE), Returned))
    {
        PrintLayoutFile(Output, Returned, Header->FirstFileOffset);
    }
    return 0;
}

typedef BOOL (WINAPI *FSUTIL_QUERY_IMAGE_NAME)(HANDLE, DWORD, LPWSTR, PDWORD);

/* The full Win32 path of a process image, or an empty string when the process cannot be opened */
static void
ProcessImagePath(DWORD ProcessId, WCHAR *Path, DWORD Chars)
{
    static FSUTIL_QUERY_IMAGE_NAME QueryImageName;
    HANDLE Process;
    DWORD Length = Chars;

    Path[0] = 0;
    if (!QueryImageName)
        QueryImageName = (FSUTIL_QUERY_IMAGE_NAME)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "QueryFullProcessImageNameW");
    if (!QueryImageName)
        return;
    Process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, ProcessId);
    if (!Process)
        return;
    if (!QueryImageName(Process, 0, Path, &Length))
        Path[0] = 0;
    CloseHandle(Process);
}

/* The processes holding the file open; the file system leaves out the handle the query comes through */
static int
QueryProcessesUsingMain(int argc, const TCHAR *argv[])
{
    FSUTIL_PROCESS_IDS_USING_FILE *List = NULL;
    ULONG Length = FIELD_OFFSET(FSUTIL_PROCESS_IDS_USING_FILE, ProcessIdList) + 64 * sizeof(ULONG_PTR);
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status;
    HANDLE Handle;
    BOOL Csv = FALSE;
    ULONG i, Tries;

    if (argc > 1 && !_tcsicmp(argv[1], _T("/C")))
    {
        Csv = TRUE;
        argc--;
        argv++;
    }
    if (argc < 2 || !_tcscmp(argv[1], _T("/?")))
    {
        _ftprintf(stdout, _T("Usage: fsutil file queryProcessesUsing [/C] <file/directory name>\n\n")
                          _T("<Flags>\n")
                          _T("  /C : Output in CSV format\n\n")
                          _T("Eg: fsutil file queryProcessesUsing /C c:\\foo.txt\n"));
        return 1;
    }

    Handle = OpenTarget(argv[1], FILE_READ_ATTRIBUTES, FILE_FLAG_BACKUP_SEMANTICS);
    if (Handle == INVALID_HANDLE_VALUE)
        return 1;
    /* Grow the list to the length the file system asks for; processes may come and go meanwhile */
    for (Tries = 0; Tries < 8; Tries++)
    {
        List = HeapAlloc(GetProcessHeap(), 0, Length);
        if (!List)
        {
            Status = STATUS_NO_MEMORY;
            break;
        }
        Status = NtQueryInformationFile(Handle, &Iosb, List, Length, FileProcessIdsUsingFileInfoClass);
        if (Status != STATUS_INFO_LENGTH_MISMATCH)
            break;
        HeapFree(GetProcessHeap(), 0, List);
        List = NULL;
        Length = max(Length * 2, (ULONG)Iosb.Information + 16 * sizeof(ULONG_PTR));
    }
    CloseHandle(Handle);
    if (!NT_SUCCESS(Status))
    {
        if (List)
            HeapFree(GetProcessHeap(), 0, List);
        return StatusError(Status);
    }

    if (List->NumberOfProcessIdsInList == 0)
    {
        _ftprintf(stdout, _T("\"%s\" is not found to be opened by any processes.\n"), argv[1]);
    }
    else
    {
        ULONG Count = min(List->NumberOfProcessIdsInList,
                          (Length - FIELD_OFFSET(FSUTIL_PROCESS_IDS_USING_FILE, ProcessIdList)) / sizeof(ULONG_PTR));
        WCHAR Path[MAX_PATH];

        if (Csv)
            _ftprintf(stdout, _T("PID,Image Path\n"));
        else
            _ftprintf(stdout, _T("\"%s\" is opened by the following process(es):\n         PID  Image Path\n"), argv[1]);
        for (i = 0; i < Count; i++)
        {
            DWORD Pid = (DWORD)List->ProcessIdList[i];

            ProcessImagePath(Pid, Path, ARRAYSIZE(Path));
            if (Csv)
                _ftprintf(stdout, _T("%lu,%ls\n"), Pid, Path);
            else
                _ftprintf(stdout, _T("%12lu  %ls\n"), Pid, Path);
        }
    }
    HeapFree(GetProcessHeap(), 0, List);
    return 0;
}

/* Strictly sequential files exist only on ReFS, which Orosi does not mount */
static int
SetStrictlySequentialMain(int argc, const TCHAR *argv[])
{
    if (argc < 2)
        return Usage(_T("setStrictlySequential <filename>"), _T("setStrictlySequential C:\\testfile.txt"), 0);
    _ftprintf(stdout, _T("A local REFS volume is required for this operation.\n"));
    return 1;
}

static int
QueryAllocRangesMain(int argc, const TCHAR *argv[])
{
    FILE_ALLOCATED_RANGE_BUFFER Query, Ranges[64];
    ULONGLONG Offset, Length;
    DWORD Returned, Error, Index = 0, Flags;
    TCHAR Text[24];
    HANDLE Handle;

    if (TakeReparseSwitch(&argc, &argv, &Flags) < 4)
        return Usage(_T("queryAllocRanges [/R] offset=<val> length=<val> <filename>"),
                     _T("queryAllocRanges offset=1024 length=64 C:\\testfile.txt"), 0);
    if (!ParseNamedNumber(argv[1], _T("offset"), &Offset) || !ParseNamedNumber(argv[2], _T("length"), &Length) ||
        Offset > (ULONGLONG)MAXLONGLONG || Length > (ULONGLONG)MAXLONGLONG - Offset)
        return Usage(_T("queryAllocRanges [/R] offset=<val> length=<val> <filename>"),
                     _T("queryAllocRanges offset=1024 length=64 C:\\testfile.txt"), 1);

    Handle = OpenTarget(argv[3], GENERIC_READ, Flags);
    if (Handle == INVALID_HANDLE_VALUE)
        return 1;

    Query.FileOffset.QuadPart = (LONGLONG)Offset;
    Query.Length.QuadPart = (LONGLONG)Length;
    for (;;)
    {
        BOOL Ok = DeviceIoControl(Handle, FSCTL_QUERY_ALLOCATED_RANGES, &Query, sizeof(Query),
                                  Ranges, sizeof(Ranges), &Returned, NULL);
        DWORD Count = Returned / sizeof(Ranges[0]);

        Error = Ok ? ERROR_SUCCESS : GetLastError();
        if (!Ok && Error != ERROR_MORE_DATA)
            break;

        for (DWORD i = 0; i < Count; i++)
        {
            _stprintf(Text, _T("0x%I64x"), Ranges[i].FileOffset.QuadPart);
            _ftprintf(stdout, _T("Allocated range[%lu]: Offset: %-11s Length: 0x%I64x\n"),
                      Index++, Text, Ranges[i].Length.QuadPart);
        }
        if (Error != ERROR_MORE_DATA || !Count)
            break;

        /* Continue after the last range returned */
        Length -= (ULONGLONG)(Ranges[Count - 1].FileOffset.QuadPart + Ranges[Count - 1].Length.QuadPart -
                              Query.FileOffset.QuadPart);
        Query.FileOffset.QuadPart = Ranges[Count - 1].FileOffset.QuadPart + Ranges[Count - 1].Length.QuadPart;
        Query.Length.QuadPart = (LONGLONG)Length;
    }
    CloseHandle(Handle);

    if (Error != ERROR_SUCCESS && Error != ERROR_MORE_DATA)
    {
        PrintErrorMessage(Error);
        return 1;
    }
    return 0;
}

static int
QueryValidDataMain(int argc, const TCHAR *argv[])
{
    BYTE Buffer[sizeof(FSUTIL_FILE_REGION_OUTPUT) + 63 * sizeof(FSUTIL_FILE_REGION_INFO)];
    FSUTIL_FILE_REGION_OUTPUT *Regions = (FSUTIL_FILE_REGION_OUTPUT *)Buffer;
    FSUTIL_FILE_REGION_INPUT Query;
    LARGE_INTEGER Size;
    LONGLONG Valid = 0;
    DWORD Returned = 0, Flags;
    BOOL Detailed = FALSE;
    HANDLE Handle;

    TakeReparseSwitch(&argc, &argv, &Flags);
    if (argc > 1 && !_tcsicmp(argv[1], _T("/D")))
    {
        Detailed = TRUE;
        argc--;
        argv++;
    }
    if (argc < 2 || argv[1][0] == _T('/') || argv[1][0] == _T('-'))
        return Usage(_T("queryValidData [/R] [/D] <filename>"), _T("queryValidData C:\\testfile.txt"),
                     argc < 2 ? 0 : 1);

    Handle = OpenTarget(argv[1], GENERIC_READ, Flags);
    if (Handle == INVALID_HANDLE_VALUE)
        return 1;
    if (!GetFileSizeEx(Handle, &Size))
    {
        CloseHandle(Handle);
        return LastError();
    }

    Query.FileOffset = 0;
    Query.Length = Size.QuadPart;
    Query.DesiredUsage = FILE_REGION_USAGE_VALID_CACHED_DATA;
    Query.Reserved = 0;
    if (Size.QuadPart &&
        !DeviceIoControl(Handle, FSCTL_QUERY_FILE_REGIONS, &Query, sizeof(Query), Regions, sizeof(Buffer), &Returned, NULL) &&
        GetLastError() != ERROR_MORE_DATA)
    {
        CloseHandle(Handle);
        return LastError();
    }
    CloseHandle(Handle);

    /* The valid data runs from offset 0 to the end of the first valid region */
    if (Size.QuadPart)
    {
        /* Only the entries actually returned are valid */
        ULONG Count = 0;

        if (Returned >= FIELD_OFFSET(FSUTIL_FILE_REGION_OUTPUT, Region))
            Count = min(Regions->RegionEntryCount,
                        (Returned - FIELD_OFFSET(FSUTIL_FILE_REGION_OUTPUT, Region)) / sizeof(FSUTIL_FILE_REGION_INFO));
        for (ULONG i = 0; i < Count; i++)
        {
            if (Detailed)
                _ftprintf(stdout, _T("Region[%lu]: Offset: 0x%I64x Length: 0x%I64x Usage: 0x%lx\n"), i,
                          Regions->Region[i].FileOffset, Regions->Region[i].Length, Regions->Region[i].Usage);
            if ((Regions->Region[i].Usage & FILE_REGION_USAGE_VALID_CACHED_DATA) && Regions->Region[i].FileOffset == Valid)
                Valid += Regions->Region[i].Length;
        }
    }

    _ftprintf(stdout, _T("Valid Data Length is 0x%I64x (%I64u)\n"), Valid, Valid);
    return 0;
}

static int
SetValidDataMain(int argc, const TCHAR *argv[])
{
    ULONGLONG Length;
    HANDLE Handle;

    if (argc < 3)
        return Usage(_T("setValidData <filename> <datalength>"), _T("setValidData C:\\testfile.txt 4096"), 0);
    if (!ParseSigned64(argv[2], &Length))
        return Usage(_T("setValidData <filename> <datalength>"), _T("setValidData C:\\testfile.txt 4096"), 1);

    /* SetFileValidData needs SeManageVolumePrivilege; it fails with the real error without it */
    EnablePrivilege(SE_MANAGE_VOLUME_NAME);

    Handle = OpenTarget(argv[1], GENERIC_WRITE, 0);
    if (Handle == INVALID_HANDLE_VALUE)
        return 1;
    if (!SetFileValidData(Handle, (LONGLONG)Length))
    {
        CloseHandle(Handle);
        return LastError();
    }
    CloseHandle(Handle);

    _ftprintf(stdout, _T("Valid data length is changed\n"));
    return 0;
}

static int
SetZeroDataMain(int argc, const TCHAR *argv[])
{
    FSUTIL_FILE_ZERO_DATA_INFORMATION Zero;
    ULONGLONG Offset, Length;
    DWORD Returned;
    HANDLE Handle;

    if (argc < 4)
        return Usage(_T("setZeroData offset=<val> length=<val> <filename>"),
                     _T("setZeroData offset=100 length=150 C:\\testfile.txt"), 0);
    if (!ParseNamedNumber(argv[1], _T("offset"), &Offset) || !ParseNamedNumber(argv[2], _T("length"), &Length) ||
        Offset > (ULONGLONG)MAXLONGLONG || Length > (ULONGLONG)MAXLONGLONG)
        return Usage(_T("setZeroData offset=<val> length=<val> <filename>"),
                     _T("setZeroData offset=100 length=150 C:\\testfile.txt"), 1);
    if (Offset + Length > (ULONGLONG)MAXLONGLONG)
    {
        PrintErrorMessage(ERROR_INVALID_PARAMETER);
        return 1;
    }

    Handle = OpenTarget(argv[3], GENERIC_WRITE, 0);
    if (Handle == INVALID_HANDLE_VALUE)
        return 1;

    Zero.FileOffset.QuadPart = (LONGLONG)Offset;
    Zero.BeyondFinalZero.QuadPart = (LONGLONG)(Offset + Length);
    if (!DeviceIoControl(Handle, FSCTL_SET_ZERO_DATA, &Zero, sizeof(Zero), NULL, 0, &Returned, NULL))
    {
        CloseHandle(Handle);
        return LastError();
    }
    CloseHandle(Handle);

    _ftprintf(stdout, _T("Zero data is changed\n"));
    return 0;
}

static int
SetShortNameMain(int argc, const TCHAR *argv[])
{
    HANDLE Handle;

    if (argc < 3)
        return Usage(_T("setShortName <filename> <shortname>"), _T("setShortName C:\\testfile.txt testfile"), 0);

    /* SetFileShortName needs SeRestorePrivilege and a backup-semantics handle */
    EnablePrivilege(SE_RESTORE_NAME);

    Handle = OpenTarget(argv[1], GENERIC_ALL, FILE_FLAG_BACKUP_SEMANTICS);
    if (Handle == INVALID_HANDLE_VALUE)
        return 1;
    if (!SetFileShortName(Handle, argv[2]))
    {
        CloseHandle(Handle);
        return LastError();
    }
    CloseHandle(Handle);

    _ftprintf(stdout, _T("Successfully set the short name %s for the file %s.\n"), argv[2], argv[1]);
    return 0;
}

static int
QueryEaMain(int argc, const TCHAR *argv[])
{
    static BYTE Buffer[65536];
    FSUTIL_FULL_EA_INFORMATION *Ea = (FSUTIL_FULL_EA_INFORMATION *)Buffer;
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status;
    HANDLE Handle;
    DWORD Flags;

    if (TakeReparseSwitch(&argc, &argv, &Flags) < 2)
        return Usage(_T("queryEA [/R] <filename>"), _T("queryEA C:\\testfile.txt"), 0);

    Handle = OpenTarget(argv[1], FILE_READ_EA, Flags);
    if (Handle == INVALID_HANDLE_VALUE)
        return 1;

    Status = NtQueryEaFile(Handle, &Iosb, Buffer, sizeof(Buffer), FALSE, NULL, 0, NULL, TRUE);
    CloseHandle(Handle);
    if (Status == STATUS_NO_EAS_ON_FILE || Status == STATUS_NO_MORE_EAS ||
        (Status == STATUS_BUFFER_OVERFLOW && Iosb.Information == 0))
    {
        _ftprintf(stdout, _T("\nThe file %s does not have Extended Attributes (EAs).\n"), argv[1]);
        return 0;
    }
    /* On overflow the buffer still holds the complete entries that fit */
    if (!NT_SUCCESS(Status) && Status != STATUS_BUFFER_OVERFLOW)
        return StatusError(Status);

    _ftprintf(stdout, _T("\nExtended Attributes (EA) information for file %s:\n"), argv[1]);
    for (;;)
    {
        _ftprintf(stdout, _T("\nEa Buffer Offset: 0x%Ix\nEa Name: %.*hs\nEa Flags: 0x%x\nEa Value Length: 0x%x\n"),
                  (SIZE_T)((PBYTE)Ea - Buffer), Ea->EaNameLength, Ea->EaName, Ea->Flags, Ea->EaValueLength);
        if (!Ea->NextEntryOffset)
            break;
        Ea = (FSUTIL_FULL_EA_INFORMATION *)((PBYTE)Ea + Ea->NextEntryOffset);
    }
    return 0;
}

static int
PrintCaseSensitivity(const TCHAR *Directory, HANDLE Handle)
{
    IO_STATUS_BLOCK Iosb;
    ULONG CaseFlags = 0;
    NTSTATUS Status;

    Status = NtQueryInformationFile(Handle, &Iosb, &CaseFlags, sizeof(CaseFlags), FileCaseSensitiveInfoClass);
    if (!NT_SUCCESS(Status))
        return StatusError(Status);

    _ftprintf(stdout, _T("Case sensitive attribute on directory %s is %s.\n"), Directory,
              (CaseFlags & FILE_CS_FLAG_CASE_SENSITIVE_DIR) ? _T("enabled") : _T("disabled"));
    return 0;
}

static int
QueryCaseSensitiveInfoMain(int argc, const TCHAR *argv[])
{
    HANDLE Handle;
    int Result;

    if (argc < 2)
        return Usage(_T("queryCaseSensitiveInfo <directory path>"), _T("queryCaseSensitiveInfo C:\\testdir"), 0);

    Handle = OpenTarget(argv[1], FILE_READ_ATTRIBUTES, FILE_FLAG_BACKUP_SEMANTICS);
    if (Handle == INVALID_HANDLE_VALUE)
        return 1;
    Result = PrintCaseSensitivity(argv[1], Handle);
    CloseHandle(Handle);
    return Result;
}

static int
SetCaseSensitiveInfoMain(int argc, const TCHAR *argv[])
{
    IO_STATUS_BLOCK Iosb;
    ULONG CaseFlags;
    NTSTATUS Status;
    HANDLE Handle;
    int Result;

    if (argc < 2)
        return Usage(_T("setCaseSensitiveInfo <directory path> [enable | disable]"),
                     _T("setCaseSensitiveInfo C:\\testdir enable"), 0);
    if (argc > 2 && _tcsicmp(argv[2], _T("enable")) && _tcsicmp(argv[2], _T("disable")))
        return Usage(_T("setCaseSensitiveInfo <directory path> [enable | disable]"),
                     _T("setCaseSensitiveInfo C:\\testdir enable"), 1);
    CaseFlags = (argc > 2 && !_tcsicmp(argv[2], _T("disable"))) ? 0 : FILE_CS_FLAG_CASE_SENSITIVE_DIR;

    Handle = OpenTarget(argv[1], FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES, FILE_FLAG_BACKUP_SEMANTICS);
    if (Handle == INVALID_HANDLE_VALUE)
        return 1;

    Status = NtSetInformationFile(Handle, &Iosb, &CaseFlags, sizeof(CaseFlags), FileCaseSensitiveInfoClass);
    if (!NT_SUCCESS(Status))
    {
        CloseHandle(Handle);
        return StatusError(Status);
    }
    Result = PrintCaseSensitivity(argv[1], Handle);
    CloseHandle(Handle);
    return Result;
}

static void
PrintUsage(const TCHAR * Command)
{
    PrintDefaultUsage(_T(" FILE "), Command, (HandlerItem *)&HandlersList,
                      (sizeof(HandlersList) / sizeof(HandlersList[0])));
}

int
FileMain(int argc, const TCHAR *argv[])
{
    return FindHandler(argc, argv, (HandlerItem *)&HandlersList,
                       (sizeof(HandlersList) / sizeof(HandlersList[0])),
                       PrintUsage);
}
