/*
 * PROJECT:     Orosi API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for FSCTL_QUERY_FILE_LAYOUT
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "precomp.h"
#include <winioctl.h>

#ifndef FSCTL_QUERY_FILE_LAYOUT
#define FSCTL_QUERY_FILE_LAYOUT CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 157, METHOD_NEITHER, FILE_ANY_ACCESS)
#endif

/* Layouts as documented for winioctl.h; local names so the test builds against any SDK */
typedef struct { ULONG FilterEntryCount, Flags, FilterType, Reserved; ULONGLONG Range[2]; } T_LAYOUT_INPUT;
typedef struct { ULONG FileEntryCount, FirstFileOffset, Flags, Reserved; } T_LAYOUT_OUTPUT;
typedef struct { ULONG Version, NextFileOffset, Flags, FileAttributes; ULONGLONG FileReferenceNumber; ULONG FirstNameOffset, FirstStreamOffset, ExtraInfoOffset, ExtraInfoLength; } T_FILE_ENTRY;
typedef struct { ULONG NextNameOffset, Flags; ULONGLONG ParentFileReferenceNumber; ULONG FileNameLength, Reserved; WCHAR FileName[1]; } T_NAME_ENTRY;
typedef struct { ULONG Version, NextStreamOffset, Flags, ExtentInformationOffset; LONGLONG AllocationSize, EndOfFile; ULONG StreamInformationOffset, AttributeTypeCode, AttributeFlags, StreamIdentifierLength; WCHAR StreamIdentifier[1]; } T_STREAM_ENTRY;
/* Flags, then RETRIEVAL_POINTERS_BUFFER aligned to 8 */
typedef struct { ULONG Flags, Pad; ULONG ExtentCount, Pad2; LONGLONG StartingVcn; struct { LONGLONG NextVcn, Lcn; } Extents[1]; } T_EXTENT_ENTRY;

#define L_RESTART   0x01
#define L_NAMES     0x02
#define L_STREAMS   0x04
#define L_EXTENTS   0x08
#define L_EXTRA     0x10
#define L_NOCLUST   0x20

static NTSTATUS Layout(HANDLE h, T_LAYOUT_INPUT *In, ULONG InLength, PVOID Out, ULONG OutLength, size_t *Returned)
{
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status;
    Iosb.Information = 0xDEADBEEF;
    Status = NtFsControlFile(h, NULL, NULL, NULL, &Iosb, FSCTL_QUERY_FILE_LAYOUT, In, InLength, Out, OutLength);
    *Returned = Iosb.Information;
    return Status;
}

static HANDLE OpenPath(PCWSTR Path, DWORD Access)
{
    return CreateFileW(Path, Access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
}

static void DumpFile(T_FILE_ENTRY *File, PUCHAR End)
{
    T_NAME_ENTRY *Name;
    T_STREAM_ENTRY *Stream;
    trace("file ref %I64x ver %lu flags %lx attr %lx name@%lu stream@%lu extra@%lu/%lu next %lu\n",
          File->FileReferenceNumber, File->Version, File->Flags, File->FileAttributes,
          File->FirstNameOffset, File->FirstStreamOffset, File->ExtraInfoOffset, File->ExtraInfoLength, File->NextFileOffset);
    for (Name = File->FirstNameOffset ? (T_NAME_ENTRY *)((PUCHAR)File + File->FirstNameOffset) : NULL;
         Name && (PUCHAR)Name < End;
         Name = Name->NextNameOffset ? (T_NAME_ENTRY *)((PUCHAR)Name + Name->NextNameOffset) : NULL)
    {
        trace("  name flags %lx parent %I64x len %lu res %lx next %lu '%.*ls'\n", Name->Flags, Name->ParentFileReferenceNumber,
              Name->FileNameLength, Name->Reserved, Name->NextNameOffset, (int)(Name->FileNameLength / 2), Name->FileName);
    }
    {
        char Flags[64] = "";
        size_t Used = 0;

        /* One line per file, so the stream flags of every file show */
        for (Stream = File->FirstStreamOffset ? (T_STREAM_ENTRY *)((PUCHAR)File + File->FirstStreamOffset) : NULL;
             Stream && (PUCHAR)Stream < End && Used + 12 < sizeof(Flags);
             Stream = Stream->NextStreamOffset ? (T_STREAM_ENTRY *)((PUCHAR)Stream + Stream->NextStreamOffset) : NULL)
        {
            Used += sprintf(Flags + Used, " %lx", Stream->Flags);
        }
        trace("record %I64u stream flags%s\n", File->FileReferenceNumber & 0xFFFFFFFFFFFFULL, Flags);
    }
    for (Stream = File->FirstStreamOffset ? (T_STREAM_ENTRY *)((PUCHAR)File + File->FirstStreamOffset) : NULL;
         Stream && (PUCHAR)Stream < End;
         Stream = Stream->NextStreamOffset ? (T_STREAM_ENTRY *)((PUCHAR)Stream + Stream->NextStreamOffset) : NULL)
    {
        trace("  stream ver %lu flags %lx ext@%lu alloc %I64d eof %I64d info@%lu type %lx aflags %lx idlen %lu next %lu '%.*ls'\n",
              Stream->Version, Stream->Flags, Stream->ExtentInformationOffset, Stream->AllocationSize, Stream->EndOfFile,
              Stream->StreamInformationOffset, Stream->AttributeTypeCode, Stream->AttributeFlags, Stream->StreamIdentifierLength,
              Stream->NextStreamOffset, (int)(Stream->StreamIdentifierLength / 2), Stream->StreamIdentifier);
        if (Stream->StreamInformationOffset)
        {
            PUCHAR Info = (PUCHAR)Stream + Stream->StreamInformationOffset;
            ULONG i;
            char Hex[3 * 32 + 1];

            for (i = 0; i < 32 && Info + i < End; i++)
                sprintf(Hex + 3 * i, "%02x ", Info[i]);
            Hex[3 * i] = 0;
            trace("    info %s\n", Hex);
        }
        if (Stream->ExtentInformationOffset)
        {
            T_EXTENT_ENTRY *Extent = (T_EXTENT_ENTRY *)((PUCHAR)Stream + Stream->ExtentInformationOffset);
            trace("    extents flags %lx count %lu startvcn %I64d first next %I64d lcn %I64d\n", Extent->Flags, Extent->ExtentCount,
                  Extent->StartingVcn, Extent->ExtentCount ? Extent->Extents[0].NextVcn : -1, Extent->ExtentCount ? Extent->Extents[0].Lcn : -1);
        }
    }
}

/* Checks records 0 to 5 against the layout Windows 11 gives */
static void CheckMetadataFiles(T_FILE_ENTRY *File, PUCHAR End)
{
    for (; File && (PUCHAR)File < End; File = File->NextFileOffset ? (T_FILE_ENTRY *)((PUCHAR)File + File->NextFileOffset) : NULL)
    {
        ULONGLONG Record = File->FileReferenceNumber & 0xFFFFFFFFFFFFULL;
        T_STREAM_ENTRY *Stream;

        ok(File->NextFileOffset % 8 == 0, "record %I64u: next %lu not 8-aligned\n", Record, File->NextFileOffset);
        /* The names, then the extra information, then the streams */
        ok(File->FirstNameOffset == 40, "record %I64u: names at %lu\n", Record, File->FirstNameOffset);
        ok(File->ExtraInfoLength == 60, "record %I64u: extra length %lu\n", Record, File->ExtraInfoLength);
        ok(File->FirstNameOffset < File->ExtraInfoOffset && File->ExtraInfoOffset < File->FirstStreamOffset,
           "record %I64u: name@%lu extra@%lu stream@%lu\n", Record, File->FirstNameOffset, File->ExtraInfoOffset, File->FirstStreamOffset);
        for (Stream = File->FirstStreamOffset ? (T_STREAM_ENTRY *)((PUCHAR)File + File->FirstStreamOffset) : NULL;
             Stream && (PUCHAR)Stream < End;
             Stream = Stream->NextStreamOffset ? (T_STREAM_ENTRY *)((PUCHAR)Stream + Stream->NextStreamOffset) : NULL)
        {
            /* $MFTMirr, $LogFile and $Volume are immovable; $MFT, $AttrDef and the root are not */
            BOOL Immovable = (Record >= 1 && Record <= 3);

            ok(!!(Stream->Flags & 1) == Immovable, "record %I64u type %lx: flags %lx\n", Record, Stream->AttributeTypeCode, Stream->Flags);
            ok(Stream->StreamInformationOffset == 0, "record %I64u type %lx: stream information at %lu\n",
               Record, Stream->AttributeTypeCode, Stream->StreamInformationOffset);
            /* The unnamed data stream has no identifier */
            if (Stream->AttributeTypeCode == 0x80)
                ok(Stream->StreamIdentifierLength == 0, "record %I64u: data identifier length %lu\n", Record, Stream->StreamIdentifierLength);
        }
    }
}

START_TEST(FileLayout)
{
    static UCHAR Buffer[65536];
    T_LAYOUT_INPUT In;
    T_LAYOUT_OUTPUT *Out = (T_LAYOUT_OUTPUT *)Buffer;
    WCHAR Root[MAX_PATH], Dir[MAX_PATH];
    size_t Returned;
    NTSTATUS Status;
    HANDLE hRoot, hDir, hVolume;
    ULONG Calls, Files, Dumped = 0;
    T_FILE_ENTRY *File;

    GetWindowsDirectoryW(Root, MAX_PATH);
    Root[3] = 0;
    StringCchCopyW(Dir, MAX_PATH, Root);
    StringCchCatW(Dir, MAX_PATH, L"Windows");
    trace("sizes input %u output %u file %u name %u stream %u\n", (unsigned)sizeof(T_LAYOUT_INPUT) - 16,
          (unsigned)sizeof(T_LAYOUT_OUTPUT), (unsigned)sizeof(T_FILE_ENTRY), (unsigned)FIELD_OFFSET(T_NAME_ENTRY, FileName),
          (unsigned)FIELD_OFFSET(T_STREAM_ENTRY, StreamIdentifier));

    /* Windows 11 answers the layout on a volume handle only; hRoot is that handle */
    {
        WCHAR Volume[] = L"\\\\.\\C:";
        Volume[4] = Root[0];
        hRoot = CreateFileW(Volume, FILE_READ_DATA | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    }
    if (hRoot == INVALID_HANDLE_VALUE)
    {
        skip("volume open failed: %lu (needs an administrator)\n", GetLastError());
        return;
    }

    /* Short input and output buffers */
    RtlZeroMemory(&In, sizeof(In));
    In.Flags = L_RESTART | L_NAMES;
    Status = Layout(hRoot, &In, 8, Buffer, sizeof(Buffer), &Returned);
    trace("input 8 bytes: 0x%lx info %Iu\n", Status, Returned);
    ok_hex(Status, STATUS_INVALID_PARAMETER);
    Status = Layout(hRoot, &In, 16, Buffer, sizeof(T_LAYOUT_OUTPUT), &Returned);
    trace("output 16 bytes: 0x%lx info %Iu\n", Status, Returned);
    ok_hex(Status, STATUS_BUFFER_TOO_SMALL);
    Status = Layout(hRoot, &In, 16, Buffer, 100, &Returned);
    trace("output 100 bytes: 0x%lx info %Iu count %lu\n", Status, Returned, NT_SUCCESS(Status) ? Out->FileEntryCount : 0);
    ok_hex(Status, STATUS_SUCCESS);
    ok(Returned == 88, "output 100 bytes: info %Iu\n", Returned);
    Status = Layout(hRoot, &In, 16, NULL, 0, &Returned);
    trace("no output: 0x%lx info %Iu\n", Status, Returned);
    ok_hex(Status, STATUS_INVALID_PARAMETER);

    /* Volume access: the scan needs data access to the volume or the manage volume privilege */
    {
        /* Without data access the open reaches the volume device, not the file system */
        static const DWORD Access[] = { 0, FILE_READ_ATTRIBUTES, FILE_READ_DATA, GENERIC_READ };
        WCHAR Volume[] = L"\\\\.\\C:";
        HANDLE hToken, hUser = NULL, h;
        UCHAR AdminSid[SECURITY_MAX_SID_SIZE];
        DWORD SidSize = sizeof(AdminSid);
        SID_AND_ATTRIBUTES Deny;
        ULONG i;

        Volume[4] = Root[0];
        /* Elevated, without data access: these rows decide between an access rule and a privilege rule */
        for (i = 0; i < 2; i++)
        {
            h = CreateFileW(Volume, Access[i], FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
            if (h == INVALID_HANDLE_VALUE)
            {
                trace("volume access %lx: open failed %lu\n", Access[i], GetLastError());
                continue;
            }
            Status = Layout(h, &In, 16, Buffer, sizeof(Buffer), &Returned);
            trace("volume access %lx: 0x%lx\n", Access[i], Status);
            CloseHandle(h);
        }
        /* A standard user: Administrators deny-only and no privileges */
        if (OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_IMPERSONATE, &hToken))
        {
            if (CreateWellKnownSid(WinBuiltinAdministratorsSid, NULL, AdminSid, &SidSize))
            {
                Deny.Sid = AdminSid;
                Deny.Attributes = 0;
                if (!CreateRestrictedToken(hToken, DISABLE_MAX_PRIVILEGE, 1, &Deny, 0, NULL, 0, NULL, &hUser))
                    hUser = NULL;
            }
            CloseHandle(hToken);
        }
        if (hUser && ImpersonateLoggedOnUser(hUser))
        {
            for (i = 0; i < ARRAYSIZE(Access); i++)
            {
                h = CreateFileW(Volume, Access[i], FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
                if (h == INVALID_HANDLE_VALUE)
                {
                    trace("standard user, volume access %lx: open failed %lu\n", Access[i], GetLastError());
                    /* Volume security refuses data access to a standard user */
                    if (Access[i] & (FILE_READ_DATA | GENERIC_READ))
                        ok(GetLastError() == ERROR_ACCESS_DENIED, "standard user, volume access %lx: open error %lu\n", Access[i], GetLastError());
                    continue;
                }
                ok(!(Access[i] & (FILE_READ_DATA | GENERIC_READ)), "standard user opened the volume with access %lx\n", Access[i]);
                Status = Layout(h, &In, 16, Buffer, sizeof(Buffer), &Returned);
                trace("standard user, volume access %lx: 0x%lx info %Iu\n", Access[i], Status, Returned);
                /* No layout for a standard user, whichever layer refuses it */
                ok(!NT_SUCCESS(Status), "standard user, volume access %lx: 0x%lx\n", Access[i], Status);
                CloseHandle(h);
            }
            RevertToSelf();
        }
        else
            skip("no restricted token: %lu\n", GetLastError());
        if (hUser)
            CloseHandle(hUser);
    }

    /* Directory handles, the root directory too, are refused */
    hDir = OpenPath(Dir, FILE_READ_DATA | FILE_READ_ATTRIBUTES);
    if (hDir != INVALID_HANDLE_VALUE)
    {
        Status = Layout(hDir, &In, 16, Buffer, sizeof(Buffer), &Returned);
        trace("Windows directory: 0x%lx info %Iu\n", Status, Returned);
        ok_hex(Status, STATUS_INVALID_PARAMETER);
        CloseHandle(hDir);
    }
    hVolume = OpenPath(Root, FILE_READ_DATA | FILE_READ_ATTRIBUTES);
    if (hVolume != INVALID_HANDLE_VALUE)
    {
        Status = Layout(hVolume, &In, 16, Buffer, sizeof(Buffer), &Returned);
        trace("root directory: 0x%lx info %Iu\n", Status, Returned);
        ok_hex(Status, STATUS_INVALID_PARAMETER);
        CloseHandle(hVolume);
    }
    Status = Layout(hRoot, &In, 16, Buffer, sizeof(Buffer), &Returned);
    trace("volume handle: 0x%lx info %Iu count %lu flags %lx\n", Status, Returned, NT_SUCCESS(Status) ? Out->FileEntryCount : 0,
          NT_SUCCESS(Status) ? Out->Flags : 0);
    ok_hex(Status, STATUS_SUCCESS);
    ok(Returned % 8 == 0, "volume handle: info %Iu not 8-aligned\n", Returned);

    /* Bad flags and filter type */
    In.Flags = L_RESTART | 0x80000000;
    Status = Layout(hRoot, &In, 16, Buffer, sizeof(Buffer), &Returned);
    trace("unknown flag: 0x%lx\n", Status);
    ok_hex(Status, STATUS_SUCCESS);
    In.Flags = L_RESTART | L_NAMES;
    In.FilterType = 7;
    Status = Layout(hRoot, &In, 16, Buffer, sizeof(Buffer), &Returned);
    trace("filter type 7: 0x%lx\n", Status);
    ok_hex(Status, STATUS_INVALID_PARAMETER);
    In.FilterType = 0;
    In.Flags = 0;
    Status = Layout(hRoot, &In, 16, Buffer, sizeof(Buffer), &Returned);
    trace("no flags at all: 0x%lx info %Iu count %lu\n", Status, Returned, NT_SUCCESS(Status) ? Out->FileEntryCount : 0);
    ok_hex(Status, STATUS_SUCCESS);

    /* File id filter: records 0 to 5 */
    In.Flags = L_RESTART | L_NAMES | L_STREAMS | L_EXTENTS | L_EXTRA | L_NOCLUST;
    In.FilterType = 2;
    In.FilterEntryCount = 1;
    In.Range[0] = 0;
    In.Range[1] = 5;
    Status = Layout(hRoot, &In, sizeof(In), Buffer, sizeof(Buffer), &Returned);
    trace("fileid 0-5: 0x%lx info %Iu count %lu first %lu flags %lx\n", Status, Returned,
          NT_SUCCESS(Status) ? Out->FileEntryCount : 0, NT_SUCCESS(Status) ? Out->FirstFileOffset : 0, NT_SUCCESS(Status) ? Out->Flags : 0);
    ok_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
    {
        ok_long(Out->FileEntryCount, 6);
        ok_long(Out->FirstFileOffset, 16);
        ok_long(Out->Flags, 1);
        ok(Returned % 8 == 0, "fileid 0-5: info %Iu not 8-aligned\n", Returned);
        for (File = (T_FILE_ENTRY *)(Buffer + Out->FirstFileOffset); File; File = File->NextFileOffset ? (T_FILE_ENTRY *)((PUCHAR)File + File->NextFileOffset) : NULL)
            DumpFile(File, Buffer + Returned);
        CheckMetadataFiles((T_FILE_ENTRY *)(Buffer + Out->FirstFileOffset), Buffer + Returned);
    }
    In.Flags &= ~L_RESTART;
    Status = Layout(hRoot, &In, sizeof(In), Buffer, sizeof(Buffer), &Returned);
    trace("fileid 0-5 again: 0x%lx info %Iu\n", Status, Returned);
    ok_hex(Status, STATUS_END_OF_FILE);

    /* Parsed stream information and full paths, as fsutil file layout asks: records 5 and up to 40 */
    In.Flags = L_RESTART | L_NAMES | L_STREAMS | L_EXTENTS | L_EXTRA | L_NOCLUST | 0x40 | 0x80;
    In.Range[0] = 5;
    In.Range[1] = 40;
    Status = Layout(hRoot, &In, sizeof(In), Buffer, sizeof(Buffer), &Returned);
    trace("with stream information: 0x%lx info %Iu count %lu\n", Status, Returned, NT_SUCCESS(Status) ? Out->FileEntryCount : 0);
    ok_hex(Status, STATUS_SUCCESS);
    if (NT_SUCCESS(Status))
        for (File = (T_FILE_ENTRY *)(Buffer + Out->FirstFileOffset); File; File = File->NextFileOffset ? (T_FILE_ENTRY *)((PUCHAR)File + File->NextFileOffset) : NULL)
            DumpFile(File, Buffer + Returned);

    /* Full path of one known file, asked by its file id */
    {
        WCHAR Temp[MAX_PATH], Path[MAX_PATH];
        BY_HANDLE_FILE_INFORMATION Info;
        HANDLE hFile;

        GetTempPathW(MAX_PATH, Temp);
        StringCchPrintfW(Path, MAX_PATH, L"%lsflayout_%lu.txt", Temp, GetCurrentProcessId());
        hFile = CreateFileW(Path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
        /* The temp path may hold 8.3 components; the layout reports long names */
        if (hFile != INVALID_HANDLE_VALUE)
            GetLongPathNameW(Path, Path, MAX_PATH);
        if (hFile != INVALID_HANDLE_VALUE && GetFileInformationByHandle(hFile, &Info) &&
            towupper(Path[0]) == towupper(Root[0]))
        {
            T_NAME_ENTRY *Name;

            In.Flags = L_RESTART | L_NAMES | 0x40;
            In.FilterType = 2;
            In.FilterEntryCount = 1;
            In.Range[0] = In.Range[1] = ((ULONGLONG)Info.nFileIndexHigh << 32) | Info.nFileIndexLow;
            Status = Layout(hRoot, &In, sizeof(In), Buffer, sizeof(Buffer), &Returned);
            ok_hex(Status, STATUS_SUCCESS);
            if (NT_SUCCESS(Status))
            {
                ok_long(Out->FileEntryCount, 1);
                File = (T_FILE_ENTRY *)(Buffer + Out->FirstFileOffset);
                ok(File->FirstNameOffset != 0, "no name\n");
                if (File->FirstNameOffset)
                {
                    /* Skip a separate short name; the long name carries the path to compare */
                    Name = (T_NAME_ENTRY *)((PUCHAR)File + File->FirstNameOffset);
                    while (Name->Flags == 2 && Name->NextNameOffset)
                        Name = (T_NAME_ENTRY *)((PUCHAR)Name + Name->NextNameOffset);
                    trace("full path flags %lx '%.*ls'\n", Name->Flags, (int)(Name->FileNameLength / 2), Name->FileName);
                    ok(Name->FileNameLength == (wcslen(Path) - 2) * sizeof(WCHAR) &&
                       !_wcsnicmp(Name->FileName, Path + 2, Name->FileNameLength / 2),
                       "full path '%.*ls', expected '%ls'\n", (int)(Name->FileNameLength / 2), Name->FileName, Path + 2);
                }
            }

            /* The 7-byte data stream: Windows 11 gives no parsed information for it, asked or not */
            {
                DWORD Done;
                T_STREAM_ENTRY *Stream;
                BOOL Seen = FALSE;

                WriteFile(hFile, "1234567", 7, &Done, NULL);
                FlushFileBuffers(hFile);
                In.Flags = L_RESTART | L_STREAMS | L_NOCLUST | 0x80;
                Status = Layout(hRoot, &In, sizeof(In), Buffer, sizeof(Buffer), &Returned);
                ok_hex(Status, STATUS_SUCCESS);
                File = (T_FILE_ENTRY *)(Buffer + Out->FirstFileOffset);
                for (Stream = NT_SUCCESS(Status) && File->FirstStreamOffset ? (T_STREAM_ENTRY *)((PUCHAR)File + File->FirstStreamOffset) : NULL;
                     Stream;
                     Stream = Stream->NextStreamOffset ? (T_STREAM_ENTRY *)((PUCHAR)Stream + Stream->NextStreamOffset) : NULL)
                {
                    if (Stream->AttributeTypeCode != 0x80)
                        continue;
                    Seen = TRUE;
                    trace("data stream flags %lx info@%lu eof %I64d idlen %lu\n", Stream->Flags, Stream->StreamInformationOffset,
                          Stream->EndOfFile, Stream->StreamIdentifierLength);
                    ok(!(Stream->Flags & 0x10), "data stream flags %lx\n", Stream->Flags);
                    ok(Stream->StreamInformationOffset == 0, "stream information at %lu\n", Stream->StreamInformationOffset);
                    ok(Stream->EndOfFile == 7, "data stream end of file %I64d\n", Stream->EndOfFile);
                    ok(Stream->StreamIdentifierLength == 0, "data stream identifier length %lu\n", Stream->StreamIdentifierLength);
                }
                ok(Seen, "no data stream\n");

                /* Which selection gives parsed information: each attribute-specific bit next to 0x80 */
                {
                    static const ULONG Extra[] = { 0, 0x100, 0x200, 0x400, 0x2000, 0x4000, 0x8000 };
                    ULONG k;

                    for (k = 0; k < ARRAYSIZE(Extra); k++)
                    {
                        In.Flags = L_RESTART | L_STREAMS | L_NOCLUST | 0x80 | Extra[k];
                        Status = Layout(hRoot, &In, sizeof(In), Buffer, sizeof(Buffer), &Returned);
                        File = (T_FILE_ENTRY *)(Buffer + Out->FirstFileOffset);
                        for (Stream = NT_SUCCESS(Status) && File->FirstStreamOffset ? (T_STREAM_ENTRY *)((PUCHAR)File + File->FirstStreamOffset) : NULL;
                             Stream;
                             Stream = Stream->NextStreamOffset ? (T_STREAM_ENTRY *)((PUCHAR)Stream + Stream->NextStreamOffset) : NULL)
                        {
                            PULONG Info;

                            if (Stream->AttributeTypeCode != 0x80)
                                continue;
                            Info = Stream->StreamInformationOffset ? (PULONG)((PUCHAR)Stream + Stream->StreamInformationOffset) : NULL;
                            trace("selection %lx: 0x%lx data flags %lx info@%lu %08lx %08lx %08lx %08lx %08lx %08lx\n", 0x80 | Extra[k], Status,
                                  Stream->Flags, Stream->StreamInformationOffset, Info ? Info[0] : 0, Info ? Info[1] : 0, Info ? Info[2] : 0,
                                  Info ? Info[3] : 0, Info ? Info[4] : 0, Info ? Info[5] : 0);
                            /* Only the data selection gives it: version 1, the entry length 24, then the valid data length */
                            if (Extra[k] == 0x2000)
                            {
                                ok(Stream->Flags & 0x10, "selection %lx: data flags %lx\n", 0x80 | Extra[k], Stream->Flags);
                                ok(Info && Info[0] == 1 && Info[1] == 0 && (Info[2] & 0xFFFF) == 24 && *(PULONGLONG)&Info[4] == 7,
                                   "selection %lx: no data stream information\n", 0x80 | Extra[k]);
                            }
                            else
                            {
                                ok(!(Stream->Flags & 0x10) && !Info, "selection %lx: data flags %lx info@%lu\n", 0x80 | Extra[k],
                                   Stream->Flags, Stream->StreamInformationOffset);
                            }
                        }
                        if (!NT_SUCCESS(Status))
                            trace("selection %lx: 0x%lx\n", 0x80 | Extra[k], Status);
                    }
                }
            }
        }
        else
            skip("no temp file on the system volume\n");
        if (hFile != INVALID_HANDLE_VALUE)
            CloseHandle(hFile);
    }

    /* A sparse file with a long name: its names under full paths, and the stream's attribute flags */
    {
        WCHAR Temp[MAX_PATH], Path[MAX_PATH];
        BY_HANDLE_FILE_INFORMATION Info;
        HANDLE hFile;
        DWORD Done;
        T_STREAM_ENTRY *Stream;
        T_NAME_ENTRY *Name;

        GetTempPathW(MAX_PATH, Temp);
        StringCchPrintfW(Path, MAX_PATH, L"%lsA long layout name %lu.bin", Temp, GetCurrentProcessId());
        hFile = CreateFileW(Path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
        if (hFile != INVALID_HANDLE_VALUE && GetFileInformationByHandle(hFile, &Info) &&
            towupper(Path[0]) == towupper(Root[0]) &&
            DeviceIoControl(hFile, FSCTL_SET_SPARSE, NULL, 0, NULL, 0, &Done, NULL) &&
            SetFilePointer(hFile, 1024 * 1024, NULL, FILE_BEGIN) != INVALID_SET_FILE_POINTER && SetEndOfFile(hFile))
        {
            In.Flags = L_RESTART | L_NAMES | L_STREAMS | L_NOCLUST | 0x08 | 0x40;
            In.FilterType = 2;
            In.FilterEntryCount = 1;
            In.Range[0] = In.Range[1] = ((ULONGLONG)Info.nFileIndexHigh << 32) | Info.nFileIndexLow;
            Status = Layout(hRoot, &In, sizeof(In), Buffer, sizeof(Buffer), &Returned);
            ok_hex(Status, STATUS_SUCCESS);
            if (NT_SUCCESS(Status))
            {
                File = (T_FILE_ENTRY *)(Buffer + Out->FirstFileOffset);
                for (Name = File->FirstNameOffset ? (T_NAME_ENTRY *)((PUCHAR)File + File->FirstNameOffset) : NULL; Name;
                     Name = Name->NextNameOffset ? (T_NAME_ENTRY *)((PUCHAR)Name + Name->NextNameOffset) : NULL)
                {
                    PWCHAR Last = Name->FileName;
                    ULONG i;

                    /* The directories above differ from system to system: the last component and whether a path came with it */
                    for (i = 0; i < Name->FileNameLength / 2; i++)
                        if (Name->FileName[i] == L'\\')
                            Last = &Name->FileName[i + 1];
                    trace("long name: name flags %lx path %s '%.*ls'\n", Name->Flags, Last != Name->FileName ? "yes" : "no",
                          (int)(Name->FileNameLength / 2 - (Last - Name->FileName)), Last);
                    /* Windows 11 gives the long name with its path and a separate short name bare */
                    ok((Name->Flags == 2) == (Last == Name->FileName), "long name: name flags %lx path %s\n", Name->Flags,
                       Last != Name->FileName ? "yes" : "no");
                }
                for (Stream = File->FirstStreamOffset ? (T_STREAM_ENTRY *)((PUCHAR)File + File->FirstStreamOffset) : NULL; Stream;
                     Stream = Stream->NextStreamOffset ? (T_STREAM_ENTRY *)((PUCHAR)Stream + Stream->NextStreamOffset) : NULL)
                {
                    if (Stream->AttributeTypeCode != 0x80)
                        continue;
                    trace("sparse: data flags %lx attribute flags %lx extents@%lu\n", Stream->Flags, Stream->AttributeFlags,
                          Stream->ExtentInformationOffset);
                    /* fsutil file layout on Windows 11 shows the sparse data stream as 0x200 Sparse */
                    ok(Stream->AttributeFlags == FILE_ATTRIBUTE_SPARSE_FILE, "sparse: attribute flags %lx\n", Stream->AttributeFlags);
                    ok(Stream->Flags & 0x8, "sparse: data flags %lx, no clusters expected\n", Stream->Flags);
                }
            }
            {
                static const char Data[] = "written after the extend";
                char Back[sizeof(Data)], Head[16], Zero[16] = { 0 };

                ok(SetFilePointer(hFile, 600000, NULL, FILE_BEGIN) == 600000 &&
                   WriteFile(hFile, Data, sizeof(Data), &Done, NULL) && Done == sizeof(Data) && FlushFileBuffers(hFile),
                   "sparse: write after the extend failed (%lu)\n", GetLastError());
                ok(SetFilePointer(hFile, 600000, NULL, FILE_BEGIN) == 600000 &&
                   ReadFile(hFile, Back, sizeof(Back), &Done, NULL) && Done == sizeof(Back) && !memcmp(Back, Data, sizeof(Data)),
                   "sparse: data written after the extend did not read back (%lu)\n", GetLastError());
                ok(SetFilePointer(hFile, 0, NULL, FILE_BEGIN) == 0 &&
                   ReadFile(hFile, Head, sizeof(Head), &Done, NULL) && Done == sizeof(Head) && !memcmp(Head, Zero, sizeof(Zero)),
                   "sparse: the range before the write is not zero (%lu)\n", GetLastError());
                ok(GetFileSize(hFile, NULL) == 1024 * 1024, "sparse: size %lu\n", GetFileSize(hFile, NULL));
            }
        }
        else
            skip("no sparse temp file on the system volume (%lu)\n", GetLastError());
        if (hFile != INVALID_HANDLE_VALUE)
            CloseHandle(hFile);
    }

    {
        WCHAR Temp[MAX_PATH], Path[MAX_PATH];
        USHORT Format = COMPRESSION_FORMAT_DEFAULT;
        HANDLE hFile;
        DWORD Done;

        GetTempPathW(MAX_PATH, Temp);
        StringCchPrintfW(Path, MAX_PATH, L"%lsLayout compressed %lu.bin", Temp, GetCurrentProcessId());
        hFile = CreateFileW(Path, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
        if (hFile != INVALID_HANDLE_VALUE && towupper(Path[0]) == towupper(Root[0]) &&
            DeviceIoControl(hFile, FSCTL_SET_COMPRESSION, &Format, sizeof(Format), NULL, 0, &Done, NULL))
        {
            ok(SetFilePointer(hFile, 1024 * 1024, NULL, FILE_BEGIN) == 1024 * 1024 && SetEndOfFile(hFile),
               "compressed: extending an empty file failed (%lu)\n", GetLastError());
            ok(GetFileSize(hFile, NULL) == 1024 * 1024, "compressed: size %lu\n", GetFileSize(hFile, NULL));
        }
        else
            skip("no compressed temp file on the system volume (%lu)\n", GetLastError());
        if (hFile != INVALID_HANDLE_VALUE)
            CloseHandle(hFile);
    }

    /* Whole volume, names and streams, then count */
    In.FilterType = 0;
    In.FilterEntryCount = 0;
    In.Flags = L_RESTART | L_NAMES | L_STREAMS;
    for (Calls = 0, Files = 0; Calls < 100000; Calls++)
    {
        Status = Layout(hRoot, &In, 16, Buffer, sizeof(Buffer), &Returned);
        if (!NT_SUCCESS(Status)) break;
        Files += Out->FileEntryCount;
        if (Dumped < 2)
        {
            File = (T_FILE_ENTRY *)(Buffer + Out->FirstFileOffset);
            for (; File && Dumped < 2; File = File->NextFileOffset ? (T_FILE_ENTRY *)((PUCHAR)File + File->NextFileOffset) : NULL)
                if ((File->FileReferenceNumber & 0xFFFFFFFFFFFFULL) >= 30) { DumpFile(File, Buffer + Returned); Dumped++; }
        }
        In.Flags &= ~L_RESTART;
    }
    trace("whole volume: %lu calls, %lu files, end status 0x%lx\n", Calls, Files, Status);
    ok_hex(Status, STATUS_END_OF_FILE);
    ok(Files > 16, "only %lu files\n", Files);

    CloseHandle(hRoot);
}
