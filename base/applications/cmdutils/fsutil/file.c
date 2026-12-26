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
