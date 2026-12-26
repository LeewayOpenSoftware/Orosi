/*
 * PROJECT:     Orosi API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     FileFsControlInformation: the volume quota state, queried and set
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 */

#include "precomp.h"

typedef struct { LARGE_INTEGER FreeSpaceStartFiltering, FreeSpaceThreshold, FreeSpaceStopFiltering, DefaultQuotaThreshold, DefaultQuotaLimit; ULONG FileSystemControlFlags; } T_FS_CONTROL;

static HANDLE OpenPath(PCWSTR Path, DWORD Access)
{
    return CreateFileW(Path, Access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
}

static void Print(PCSTR What, NTSTATUS Status, const IO_STATUS_BLOCK *Iosb, const T_FS_CONTROL *Control)
{
    if (NT_SUCCESS(Status))
        trace("%s: 0x%lx info %lu start %I64d threshold %I64d stop %I64d default threshold %I64d default limit %I64d flags %lx\n",
              What, Status, (ULONG)Iosb->Information, Control->FreeSpaceStartFiltering.QuadPart, Control->FreeSpaceThreshold.QuadPart,
              Control->FreeSpaceStopFiltering.QuadPart, Control->DefaultQuotaThreshold.QuadPart, Control->DefaultQuotaLimit.QuadPart,
              Control->FileSystemControlFlags);
    else
        trace("%s: 0x%lx info %lu\n", What, Status, (ULONG)Iosb->Information);
}

static NTSTATUS Query(HANDLE h, PCSTR What, T_FS_CONTROL *Control, ULONG Length)
{
    IO_STATUS_BLOCK Iosb = { 0 };
    NTSTATUS Status;

    memset(Control, 0xCC, sizeof(*Control));
    Status = NtQueryVolumeInformationFile(h, &Iosb, Control, Length, FileFsControlInformation);
    Print(What, Status, &Iosb, Control);
    return Status;
}

/*
 * Handles that are not the volume: a file of the volume opened for writing and the root opened for
 * writing. Each sets the quota state back to Saved (or to what it reads, without a volume handle) and the
 * label to its current value, so nothing changes if a set is allowed. Runs without a volume handle too,
 * which is what a standard user has.
 */
static void OtherHandles(PCWSTR Root, T_FS_CONTROL Saved, BOOLEAN HaveSaved, HANDLE hRw)
{
    static const struct { PCSTR Name; BOOLEAN IsFile; DWORD Access; } Others[] =
    {
        { "temp file read write", TRUE, GENERIC_READ | GENERIC_WRITE },
        { "root write data", FALSE, FILE_WRITE_DATA | FILE_READ_ATTRIBUTES },
        { "root generic read write", FALSE, GENERIC_READ | GENERIC_WRITE },
    };
    WCHAR Temp[MAX_PATH], File[MAX_PATH], Label[MAX_PATH + 1] = L"";
    UCHAR LabelBuffer[sizeof(FILE_FS_LABEL_INFORMATION) + MAX_PATH * sizeof(WCHAR)];
    PFILE_FS_LABEL_INFORMATION LabelInfo = (PFILE_FS_LABEL_INFORMATION)LabelBuffer;
    CHAR Name[64];
    ULONG LabelLength, i;
    T_FS_CONTROL Control;
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status;
    HANDLE h;

    if (!GetTempPathW(ARRAYSIZE(Temp), Temp) || towupper(Temp[0]) != towupper(Root[0]))
        StringCchCopyW(Temp, ARRAYSIZE(Temp), Root);
    StringCchPrintfW(File, ARRAYSIZE(File), L"%sfsci-probe.tmp", Temp);
    GetVolumeInformationW(Root, Label, ARRAYSIZE(Label), NULL, NULL, NULL, NULL, 0);
    LabelInfo->VolumeLabelLength = (ULONG)(wcslen(Label) * sizeof(WCHAR));
    RtlCopyMemory(LabelInfo->VolumeLabel, Label, LabelInfo->VolumeLabelLength);
    /* The label buffer is never shorter than the structure, also for an empty label */
    LabelLength = max(FIELD_OFFSET(FILE_FS_LABEL_INFORMATION, VolumeLabel) + LabelInfo->VolumeLabelLength,
                      (ULONG)sizeof(FILE_FS_LABEL_INFORMATION));

    for (i = 0; i < ARRAYSIZE(Others); i++)
    {
        h = Others[i].IsFile ?
            CreateFileW(File, Others[i].Access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                        CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL) :
            OpenPath(Root, Others[i].Access);
        if (h == INVALID_HANDLE_VALUE)
        {
            trace("%s: open failed %lu\n", Others[i].Name, GetLastError());
            continue;
        }
        StringCchPrintfA(Name, sizeof(Name), "query through %s", Others[i].Name);
        Query(h, Name, &Control, sizeof(Control));
        /* The saved state again: harmless if the set is allowed */
        if (!HaveSaved && NT_SUCCESS(Query(h, "saved through the handle", &Saved, sizeof(Saved))))
            HaveSaved = TRUE;
        if (!HaveSaved)
            Saved = Control;
        Control = Saved;
        Status = NtSetVolumeInformationFile(h, &Iosb, &Control, sizeof(Control), FileFsControlInformation);
        trace("set through %s: 0x%lx\n", Others[i].Name, Status);
        /* Windows 11: the quota settings change only through the volume */
        ok(Status == STATUS_ACCESS_DENIED, "set through %s: 0x%lx\n", Others[i].Name, Status);
        Status = NtSetVolumeInformationFile(h, &Iosb, LabelInfo,
                                            LabelLength,
                                            FileFsLabelInformation);
        trace("label set through %s: 0x%lx\n", Others[i].Name, Status);
        ok(Status == STATUS_ACCESS_DENIED, "label set through %s: 0x%lx\n", Others[i].Name, Status);
        CloseHandle(h);
    }
    if (hRw == INVALID_HANDLE_VALUE)
        return;
    Status = NtSetVolumeInformationFile(hRw, &Iosb, LabelInfo,
                                        LabelLength,
                                        FileFsLabelInformation);
    trace("label set through the volume: 0x%lx\n", Status);
    ok(Status == STATUS_SUCCESS, "label set through the volume: 0x%lx\n", Status);
}

START_TEST(FsControlInformation)
{
    static const struct { PCSTR Name; DWORD Access; } Volume[] =
    {
        { "volume access 0", 0 }, { "volume access 80", FILE_READ_ATTRIBUTES }, { "volume access 1", FILE_READ_DATA },
        { "volume generic read", GENERIC_READ }, { "volume generic read write", GENERIC_READ | GENERIC_WRITE },
    };
    WCHAR Windows[MAX_PATH], Root[8], Device[8];
    T_FS_CONTROL Control, Saved;
    IO_STATUS_BLOCK Iosb;
    NTSTATUS Status;
    HANDLE h, hRw;
    ULONG i;

    GetWindowsDirectoryW(Windows, MAX_PATH);
    StringCchPrintfW(Root, ARRAYSIZE(Root), L"%c:\\", Windows[0]);
    StringCchPrintfW(Device, ARRAYSIZE(Device), L"\\\\.\\%c:", Windows[0]);

    /* Which handles answer, and what */
    for (i = 0; i < ARRAYSIZE(Volume); i++)
    {
        h = CreateFileW(Device, Volume[i].Access, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE)
        {
            trace("%s: open failed %lu\n", Volume[i].Name, GetLastError());
            continue;
        }
        Query(h, Volume[i].Name, &Control, sizeof(Control));
        CloseHandle(h);
    }
    h = OpenPath(Root, FILE_READ_ATTRIBUTES);
    ok(h != INVALID_HANDLE_VALUE, "root open failed %lu\n", GetLastError());
    if (h != INVALID_HANDLE_VALUE)
    {
        Query(h, "root directory", &Control, sizeof(Control));
        Query(h, "root directory short", &Control, sizeof(Control) - 1);
        Query(h, "root directory long", &Control, sizeof(Control) + 8);
        CloseHandle(h);
    }
    h = OpenPath(Windows, FILE_READ_ATTRIBUTES);
    if (h != INVALID_HANDLE_VALUE)
    {
        Query(h, "Windows directory", &Control, sizeof(Control));
        CloseHandle(h);
    }

    /* Setting: which handle may, then the state it leaves; the volume's own state is put back */
    hRw = CreateFileW(Device, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (hRw == INVALID_HANDLE_VALUE)
    {
        memset(&Saved, 0, sizeof(Saved));
        OtherHandles(Root, Saved, FALSE, hRw);
    }
    if (hRw == INVALID_HANDLE_VALUE)
    {
        skip("no volume handle for writing (%lu)\n", GetLastError());
        return;
    }
    Status = Query(hRw, "before set", &Saved, sizeof(Saved));
    if (!NT_SUCCESS(Status))
    {
        CloseHandle(hRw);
        return;
    }
    h = OpenPath(Root, FILE_READ_ATTRIBUTES);
    if (h != INVALID_HANDLE_VALUE)
    {
        Control = Saved;
        Status = NtSetVolumeInformationFile(h, &Iosb, &Control, sizeof(Control), FileFsControlInformation);
        trace("set through the root directory: 0x%lx\n", Status);
        CloseHandle(h);
    }
    Control = Saved;
    Status = NtSetVolumeInformationFile(hRw, &Iosb, &Control, sizeof(Control) - 1, FileFsControlInformation);
    trace("set short: 0x%lx\n", Status);
    OtherHandles(Root, Saved, TRUE, hRw);

    {
        /* Expected: the flags Windows 11 answers after each set, rebuild state (0x300) aside */
        static const struct { PCSTR Name; ULONG Flags; LONGLONG Threshold, Limit; ULONG Expected; } Sets[] =
        {
            { "set track", 0x1, -1, -1, 0x1 },
            { "set track with defaults", 0x1, 1024 * 1024, 2 * 1024 * 1024, 0x1 },
            { "set track and log", 0x31, 1024 * 1024, 2 * 1024 * 1024, 0x31 },
            { "set enforce", 0x3, 1024 * 1024, 2 * 1024 * 1024, 0x1 },
            { "set unknown flag", 0x80000001, -1, -1, 0x1 },
            { "set off", 0x0, -1, -1, 0x0 },
        };

        for (i = 0; i < ARRAYSIZE(Sets); i++)
        {
            CHAR Name[64];

            Control = Saved;
            Control.FileSystemControlFlags = Sets[i].Flags;
            Control.DefaultQuotaThreshold.QuadPart = Sets[i].Threshold;
            Control.DefaultQuotaLimit.QuadPart = Sets[i].Limit;
            Status = NtSetVolumeInformationFile(hRw, &Iosb, &Control, sizeof(Control), FileFsControlInformation);
            trace("%s: 0x%lx info %lu\n", Sets[i].Name, Status, (ULONG)Iosb.Information);
            ok(Status == STATUS_SUCCESS, "%s: 0x%lx\n", Sets[i].Name, Status);
            StringCchPrintfA(Name, sizeof(Name), "after %s", Sets[i].Name);
            if (!NT_SUCCESS(Query(hRw, Name, &Control, sizeof(Control))))
                continue;
            ok((Control.FileSystemControlFlags & ~0x300) == Sets[i].Expected, "%s: flags %lx\n", Name, Control.FileSystemControlFlags);
            ok(Control.DefaultQuotaThreshold.QuadPart == Sets[i].Threshold && Control.DefaultQuotaLimit.QuadPart == Sets[i].Limit,
               "%s: defaults %I64d %I64d\n", Name, Control.DefaultQuotaThreshold.QuadPart, Control.DefaultQuotaLimit.QuadPart);
        }
    }
    Control = Saved;
    Status = NtSetVolumeInformationFile(hRw, &Iosb, &Control, sizeof(Control), FileFsControlInformation);
    trace("restore: 0x%lx\n", Status);
    Status = Query(hRw, "after restore", &Control, sizeof(Control));
    /* Windows 11 keeps the rebuild state (0x300) that turning tracking on started */
    ok(NT_SUCCESS(Status) && (Control.FileSystemControlFlags & ~0x300) == (Saved.FileSystemControlFlags & ~0x300),
       "quota state not restored: flags %lx, was %lx\n", Control.FileSystemControlFlags, Saved.FileSystemControlFlags);
    CloseHandle(hRw);
}
