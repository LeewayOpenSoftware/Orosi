/*
 * PROJECT:     Orosi API tests
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Test for FSCTL_FIND_FILES_BY_SID
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "precomp.h"
#include <winioctl.h>
#include <sddl.h>

#ifndef FSCTL_FIND_FILES_BY_SID
#define FSCTL_FIND_FILES_BY_SID CTL_CODE(FILE_DEVICE_FILE_SYSTEM, 35, METHOD_NEITHER, FILE_ANY_ACCESS)
#endif

typedef struct { ULONG Restart; UCHAR Sid[SECURITY_MAX_SID_SIZE]; } T_FIND_INPUT;
/* FILE_FS_CONTROL_INFORMATION and its quota tracking flag, which the user-mode headers lack */
typedef struct { LARGE_INTEGER FreeSpaceStartFiltering, FreeSpaceThreshold, FreeSpaceStopFiltering, DefaultQuotaThreshold, DefaultQuotaLimit; ULONG FileSystemControlFlags; } T_FS_CONTROL;
#define T_VC_QUOTA_TRACK 0x00000001

/* FILE_NAME_INFORMATION entries, each 8-aligned */
typedef struct { ULONG FileNameLength; WCHAR FileName[1]; } T_FIND_OUTPUT;

static NTSTATUS Find(HANDLE h, T_FIND_INPUT *In, ULONG InLength, PVOID Out, ULONG OutLength, size_t *Returned)
{
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status;
    Iosb.Information = 0xDEADBEEF;
    Status = NtFsControlFile(h, NULL, NULL, NULL, &Iosb, FSCTL_FIND_FILES_BY_SID, In, InLength, Out, OutLength);
    *Returned = Iosb.Information;
    return Status;
}

/* Prints the entries and checks them against the expected names, in order */
static void CheckNames(PCSTR What, PUCHAR Buffer, size_t Returned, PCWSTR *Names, ULONG Count)
{
    size_t Offset = 0;
    ULONG Seen = 0;

    while (Offset + FIELD_OFFSET(T_FIND_OUTPUT, FileName) <= Returned)
    {
        T_FIND_OUTPUT *Entry = (T_FIND_OUTPUT *)(Buffer + Offset);
        size_t Size = (FIELD_OFFSET(T_FIND_OUTPUT, FileName) + Entry->FileNameLength + 7) & ~(size_t)7;

        trace("%s: entry @%Iu len %lu '%.*ls'\n", What, Offset, Entry->FileNameLength, (int)(Entry->FileNameLength / 2), Entry->FileName);
        if (Seen < Count)
            ok(Entry->FileNameLength == wcslen(Names[Seen]) * sizeof(WCHAR) &&
               !memcmp(Entry->FileName, Names[Seen], Entry->FileNameLength),
               "%s: entry %lu '%.*ls', expected '%ls'\n", What, Seen, (int)(Entry->FileNameLength / 2), Entry->FileName, Names[Seen]);
        Seen++;
        Offset += Size;
    }
    ok(Seen == Count, "%s: %lu entries, expected %lu\n", What, Seen, Count);
    ok(Offset == Returned, "%s: entries end at %Iu, info %Iu\n", What, Offset, Returned);
}

/* The expected status: Windows 11 answers every SID with no quota entry when the volume tracks no quotas */
#define ok_find(Status, Tracked, Expected) ok_hex(Status, (Tracked) ? (Expected) : STATUS_NO_QUOTAS_FOR_ACCOUNT)

static BOOL SetOwner(PCWSTR Path, PSID Sid)
{
    SECURITY_DESCRIPTOR Sd;
    InitializeSecurityDescriptor(&Sd, SECURITY_DESCRIPTOR_REVISION);
    SetSecurityDescriptorOwner(&Sd, Sid, FALSE);
    return SetFileSecurityW(Path, OWNER_SECURITY_INFORMATION, &Sd);
}

static HANDLE OpenDir(PCWSTR Path, DWORD Access)
{
    return CreateFileW(Path, Access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
}

START_TEST(FindFilesBySid)
{
    static UCHAR Buffer[16384];
    WCHAR Temp[MAX_PATH], Dir[MAX_PATH], Sub[MAX_PATH], A[MAX_PATH], B[MAX_PATH], C[MAX_PATH];
    UCHAR UserBuffer[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    TOKEN_USER *User = (TOKEN_USER *)UserBuffer;
    T_FIND_INPUT In;
    ULONG SidLength;
    size_t Returned;
    NTSTATUS Status;
    HANDLE Token, hDir, hFile;
    T_FS_CONTROL Control;
    IO_STATUS_BLOCK Iosb;
    BOOL Tracked;
    static PCWSTR All[] = { L"sub", L"mine.txt", L"sub\\deep.txt" }, First[] = { L"sub" }, Second[] = { L"mine.txt" };
    static PCWSTR InSub[] = { L"", L"deep.txt" };
    DWORD Length;
    LPWSTR SidText = NULL;

    OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &Token);
    ok(GetTokenInformation(Token, TokenUser, User, sizeof(UserBuffer), &Length), "TokenUser failed\n");
    CloseHandle(Token);
    SidLength = GetLengthSid(User->User.Sid);
    ConvertSidToStringSidW(User->User.Sid, &SidText);
    trace("user %ls\n", SidText ? SidText : L"?");

    GetTempPathW(MAX_PATH, Temp);
    GetLongPathNameW(Temp, Temp, MAX_PATH);
    StringCchPrintfW(Dir, MAX_PATH, L"%lsfbsid_%lu", Temp, GetCurrentProcessId());
    StringCchPrintfW(Sub, MAX_PATH, L"%ls\\sub", Dir);
    StringCchPrintfW(A, MAX_PATH, L"%ls\\mine.txt", Dir);
    StringCchPrintfW(B, MAX_PATH, L"%ls\\other.txt", Dir);
    StringCchPrintfW(C, MAX_PATH, L"%ls\\deep.txt", Sub);
    CreateDirectoryW(Dir, NULL);
    CreateDirectoryW(Sub, NULL);
    CloseHandle(CreateFileW(A, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL));
    CloseHandle(CreateFileW(B, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL));
    CloseHandle(CreateFileW(C, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL));
    /* Own mine.txt, deep.txt and the sub directory; other.txt keeps the default owner */
    trace("owner set: mine %d deep %d sub %d\n", SetOwner(A, User->User.Sid), SetOwner(C, User->User.Sid), SetOwner(Sub, User->User.Sid));

    hDir = OpenDir(Dir, FILE_READ_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE);
    ok(hDir != INVALID_HANDLE_VALUE, "open dir failed: %lu\n", GetLastError());
    if (hDir == INVALID_HANDLE_VALUE) goto Cleanup;

    /* Quota tracking decides the answers; a volume that reports no quota control tracks none */
    Status = NtQueryVolumeInformationFile(hDir, &Iosb, &Control, sizeof(Control), FileFsControlInformation);
    Tracked = NT_SUCCESS(Status) && (Control.FileSystemControlFlags & T_VC_QUOTA_TRACK);
    trace("quota control: 0x%lx flags %lx, tracked %d\n", Status, NT_SUCCESS(Status) ? Control.FileSystemControlFlags : 0, Tracked);

    RtlZeroMemory(&In, sizeof(In));
    In.Restart = 1;
    RtlCopyMemory(In.Sid, User->User.Sid, SidLength);

    /* Whole answer in record order, the sub directory's file by its relative path; then the end */
    Status = Find(hDir, &In, FIELD_OFFSET(T_FIND_INPUT, Sid) + SidLength, Buffer, sizeof(Buffer), &Returned);
    trace("whole answer: 0x%lx info %Iu\n", Status, Returned);
    ok_find(Status, Tracked, STATUS_SUCCESS);
    if (Status == STATUS_SUCCESS)
        CheckNames("whole answer", Buffer, Returned, All, ARRAYSIZE(All));
    In.Restart = 0;
    Status = Find(hDir, &In, FIELD_OFFSET(T_FIND_INPUT, Sid) + SidLength, Buffer, sizeof(Buffer), &Returned);
    trace("next call: 0x%lx info %Iu\n", Status, Returned);
    ok_find(Status, Tracked, STATUS_SUCCESS);
    if (Status == STATUS_SUCCESS)
        ok(Returned == 0, "next call: info %Iu\n", Returned);

    /* Short buffers: nothing fits, then one entry per call */
    In.Restart = 1;
    Status = Find(hDir, &In, FIELD_OFFSET(T_FIND_INPUT, Sid) + SidLength, Buffer, 8, &Returned);
    trace("output 8 bytes: 0x%lx info %Iu\n", Status, Returned);
    ok_find(Status, Tracked, STATUS_BUFFER_TOO_SMALL);
    Status = Find(hDir, &In, FIELD_OFFSET(T_FIND_INPUT, Sid) + SidLength, Buffer, 24, &Returned);
    trace("output 24 bytes: 0x%lx info %Iu\n", Status, Returned);
    ok_find(Status, Tracked, STATUS_SUCCESS);
    if (Status == STATUS_SUCCESS)
        CheckNames("output 24 bytes", Buffer, Returned, First, ARRAYSIZE(First));
    In.Restart = 0;
    Status = Find(hDir, &In, FIELD_OFFSET(T_FIND_INPUT, Sid) + SidLength, Buffer, 24, &Returned);
    trace("output 24 bytes again: 0x%lx info %Iu\n", Status, Returned);
    ok_find(Status, Tracked, STATUS_SUCCESS);
    if (Status == STATUS_SUCCESS)
        CheckNames("output 24 bytes again", Buffer, Returned, Second, ARRAYSIZE(Second));

    /* Short input */
    In.Restart = 1;
    Status = Find(hDir, &In, 4, Buffer, sizeof(Buffer), &Returned);
    trace("input 4 bytes: 0x%lx info %Iu\n", Status, Returned);
    ok_find(Status, Tracked, STATUS_INVALID_USER_BUFFER);
    Status = Find(hDir, &In, FIELD_OFFSET(T_FIND_INPUT, Sid) + 8, Buffer, sizeof(Buffer), &Returned);
    trace("input cuts the SID: 0x%lx info %Iu\n", Status, Returned);
    ok_find(Status, Tracked, STATUS_INVALID_USER_BUFFER);
    CloseHandle(hDir);

    /* Other handles: without FILE_READ_DATA, a file, the sub directory */
    hDir = OpenDir(Dir, FILE_READ_ATTRIBUTES | SYNCHRONIZE);
    if (hDir != INVALID_HANDLE_VALUE)
    {
        Status = Find(hDir, &In, FIELD_OFFSET(T_FIND_INPUT, Sid) + SidLength, Buffer, sizeof(Buffer), &Returned);
        trace("dir without read data: 0x%lx info %Iu\n", Status, Returned);
        ok_find(Status, Tracked, STATUS_SUCCESS);
        if (Status == STATUS_SUCCESS)
            CheckNames("dir without read data", Buffer, Returned, All, ARRAYSIZE(All));
        CloseHandle(hDir);
    }
    hFile = CreateFileW(A, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (hFile != INVALID_HANDLE_VALUE)
    {
        Status = Find(hFile, &In, FIELD_OFFSET(T_FIND_INPUT, Sid) + SidLength, Buffer, sizeof(Buffer), &Returned);
        trace("file handle: 0x%lx info %Iu\n", Status, Returned);
        ok_hex(Status, STATUS_INVALID_PARAMETER);
        CloseHandle(hFile);
    }
    hDir = OpenDir(Sub, FILE_READ_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE);
    if (hDir != INVALID_HANDLE_VALUE)
    {
        /* The directory searched is listed too, by the empty path */
        Status = Find(hDir, &In, FIELD_OFFSET(T_FIND_INPUT, Sid) + SidLength, Buffer, sizeof(Buffer), &Returned);
        trace("sub directory: 0x%lx info %Iu\n", Status, Returned);
        ok_find(Status, Tracked, STATUS_SUCCESS);
        if (Status == STATUS_SUCCESS)
            CheckNames("sub directory", Buffer, Returned, InSub, ARRAYSIZE(InSub));
        CloseHandle(hDir);
    }

    /* Who may search: handles without data access, elevated and as a standard user (Administrators deny-only, no privileges) */
    {
        static const DWORD Access[] = { 0, FILE_READ_ATTRIBUTES, FILE_LIST_DIRECTORY };
        HANDLE hProcess, hUser = NULL;
        UCHAR AdminSid[SECURITY_MAX_SID_SIZE];
        DWORD SidSize = sizeof(AdminSid);
        SID_AND_ATTRIBUTES Deny;
        ULONG i, Pass;

        In.Restart = 1;
        RtlCopyMemory(In.Sid, User->User.Sid, SidLength);
        if (OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_IMPERSONATE, &hProcess))
        {
            if (CreateWellKnownSid(WinBuiltinAdministratorsSid, NULL, AdminSid, &SidSize))
            {
                Deny.Sid = AdminSid;
                Deny.Attributes = 0;
                if (!CreateRestrictedToken(hProcess, DISABLE_MAX_PRIVILEGE, 1, &Deny, 0, NULL, 0, NULL, &hUser))
                    hUser = NULL;
            }
            CloseHandle(hProcess);
        }
        for (Pass = 0; Pass < 2; Pass++)
        {
            PCSTR Who = Pass ? "standard user" : "elevated";

            if (Pass && !(hUser && ImpersonateLoggedOnUser(hUser)))
            {
                skip("no restricted token: %lu\n", GetLastError());
                break;
            }
            for (i = 0; i < ARRAYSIZE(Access); i++)
            {
                hDir = OpenDir(Dir, Access[i] | SYNCHRONIZE);
                if (hDir == INVALID_HANDLE_VALUE)
                {
                    trace("%s, directory access %lx: open failed %lu\n", Who, Access[i], GetLastError());
                    continue;
                }
                Status = Find(hDir, &In, FIELD_OFFSET(T_FIND_INPUT, Sid) + SidLength, Buffer, sizeof(Buffer), &Returned);
                trace("%s, directory access %lx: 0x%lx info %Iu\n", Who, Access[i], Status, Returned);
                CloseHandle(hDir);
            }
            if (Pass)
                RevertToSelf();
        }
        if (hUser)
            CloseHandle(hUser);
    }

    /* Administrators owns the directory and other.txt */
    hDir = OpenDir(Dir, FILE_READ_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE);
    if (hDir != INVALID_HANDLE_VALUE)
    {
        static SID_IDENTIFIER_AUTHORITY Nt = { SECURITY_NT_AUTHORITY };
        PSID Admins;

        if (AllocateAndInitializeSid(&Nt, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &Admins))
        {
            In.Restart = 1;
            RtlCopyMemory(In.Sid, Admins, GetLengthSid(Admins));
            Status = Find(hDir, &In, FIELD_OFFSET(T_FIND_INPUT, Sid) + GetLengthSid(Admins), Buffer, sizeof(Buffer), &Returned);
            trace("Administrators: 0x%lx info %Iu\n", Status, Returned);
            ok_find(Status, Tracked, STATUS_SUCCESS);
            if (Status == STATUS_SUCCESS)
            {
                static PCWSTR AdminNames[] = { L"", L"other.txt" };
                CheckNames("Administrators", Buffer, Returned, AdminNames, ARRAYSIZE(AdminNames));
            }
            FreeSid(Admins);
        }
        CloseHandle(hDir);
    }

Cleanup:
    DeleteFileW(C);
    DeleteFileW(B);
    DeleteFileW(A);
    RemoveDirectoryW(Sub);
    RemoveDirectoryW(Dir);
    if (SidText) LocalFree(SidText);
}
