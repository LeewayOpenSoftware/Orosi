/*
 * PROJECT:     LiberNT Setup
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     First-boot components: table, download, verification and installation
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#include "libernt.h"

#define COBJMACROS
#include <initguid.h>
#include <objbase.h>
#include <bits.h>
#include <netlistmgr.h>
#include <wintrust.h>
#include <softpub.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <msi.h>
#include <sddl.h>

#include "oobe.h"
#include "resource.h"

#define NDEBUG
#include <debug.h>

#define APP_NO_PROGRESS_TIMEOUT 120000
#define APP_POLL_INTERVAL       250
#define APP_RETRY_DELAY         60
#define INTERNET_WAIT_LIMIT     30000
#define INTERNET_WAIT_POLL      1000

POOBE_APP OobeApps;
ULONG OobeAppCount;
BOOL OobeInstallDrivers = TRUE;

#define OOBE_DRIVERS_ROW ((LPARAM)-1)

static VOID
LoadOptionalPackages(
    _Inout_ POOBE_APP* Items,
    _Inout_ PULONG Count,
    _In_ BOOL IncludePresent);

static DWORD
PackageInstallEntry(
    _In_ PCWSTR Name,
    _In_ PCWSTR Directory,
    _In_ PCWSTR Hash);

static PCWSTR
GetArchitectureName(VOID)
{
    SYSTEM_INFO Info;

    GetNativeSystemInfo(&Info);
    switch (Info.wProcessorArchitecture)
    {
        case PROCESSOR_ARCHITECTURE_AMD64:
            return L"amd64";
        case PROCESSOR_ARCHITECTURE_ARM64:
            return L"arm64";
        case PROCESSOR_ARCHITECTURE_INTEL:
            return L"x86";
        case PROCESSOR_ARCHITECTURE_RISCV64:
            return L"riscv64";
        default:
            return L"unknown";
    }
}

static BOOL
GetInfString(
    _In_ HINF hInf,
    _In_ PCWSTR Section,
    _In_ PCWSTR Key,
    _Out_writes_(cchValue) PWSTR Value,
    _In_ DWORD cchValue)
{
    INFCONTEXT Context;

    Value[0] = UNICODE_NULL;
    return SetupFindFirstLineW(hInf, Section, Key, &Context) &&
           SetupGetStringFieldW(&Context, 1, Value, cchValue, NULL);
}

static BOOL
IsOobeAppPresent(
    _In_ HINF hInf,
    _In_ PCWSTR Section)
{
    WCHAR Path[MAX_PATH];

    return GetInfString(hInf, Section, L"Detect", Path, ARRAYSIZE(Path)) &&
           GetFileAttributesW(Path) != INVALID_FILE_ATTRIBUTES;
}

ULONG
LoadOobeApps(
    _Out_ POOBE_APP* Apps,
    _In_ BOOL IncludePresent)
{
    WCHAR Path[MAX_PATH];
    WCHAR Section[64];
    WCHAR AppSection[128];
    WCHAR Type[16];
    WCHAR Space[16];
    WCHAR Unattended[8];
    INFCONTEXT Context;
    POOBE_APP Items = NULL, NewItems;
    ULONG Count = 0;
    PWSTR Name;
    HINF hInf;
    DWORD Length;

    *Apps = NULL;

    Length = GetModuleFileNameW(NULL, Path, ARRAYSIZE(Path));
    if (Length == 0 || Length >= ARRAYSIZE(Path) || !(Name = wcsrchr(Path, L'\\')))
        return 0;
    *Name = UNICODE_NULL;
    if (FAILED(StringCchCatW(Path, ARRAYSIZE(Path), L"\\oobeapps.inf")))
        return 0;

    hInf = SetupOpenInfFileW(Path, NULL, INF_STYLE_WIN4, NULL);
    if (hInf == INVALID_HANDLE_VALUE)
    {
        LoadOptionalPackages(&Items, &Count, IncludePresent);
        *Apps = Items;
        return Count;
    }

    StringCchPrintfW(Section, ARRAYSIZE(Section), L"Apps.%s", GetArchitectureName());
    if (SetupFindFirstLineW(hInf, Section, NULL, &Context))
    {
        do
        {
            POOBE_APP App;

            if (!SetupGetStringFieldW(&Context, 0, AppSection, ARRAYSIZE(AppSection), NULL))
                continue;

            NewItems = Items ? HeapReAlloc(ProcessHeap, HEAP_ZERO_MEMORY, Items, (Count + 1) * sizeof(*Items))
                             : HeapAlloc(ProcessHeap, HEAP_ZERO_MEMORY, sizeof(*Items));
            if (!NewItems)
                break;
            Items = NewItems;
            App = &Items[Count];

            if (!GetInfString(hInf, AppSection, L"Name", App->Name, ARRAYSIZE(App->Name)) ||
                !GetInfString(hInf, AppSection, L"Url", App->Url, ARRAYSIZE(App->Url)) ||
                !GetInfString(hInf, AppSection, L"File", App->File, ARRAYSIZE(App->File)) ||
                !GetInfString(hInf, AppSection, L"Type", Type, ARRAYSIZE(Type)))
            {
                DPRINT1("Component %S in %S is incomplete\n", AppSection, Path);
                continue;
            }
            GetInfString(hInf, AppSection, L"Arguments", App->Arguments, ARRAYSIZE(App->Arguments));
            GetInfString(hInf, AppSection, L"Signer", App->Signer, ARRAYSIZE(App->Signer));
            GetInfString(hInf, AppSection, L"Sha256", App->Sha256, ARRAYSIZE(App->Sha256));
            if (GetInfString(hInf, AppSection, L"Space", Space, ARRAYSIZE(Space)))
                App->SpaceMb = wcstoul(Space, NULL, 10);
            if (GetInfString(hInf, AppSection, L"Unattended", Unattended, ARRAYSIZE(Unattended)))
                App->Unattended = (_wcsicmp(Unattended, L"yes") == 0);
            if (!App->Signer[0] && !App->Sha256[0])
            {
                DPRINT1("Component %S has neither a signer nor a hash\n", AppSection);
                continue;
            }
            App->Present = IsOobeAppPresent(hInf, AppSection);
            if (App->Present && !IncludePresent)
            {
                DPRINT("Component %S is already present\n", App->Name);
                continue;
            }

            App->Msi = (_wcsicmp(Type, L"msi") == 0);
            App->Selected = !App->Present;
            App->Result = ERROR_SUCCESS;
            Count++;
        } while (SetupFindNextLine(&Context, &Context));
    }

    SetupCloseInfFile(hInf);
    LoadOptionalPackages(&Items, &Count, IncludePresent);
    *Apps = Items;
    return Count;
}

BOOL
GetSystemDriveSpace(
    _Out_opt_ PULONGLONG TotalMb,
    _Out_ PULONGLONG FreeMb)
{
    ULARGE_INTEGER FreeBytes, TotalBytes;
    WCHAR Root[MAX_PATH];

    *FreeMb = 0;
    if (TotalMb)
        *TotalMb = 0;
    if (GetWindowsDirectoryW(Root, ARRAYSIZE(Root)) < 3)
        return FALSE;
    Root[3] = UNICODE_NULL;
    if (!GetDiskFreeSpaceExW(Root, &FreeBytes, &TotalBytes, NULL))
        return FALSE;

    *FreeMb = FreeBytes.QuadPart / (1024 * 1024);
    if (TotalMb)
        *TotalMb = TotalBytes.QuadPart / (1024 * 1024);
    return TRUE;
}

static PCWSTR
GetUrlHost(
    _In_ PCWSTR Url,
    _Out_writes_(cchHost) PWSTR Host,
    _In_ SIZE_T cchHost)
{
    PCWSTR Start = wcsstr(Url, L"://");
    PCWSTR End;

    Start = Start ? Start + 3 : Url;
    End = wcschr(Start, L'/');
    StringCchCopyNW(Host, cchHost, Start, End ? (SIZE_T)(End - Start) : wcslen(Start));
    return Host;
}

static VOID
FillAppList(
    _In_ HWND hList)
{
    LVCOLUMNW Column;
    LVITEMW Item;
    WCHAR Text[128];
    WCHAR Format[64];
    WCHAR Name[192];
    ULONG Index;
    RECT rc;

    ListView_SetExtendedListViewStyle(hList, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT);
    GetClientRect(hList, &rc);

    ZeroMemory(&Column, sizeof(Column));
    Column.mask = LVCF_TEXT | LVCF_WIDTH;
    LoadStringW(GetModuleHandleW(NULL), IDS_APPS_COL_NAME, Text, ARRAYSIZE(Text));
    Column.pszText = Text;
    Column.cx = (rc.right - rc.left) * 2 / 3;
    ListView_InsertColumn(hList, 0, &Column);
    LoadStringW(GetModuleHandleW(NULL), IDS_APPS_COL_SOURCE, Text, ARRAYSIZE(Text));
    Column.pszText = Text;
    Column.cx = (rc.right - rc.left) - Column.cx - GetSystemMetrics(SM_CXVSCROLL);
    ListView_InsertColumn(hList, 1, &Column);

    for (Index = 0; Index < OobeAppCount; Index++)
    {
        ZeroMemory(&Item, sizeof(Item));
        Item.mask = LVIF_TEXT | LVIF_PARAM;
        Item.iItem = (INT)Index;
        Item.pszText = OobeApps[Index].Name;
        if (OobeApps[Index].Present &&
            LoadStringW(GetModuleHandleW(NULL), IDS_APPS_INSTALLED, Format, ARRAYSIZE(Format)) &&
            SUCCEEDED(StringCchPrintfW(Name, ARRAYSIZE(Name), Format, OobeApps[Index].Name)))
        {
            Item.pszText = Name;
        }
        Item.lParam = Index;
        Item.iItem = ListView_InsertItem(hList, &Item);
        ListView_SetItemText(hList, Item.iItem, 1,
                             OobeApps[Index].Package ? OobeApps[Index].Directory
                                                     : (PWSTR)GetUrlHost(OobeApps[Index].Url, Text, ARRAYSIZE(Text)));
        ListView_SetCheckState(hList, Item.iItem, OobeApps[Index].Selected);
    }

    if (LoadStringW(GetModuleHandleW(NULL), IDS_APPS_DRIVERS, Name, ARRAYSIZE(Name)))
    {
        ZeroMemory(&Item, sizeof(Item));
        Item.mask = LVIF_TEXT | LVIF_PARAM;
        /* First, so the row the note below the list talks about is in view without scrolling */
        Item.iItem = 0;
        Item.pszText = Name;
        Item.lParam = OOBE_DRIVERS_ROW;
        Item.iItem = ListView_InsertItem(hList, &Item);
        ListView_SetItemText(hList, Item.iItem, 1, (PWSTR)L"www.catalog.update.microsoft.com");
        ListView_SetCheckState(hList, Item.iItem, OobeInstallDrivers);
    }

}

static ULONG
GetSelectedSpace(
    _In_ HWND hList)
{
    INT iItem, Items = ListView_GetItemCount(hList);
    ULONG SpaceMb = 0;
    LVITEMW Item;

    for (iItem = 0; iItem < Items; iItem++)
    {
        ZeroMemory(&Item, sizeof(Item));
        Item.mask = LVIF_PARAM;
        Item.iItem = iItem;
        if (ListView_GetItem(hList, &Item) && (ULONG)Item.lParam < OobeAppCount &&
            ListView_GetCheckState(hList, iItem))
        {
            SpaceMb += OobeApps[Item.lParam].SpaceMb;
        }
    }
    return SpaceMb;
}

static VOID
ShowAppSpace(
    _In_ HWND hwndDlg)
{
    WCHAR Text[256];
    ULONGLONG FreeMb;

    Text[0] = UNICODE_NULL;
    if (GetSystemDriveSpace(NULL, &FreeMb))
    {
        LoadPrintfW(Text, ARRAYSIZE(Text), IDS_OOBE_APPS_SPACE,
                    GetSelectedSpace(GetDlgItem(hwndDlg, IDC_APPLIST)), FreeMb);
    }
    SetDlgItemTextW(hwndDlg, IDC_APPSPACE, Text);
}

INT_PTR
CALLBACK
AppsPageProc(
    _In_ HWND hwndDlg,
    _In_ UINT uMsg,
    _In_ WPARAM wParam,
    _In_ LPARAM lParam)
{
    HWND hList = GetDlgItem(hwndDlg, IDC_APPLIST);

    switch (uMsg)
    {
        case WM_INITDIALOG:
        {
            WCHAR Note[256];

            FillAppList(hList);
            ShowAppSpace(hwndDlg);
            if (LoadStringW(GetModuleHandleW(NULL), IDS_APPS_DRIVERS_NOTE, Note, ARRAYSIZE(Note)))
                SetDlgItemTextW(hwndDlg, IDC_APPDRIVERS, Note);
            return FALSE;
        }

        case WM_NOTIFY:
            if (((LPNMHDR)lParam)->idFrom == IDC_APPLIST && ((LPNMHDR)lParam)->code == LVN_ITEMCHANGED)
                ShowAppSpace(hwndDlg);
            break;

        case SPN_SETACTIVE:
            ShowAppSpace(hwndDlg);
            SetFocus(hList);
            return TRUE;

        case SPN_WIZNEXT:
        {
            INT iItem, Items = ListView_GetItemCount(hList);
            ULONG SpaceMb = GetSelectedSpace(hList);
            ULONGLONG FreeMb;
            WCHAR Text[512];
            LVITEMW Item;

            if (GetSystemDriveSpace(NULL, &FreeMb) && SpaceMb > FreeMb)
            {
                LoadPrintfW(Text, ARRAYSIZE(Text), IDS_OOBE_APPS_NOSPACE_TEXT, SpaceMb, FreeMb);
                SetupMessage(GetParent(hwndDlg), TD_WARNING_ICON, TDCBF_OK_BUTTON, IDOK,
                             MAKEINTRESOURCEW(IDS_OOBE_APPS_NOSPACE), Text);
                SetWindowLongPtrW(hwndDlg, DWLP_MSGRESULT, -1);
                return TRUE;
            }

            for (iItem = 0; iItem < Items; iItem++)
            {
                ZeroMemory(&Item, sizeof(Item));
                Item.mask = LVIF_PARAM;
                Item.iItem = iItem;
                if (!ListView_GetItem(hList, &Item))
                    continue;
                if (Item.lParam == OOBE_DRIVERS_ROW)
                    OobeInstallDrivers = ListView_GetCheckState(hList, iItem);
                else if ((ULONG)Item.lParam < OobeAppCount)
                    OobeApps[Item.lParam].Selected = ListView_GetCheckState(hList, iItem);
            }
            SetWindowLongPtrW(hwndDlg, DWLP_MSGRESULT, 0);
            return TRUE;
        }
    }

    return FALSE;
}

static VOID
SetProgressText(
    _In_ HWND hWnd,
    _In_ UINT uID,
    _In_ PCWSTR Name)
{
    WCHAR Text[256];

    LoadPrintfW(Text, ARRAYSIZE(Text), uID, Name);
    SetWindowTextW(hWnd, Text);
}

static BOOL
IsInternetConnected(VOID)
{
    INetworkListManager* Manager;
    NLM_CONNECTIVITY Connectivity;
    HRESULT hr;

    hr = CoCreateInstance(&CLSID_NetworkListManager, NULL, CLSCTX_INPROC_SERVER,
                          &IID_INetworkListManager, (PVOID*)&Manager);
    if (FAILED(hr))
    {
        DPRINT1("Network List Manager is not available, hr 0x%08lx\n", hr);
        return TRUE;
    }

    hr = INetworkListManager_GetConnectivity(Manager, &Connectivity);
    INetworkListManager_Release(Manager);
    if (FAILED(hr))
        return TRUE;

    return (Connectivity & (NLM_CONNECTIVITY_IPV4_INTERNET | NLM_CONNECTIVITY_IPV6_INTERNET)) != 0;
}

BOOL
WaitForInternet(VOID)
{
    static BOOL GaveUp;
    DWORD Start;

    if (IsInternetConnected())
    {
        GaveUp = FALSE;
        return TRUE;
    }
    if (GaveUp)
        return FALSE;

    Start = GetTickCount();
    while (GetTickCount() - Start < INTERNET_WAIT_LIMIT)
    {
        Sleep(INTERNET_WAIT_POLL);
        if (IsInternetConnected())
        {
            DPRINT1("Internet connection came up after %lu ms\n", GetTickCount() - Start);
            return TRUE;
        }
    }

    /* A machine with no network waits once, not once per component. */
    GaveUp = TRUE;
    return FALSE;
}

static HRESULT
GetJobError(
    _In_ IBackgroundCopyJob* Job,
    _In_ HRESULT hrDefault)
{
    IBackgroundCopyError* Error;
    BG_ERROR_CONTEXT ErrorContext;
    HRESULT hrJob = hrDefault;

    if (SUCCEEDED(IBackgroundCopyJob_GetError(Job, &Error)))
    {
        IBackgroundCopyError_GetError(Error, &ErrorContext, &hrJob);
        IBackgroundCopyError_Release(Error);
    }
    return hrJob;
}

static HRESULT
DownloadFile(
    _In_ POOBE_APP App,
    _In_ PCWSTR LocalPath,
    _In_ POOBE_PROGRESS Progress)
{
    IBackgroundCopyManager* Manager = NULL;
    IBackgroundCopyJob* Job = NULL;
    BG_JOB_PROGRESS JobProgress;
    BG_JOB_STATE State;
    BG_JOB_STATE LastState = BG_JOB_STATE_QUEUED;
    UINT64 LastBytes = 0;
    DWORD LastChange = GetTickCount();
    HRESULT hr, hrJob = E_FAIL;
    GUID JobId;

    hr = CoCreateInstance(&CLSID_BackgroundCopyManager, NULL, CLSCTX_LOCAL_SERVER,
                          &IID_IBackgroundCopyManager, (PVOID*)&Manager);
    if (FAILED(hr))
    {
        DPRINT1("BITS is not available, hr 0x%08lx\n", hr);
        return hr;
    }

    hr = IBackgroundCopyManager_CreateJob(Manager, App->Name, BG_JOB_TYPE_DOWNLOAD, &JobId, &Job);
    if (SUCCEEDED(hr))
        hr = IBackgroundCopyJob_AddFile(Job, App->Url, LocalPath);
    if (SUCCEEDED(hr))
        hr = IBackgroundCopyJob_SetMinimumRetryDelay(Job, APP_RETRY_DELAY);
    if (SUCCEEDED(hr))
        hr = IBackgroundCopyJob_SetNoProgressTimeout(Job, APP_NO_PROGRESS_TIMEOUT / 1000);
    if (SUCCEEDED(hr))
        hr = IBackgroundCopyJob_Resume(Job);
    if (FAILED(hr))
        goto Quit;

    SendMessageW(Progress->hwndProgress, PBM_SETRANGE32, 0, 100);
    SendMessageW(Progress->hwndProgress, PBM_SETPOS, 0, 0);

    for (;;)
    {
        hr = IBackgroundCopyJob_GetState(Job, &State);
        if (FAILED(hr))
            break;

        if (SUCCEEDED(IBackgroundCopyJob_GetProgress(Job, &JobProgress)))
        {
            if (JobProgress.BytesTotal != BG_SIZE_UNKNOWN && JobProgress.BytesTotal != 0)
            {
                SendMessageW(Progress->hwndProgress, PBM_SETPOS,
                             (WPARAM)(JobProgress.BytesTransferred * 100 / JobProgress.BytesTotal), 0);
            }
            if (JobProgress.BytesTransferred != LastBytes)
            {
                LastBytes = JobProgress.BytesTransferred;
                LastChange = GetTickCount();
            }
        }

        if (State != LastState)
        {
            LastState = State;
            LastChange = GetTickCount();
        }

        if (State == BG_JOB_STATE_TRANSFERRED)
        {
            hr = IBackgroundCopyJob_Complete(Job);
            hrJob = hr;
            break;
        }

        if (State == BG_JOB_STATE_ERROR)
        {
            hrJob = GetJobError(Job, E_FAIL);
            IBackgroundCopyJob_Cancel(Job);
            break;
        }

        if (State == BG_JOB_STATE_CANCELLED ||
            (State != BG_JOB_STATE_TRANSIENT_ERROR &&
             GetTickCount() - LastChange > APP_NO_PROGRESS_TIMEOUT))
        {
            hrJob = HRESULT_FROM_WIN32(ERROR_TIMEOUT);
            if (State != BG_JOB_STATE_CANCELLED)
                IBackgroundCopyJob_Cancel(Job);
            break;
        }

        Sleep(APP_POLL_INTERVAL);
    }
    hr = hrJob;

Quit:
    if (Job)
        IBackgroundCopyJob_Release(Job);
    IBackgroundCopyManager_Release(Manager);
    return hr;
}

static BOOL
FileHashMatches(
    _In_ PCWSTR Path,
    _In_ PCWSTR Expected)
{
    BCRYPT_ALG_HANDLE hAlgorithm = NULL;
    BCRYPT_HASH_HANDLE hHash = NULL;
    BYTE Hash[32];
    WCHAR Text[ARRAYSIZE(Hash) * 2 + 1];
    PBYTE Buffer;
    HANDLE hFile;
    DWORD Read, Index;
    BOOL Match = FALSE;

    hFile = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (hFile == INVALID_HANDLE_VALUE)
        return FALSE;

    Buffer = HeapAlloc(ProcessHeap, 0, 0x10000);
    if (!Buffer ||
        !BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&hAlgorithm, BCRYPT_SHA256_ALGORITHM, NULL, 0)) ||
        !BCRYPT_SUCCESS(BCryptCreateHash(hAlgorithm, &hHash, NULL, 0, NULL, 0, 0)))
    {
        goto Quit;
    }

    while (ReadFile(hFile, Buffer, 0x10000, &Read, NULL) && Read != 0)
    {
        if (!BCRYPT_SUCCESS(BCryptHashData(hHash, Buffer, Read, 0)))
            goto Quit;
    }

    if (!BCRYPT_SUCCESS(BCryptFinishHash(hHash, Hash, sizeof(Hash), 0)))
        goto Quit;

    for (Index = 0; Index < ARRAYSIZE(Hash); Index++)
        StringCchPrintfW(&Text[Index * 2], 3, L"%02x", Hash[Index]);
    Match = (_wcsicmp(Text, Expected) == 0);
    if (!Match)
        DPRINT1("%S has SHA-256 %S, expected %S\n", Path, Text, Expected);

Quit:
    if (hHash)
        BCryptDestroyHash(hHash);
    if (hAlgorithm)
        BCryptCloseAlgorithmProvider(hAlgorithm, 0);
    if (Buffer)
        HeapFree(ProcessHeap, 0, Buffer);
    CloseHandle(hFile);
    return Match;
}

static BOOL
FileSignedBy(
    _In_ PCWSTR Path,
    _In_ PCWSTR Signer)
{
    GUID Action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    WINTRUST_FILE_INFO FileInfo;
    WINTRUST_DATA Data;
    CRYPT_PROVIDER_DATA* Provider;
    CRYPT_PROVIDER_SGNR* ProviderSigner;
    CRYPT_PROVIDER_CERT* ProviderCert;
    WCHAR Organization[256];
    LONG Status;
    BOOL Match = FALSE;

    ZeroMemory(&FileInfo, sizeof(FileInfo));
    FileInfo.cbStruct = sizeof(FileInfo);
    FileInfo.pcwszFilePath = Path;

    ZeroMemory(&Data, sizeof(Data));
    Data.cbStruct = sizeof(Data);
    Data.dwUIChoice = WTD_UI_NONE;
    Data.fdwRevocationChecks = WTD_REVOKE_NONE;
    Data.dwUnionChoice = WTD_CHOICE_FILE;
    Data.pFile = &FileInfo;
    Data.dwStateAction = WTD_STATEACTION_VERIFY;

    Status = WinVerifyTrust(INVALID_HANDLE_VALUE, &Action, &Data);
    if (Status == ERROR_SUCCESS)
    {
        Provider = WTHelperProvDataFromStateData(Data.hWVTStateData);
        ProviderSigner = Provider ? WTHelperGetProvSignerFromChain(Provider, 0, FALSE, 0) : NULL;
        ProviderCert = ProviderSigner ? WTHelperGetProvCertFromChain(ProviderSigner, 0) : NULL;
        if (ProviderCert &&
            CertGetNameStringW(ProviderCert->pCert, CERT_NAME_ATTR_TYPE, 0, (PVOID)szOID_ORGANIZATION_NAME,
                               Organization, ARRAYSIZE(Organization)) > 1)
        {
            Match = (_wcsicmp(Organization, Signer) == 0);
            if (!Match)
                DPRINT1("%S is signed by %S, expected %S\n", Path, Organization, Signer);
        }
    }
    else
    {
        DPRINT1("WinVerifyTrust(%S) returned 0x%08lx\n", Path, Status);
    }

    Data.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(INVALID_HANDLE_VALUE, &Action, &Data);
    return Match;
}

static BOOL
IsInstallSuccess(
    _In_ DWORD Code)
{
    return Code == ERROR_SUCCESS ||
           Code == ERROR_SUCCESS_REBOOT_REQUIRED ||
           Code == ERROR_SUCCESS_REBOOT_INITIATED ||
           Code == ERROR_PRODUCT_VERSION;
}

static DWORD
RunPackage(
    _In_ POOBE_APP App,
    _In_ PCWSTR Path)
{
    STARTUPINFOW StartupInfo;
    PROCESS_INFORMATION ProcessInfo;
    WCHAR CommandLine[MAX_PATH + 300];
    DWORD ExitCode;

    if (App->Msi)
    {
        MsiSetInternalUI(INSTALLUILEVEL_NONE, NULL);
        return MsiInstallProductW(Path, App->Present ? L"REBOOT=ReallySuppress REINSTALL=ALL REINSTALLMODE=amus"
                                                     : L"REBOOT=ReallySuppress");
    }

    if (FAILED(StringCchPrintfW(CommandLine, ARRAYSIZE(CommandLine), L"\"%s\" %s", Path, App->Arguments)))
        return ERROR_BUFFER_OVERFLOW;

    ZeroMemory(&StartupInfo, sizeof(StartupInfo));
    StartupInfo.cb = sizeof(StartupInfo);
    if (!CreateProcessW(Path, CommandLine, NULL, NULL, FALSE, 0, NULL, NULL, &StartupInfo, &ProcessInfo))
        return GetLastError();

    WaitForSingleObject(ProcessInfo.hProcess, INFINITE);
    if (!GetExitCodeProcess(ProcessInfo.hProcess, &ExitCode))
        ExitCode = GetLastError();
    CloseHandle(ProcessInfo.hThread);
    CloseHandle(ProcessInfo.hProcess);
    return ExitCode;
}

VOID
OobeResultText(
    _In_ DWORD Result,
    _Out_writes_(cchMessage) PWSTR Message,
    _In_ SIZE_T cchMessage,
    _Out_writes_(cchCode) PWSTR Code,
    _In_ SIZE_T cchCode)
{
    SIZE_T Length;

    if (!FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS | FORMAT_MESSAGE_MAX_WIDTH_MASK,
                        NULL, Result, 0, Message, (DWORD)cchMessage, NULL) &&
        !LoadStringW(GetModuleHandleW(NULL), IDS_OOBE_UNKNOWN_ERROR, Message, (INT)cchMessage))
        Message[0] = UNICODE_NULL;
    Length = wcslen(Message);
    while (Length && (Message[Length - 1] == L' ' || Message[Length - 1] == L'\r' || Message[Length - 1] == L'\n'))
        Message[--Length] = UNICODE_NULL;
    if (Result & 0x80000000)
        StringCchPrintfW(Code, cchCode, L"0x%08lx", Result);
    else
        StringCchPrintfW(Code, cchCode, L"%lu", Result);
}

DWORD
InstallOobeApp(
    _Inout_ POOBE_APP App,
    _In_ POOBE_PROGRESS Progress)
{
    WCHAR Folder[MAX_PATH];
    WCHAR Path[MAX_PATH];
    ULONGLONG FreeMb;
    HRESULT hr;
    BOOL Trusted;

    if (GetSystemDriveSpace(NULL, &FreeMb) && App->SpaceMb > FreeMb)
    {
        DPRINT1("Component %S needs %lu MB, drive has %I64u MB free\n", App->Name, App->SpaceMb, FreeMb);
        App->Result = ERROR_DISK_FULL;
        return App->Result;
    }

    if (App->Package)
    {
        SetProgressText(Progress->hwndActivity, IDS_OOBE_INSTALLING, App->Name);
        SetWindowTextW(Progress->hwndItem, L"");
        App->Result = PackageInstallEntry(App->PackageName, App->Directory, App->Sha256);
        DPRINT1("Package %S finished with %lu\n", App->PackageName, App->Result);
        return App->Result;
    }

    if (!GetTempPathW(ARRAYSIZE(Folder), Folder) ||
        FAILED(StringCchCatW(Folder, ARRAYSIZE(Folder), L"Orosi Components")) ||
        FAILED(StringCchPrintfW(Path, ARRAYSIZE(Path), L"%s\\%s", Folder, App->File)))
    {
        App->Result = ERROR_BUFFER_OVERFLOW;
        return App->Result;
    }
    CreateDirectoryW(Folder, NULL);
    DeleteFileW(Path);

    SetProgressText(Progress->hwndActivity, IDS_OOBE_DOWNLOADING, App->Name);
    SetWindowTextW(Progress->hwndItem, App->Url);
    if (!WaitForInternet())
    {
        DPRINT1("No Internet connection, %S is not downloaded\n", App->Name);
        App->Result = ERROR_NETWORK_UNREACHABLE;
        return App->Result;
    }

    hr = DownloadFile(App, Path, Progress);
    if (FAILED(hr))
    {
        DPRINT1("Download of %S failed, hr 0x%08lx\n", App->Url, hr);
        App->Result = (DWORD)hr;
        return App->Result;
    }

    Trusted = App->Sha256[0] ? FileHashMatches(Path, App->Sha256) : FileSignedBy(Path, App->Signer);
    if (!Trusted)
    {
        DeleteFileW(Path);
        App->Result = (DWORD)TRUST_E_NOSIGNATURE;
        return App->Result;
    }

    SetProgressText(Progress->hwndActivity, IDS_OOBE_INSTALLING, App->Name);
    SetWindowTextW(Progress->hwndItem, L"");
    SetWindowLongPtrW(Progress->hwndProgress, GWL_STYLE,
                      GetWindowLongPtrW(Progress->hwndProgress, GWL_STYLE) | PBS_MARQUEE);
    SendMessageW(Progress->hwndProgress, PBM_SETMARQUEE, TRUE, 0);
    App->Result = RunPackage(App, Path);
    SendMessageW(Progress->hwndProgress, PBM_SETMARQUEE, FALSE, 0);
    SetWindowLongPtrW(Progress->hwndProgress, GWL_STYLE,
                      GetWindowLongPtrW(Progress->hwndProgress, GWL_STYLE) & ~PBS_MARQUEE);
    DeleteFileW(Path);

    if (IsInstallSuccess(App->Result))
    {
        DPRINT1("Component %S installed\n", App->Name);
        App->Result = ERROR_SUCCESS;
    }
    else
    {
        WCHAR Message[256], Code[16];
        OobeResultText(App->Result, Message, ARRAYSIZE(Message), Code, ARRAYSIZE(Code));
        DPRINT1("Component %S was not installed: %S (%S)\n", App->Name, Message, Code);
    }
    return App->Result;
}

/*
 * Packages installed once at the end of setup, as Windows runs SetupComplete.cmd.
 *
 * %SystemRoot%\Setup\Packages.lst is written when the image is built. Each line is
 *   name|directory|sha256 of files.lst
 * The directory is on a fixed disk. Its files.lst has one line per file, "sha256  relative\path",
 * and names install.cmd. Nothing runs unless the list, every file in it and install.cmd hash as
 * recorded: no volume is scanned and removable media and network paths are refused.
 */
#define PACKAGE_LIST_MAX    0x100000

static VOID
PackageLog(
    _In_ PCWSTR Name,
    _In_ PCWSTR Text,
    _In_ DWORD Value)
{
    WCHAR Path[MAX_PATH];
    CHAR Line[512];
    HANDLE hFile;
    DWORD Written;
    SYSTEMTIME Time;

    if (!GetWindowsDirectoryW(Path, ARRAYSIZE(Path)) ||
        FAILED(StringCchCatW(Path, ARRAYSIZE(Path), L"\\Logs")))
        return;
    CreateDirectoryW(Path, NULL);
    if (FAILED(StringCchCatW(Path, ARRAYSIZE(Path), L"\\setuppackages.log")))
        return;
    hFile = CreateFileW(Path, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE)
        return;
    GetLocalTime(&Time);
    if (SUCCEEDED(StringCchPrintfA(Line, ARRAYSIZE(Line), "%04u-%02u-%02u %02u:%02u:%02u %ls: %ls (%lu)\r\n",
                                   Time.wYear, Time.wMonth, Time.wDay, Time.wHour, Time.wMinute, Time.wSecond,
                                   Name, Text, Value)))
        WriteFile(hFile, Line, (DWORD)strlen(Line), &Written, NULL);
    CloseHandle(hFile);
}

static BOOL
PackageNameOk(
    _In_ PCWSTR Name)
{
    SIZE_T Index, Length = wcslen(Name);

    /* the name becomes a directory name: no "." or "..", no leading or trailing dot, no ".." inside */
    if (Length == 0 || Length > 64 || Name[0] == L'.' || Name[Length - 1] == L'.' || wcsstr(Name, L".."))
        return FALSE;
    for (Index = 0; Index < Length; Index++)
    {
        WCHAR c = Name[Index];
        if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
              c == L'.' || c == L'-' || c == L'_'))
            return FALSE;
    }
    return TRUE;
}

/* a path below a fixed-disk directory: no drive letter, no "..", no leading separator */
static BOOL
PackageRelativeOk(
    _In_ PCWSTR Path)
{
    if (!Path[0] || Path[0] == L'\\' || Path[0] == L'/' || wcschr(Path, L':') || wcsstr(Path, L".."))
        return FALSE;
    return TRUE;
}

static BOOL
PackageDirectoryOk(
    _In_ PCWSTR Directory)
{
    WCHAR Root[4];

    if (!((Directory[0] >= L'A' && Directory[0] <= L'Z') || (Directory[0] >= L'a' && Directory[0] <= L'z')) ||
        Directory[1] != L':' || Directory[2] != L'\\' || wcsstr(Directory, L".."))
        return FALSE;
    Root[0] = Directory[0]; Root[1] = L':'; Root[2] = L'\\'; Root[3] = UNICODE_NULL;
    return GetDriveTypeW(Root) == DRIVE_FIXED;
}

static BOOL
PackageRecorded(
    _In_ PCWSTR Name)
{
    WCHAR Key[160];
    DWORD Installed = 0, Size = sizeof(Installed);

    if (FAILED(StringCchPrintfW(Key, ARRAYSIZE(Key), L"SOFTWARE\\Orosi\\Packages\\%s", Name)))
        return FALSE;
    return RegGetValueW(HKEY_LOCAL_MACHINE, Key, L"Installed", RRF_RT_REG_DWORD, NULL, &Installed, &Size) == ERROR_SUCCESS &&
           Installed != 0;
}

static VOID
PackageRecord(
    _In_ PCWSTR Name)
{
    WCHAR Key[160];
    HKEY hKey;
    DWORD Installed = 1;

    if (FAILED(StringCchPrintfW(Key, ARRAYSIZE(Key), L"SOFTWARE\\Orosi\\Packages\\%s", Name)) ||
        RegCreateKeyExW(HKEY_LOCAL_MACHINE, Key, 0, NULL, 0, KEY_SET_VALUE, NULL, &hKey, NULL) != ERROR_SUCCESS)
        return;
    RegSetValueExW(hKey, L"Installed", 0, REG_DWORD, (PBYTE)&Installed, sizeof(Installed));
    RegCloseKey(hKey);
}

static PWSTR
PackageReadText(
    _In_ PCWSTR Path)
{
    HANDLE hFile;
    PBYTE Raw;
    PWSTR Text = NULL;
    DWORD Size, Read = 0;
    int Count;

    hFile = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE)
        return NULL;
    Size = GetFileSize(hFile, NULL);
    if (Size == INVALID_FILE_SIZE || Size > PACKAGE_LIST_MAX)
    {
        CloseHandle(hFile);
        return NULL;
    }
    Raw = HeapAlloc(ProcessHeap, 0, Size + 1);
    if (Raw && ReadFile(hFile, Raw, Size, &Read, NULL) && Read == Size)
    {
        Count = MultiByteToWideChar(CP_UTF8, 0, (PCSTR)Raw, (int)Size, NULL, 0);
        Text = HeapAlloc(ProcessHeap, 0, ((SIZE_T)Count + 1) * sizeof(WCHAR));
        if (Text)
        {
            MultiByteToWideChar(CP_UTF8, 0, (PCSTR)Raw, (int)Size, Text, Count);
            Text[Count] = UNICODE_NULL;
        }
    }
    if (Raw)
        HeapFree(ProcessHeap, 0, Raw);
    CloseHandle(hFile);
    return Text;
}

/* the next line of Text without its line end, NULL at the end; Text is modified */
static PWSTR
PackageNextLine(
    _Inout_ PWSTR *Cursor)
{
    PWSTR Line = *Cursor, End;

    if (!Line || !*Line)
        return NULL;
    End = Line + wcscspn(Line, L"\r\n");
    if (*End)
    {
        *End = UNICODE_NULL;
        End++;
        while (*End == L'\r' || *End == L'\n')
            End++;
    }
    *Cursor = End;
    return Line;
}

static PWSTR
PackageTrim(
    _In_ PWSTR Text)
{
    SIZE_T Length;

    while (*Text == L' ' || *Text == L'\t')
        Text++;
    Length = wcslen(Text);
    while (Length && (Text[Length - 1] == L' ' || Text[Length - 1] == L'\t'))
        Text[--Length] = UNICODE_NULL;
    return Text;
}

static BOOL
PackageSha256(
    _In_reads_bytes_(Size) const BYTE *Data,
    _In_ DWORD Size,
    _Out_writes_(65) PWSTR Text)
{
    BCRYPT_ALG_HANDLE hAlgorithm = NULL;
    BCRYPT_HASH_HANDLE hHash = NULL;
    BYTE Hash[32];
    DWORD Index;
    BOOL Done = FALSE;

    if (BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&hAlgorithm, BCRYPT_SHA256_ALGORITHM, NULL, 0)) &&
        BCRYPT_SUCCESS(BCryptCreateHash(hAlgorithm, &hHash, NULL, 0, NULL, 0, 0)) &&
        BCRYPT_SUCCESS(BCryptHashData(hHash, (PUCHAR)Data, Size, 0)) &&
        BCRYPT_SUCCESS(BCryptFinishHash(hHash, Hash, sizeof(Hash), 0)))
    {
        for (Index = 0; Index < sizeof(Hash); Index++)
            StringCchPrintfW(&Text[Index * 2], 3, L"%02x", Hash[Index]);
        Done = TRUE;
    }
    if (hHash)
        BCryptDestroyHash(hHash);
    if (hAlgorithm)
        BCryptCloseAlgorithmProvider(hAlgorithm, 0);
    return Done;
}

/* a directory only SYSTEM and the administrators can use; the path is created level by level */
static BOOL
PackageCreateProtectedDirectory(
    _In_ PCWSTR Path)
{
    SECURITY_ATTRIBUTES Attributes;
    PSECURITY_DESCRIPTOR Sd = NULL;
    BOOL Ok;

    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)",
                                                              SDDL_REVISION_1, &Sd, NULL))
        return FALSE;
    Attributes.nLength = sizeof(Attributes);
    Attributes.lpSecurityDescriptor = Sd;
    Attributes.bInheritHandle = FALSE;
    Ok = CreateDirectoryW(Path, &Attributes) || GetLastError() == ERROR_ALREADY_EXISTS;
    LocalFree(Sd);
    return Ok;
}

/* deletes a tree; a junction or symbolic link is removed itself and never followed */
static VOID
PackageRemoveTree(
    _In_ PCWSTR Directory)
{
    WCHAR Pattern[MAX_PATH], Item[MAX_PATH];
    WIN32_FIND_DATAW Data;
    HANDLE hFind;

    if (FAILED(StringCchPrintfW(Pattern, ARRAYSIZE(Pattern), L"%s\\*", Directory)))
        return;
    hFind = FindFirstFileW(Pattern, &Data);
    if (hFind != INVALID_HANDLE_VALUE)
    {
        do
        {
            if (!wcscmp(Data.cFileName, L".") || !wcscmp(Data.cFileName, L".."))
                continue;
            if (FAILED(StringCchPrintfW(Item, ARRAYSIZE(Item), L"%s\\%s", Directory, Data.cFileName)))
                continue;
            if (Data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
            {
                if (!DeleteFileW(Item))
                    RemoveDirectoryW(Item);
            }
            else if (Data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            {
                PackageRemoveTree(Item);
                RemoveDirectoryW(Item);
            }
            else
            {
                SetFileAttributesW(Item, FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(Item);
            }
        } while (FindNextFileW(hFind, &Data));
        FindClose(hFind);
    }
    RemoveDirectoryW(Directory);
}

/* creates the missing directories of Root\Relative (the file name itself excluded) */
static BOOL
PackageCreateParents(
    _In_ PCWSTR Root,
    _In_ PCWSTR Relative)
{
    WCHAR Path[MAX_PATH];
    SIZE_T Length;
    PWSTR Slash;

    if (FAILED(StringCchPrintfW(Path, ARRAYSIZE(Path), L"%s\\%s", Root, Relative)))
        return FALSE;
    Length = wcslen(Root);
    for (Slash = Path + Length + 1; (Slash = wcschr(Slash, L'\\')) != NULL; Slash++)
    {
        *Slash = UNICODE_NULL;
        if (!CreateDirectoryW(Path, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
            return FALSE;
        *Slash = L'\\';
    }
    return TRUE;
}

/*
 * Copies the package into Staging (protected, emptied first) and verifies the COPY: files.lst is read once
 * and that buffer is hashed and parsed, every listed file is copied and its copy hashed. What runs afterwards
 * is only the staged copy, whatever the ACL of the source directory is.
 */
static BOOL
PackageStage(
    _In_ PCWSTR Name,
    _In_ PCWSTR Directory,
    _In_ PCWSTR ListHash,
    _In_ PCWSTR Staging)
{
    WCHAR Path[MAX_PATH], Copy[MAX_PATH], Actual[65];
    HANDLE hFile;
    PBYTE Raw = NULL;
    PWSTR Files = NULL, Cursor, Line;
    DWORD Size, Read = 0;
    int Count;
    BOOL Ok = FALSE, HasInstall = FALSE;

    /* the staging root is created protected; a leftover of an earlier attempt is removed */
    if (!GetWindowsDirectoryW(Path, ARRAYSIZE(Path)) || FAILED(StringCchCatW(Path, ARRAYSIZE(Path), L"\\SetupPackages")) ||
        !PackageCreateProtectedDirectory(Path))
    {
        PackageLog(Name, L"the staging root cannot be created, error", GetLastError());
        return FALSE;
    }
    PackageRemoveTree(Staging);
    if (!PackageCreateProtectedDirectory(Staging))
    {
        PackageLog(Name, L"the staging directory cannot be created, error", GetLastError());
        return FALSE;
    }

    if (FAILED(StringCchPrintfW(Path, ARRAYSIZE(Path), L"%s\\files.lst", Directory)))
        return FALSE;
    hFile = CreateFileW(Path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE)
    {
        PackageLog(Name, L"files.lst cannot be opened, error", GetLastError());
        return FALSE;
    }
    Size = GetFileSize(hFile, NULL);
    if (Size != INVALID_FILE_SIZE && Size <= PACKAGE_LIST_MAX)
    {
        Raw = HeapAlloc(ProcessHeap, 0, Size + 1);
        if (Raw && (!ReadFile(hFile, Raw, Size, &Read, NULL) || Read != Size))
        {
            HeapFree(ProcessHeap, 0, Raw);
            Raw = NULL;
        }
    }
    CloseHandle(hFile);
    if (!Raw)
    {
        PackageLog(Name, L"files.lst cannot be read, size", Size);
        return FALSE;
    }

    if (!PackageSha256(Raw, Size, Actual) || _wcsicmp(Actual, ListHash) != 0)
    {
        PackageLog(Name, L"files.lst does not match its recorded hash", 0);
        goto Quit;
    }
    Count = MultiByteToWideChar(CP_UTF8, 0, (PCSTR)Raw, (int)Size, NULL, 0);
    Files = HeapAlloc(ProcessHeap, 0, ((SIZE_T)Count + 1) * sizeof(WCHAR));
    if (!Files)
        goto Quit;
    MultiByteToWideChar(CP_UTF8, 0, (PCSTR)Raw, (int)Size, Files, Count);
    Files[Count] = UNICODE_NULL;

    Ok = TRUE;
    Cursor = Files;
    while (Ok && (Line = PackageNextLine(&Cursor)) != NULL)
    {
        PWSTR Hash = PackageTrim(Line), Relative;

        if (!*Hash || *Hash == L'#')
            continue;
        Relative = Hash + wcscspn(Hash, L" \t");
        if (!*Relative || Relative - Hash != 64)
        {
            Ok = FALSE;
            break;
        }
        *Relative++ = UNICODE_NULL;
        Relative = PackageTrim(Relative);
        if (!PackageRelativeOk(Relative) ||
            FAILED(StringCchPrintfW(Path, ARRAYSIZE(Path), L"%s\\%s", Directory, Relative)) ||
            FAILED(StringCchPrintfW(Copy, ARRAYSIZE(Copy), L"%s\\%s", Staging, Relative)) ||
            !PackageCreateParents(Staging, Relative) ||
            !CopyFileW(Path, Copy, TRUE) ||
            !FileHashMatches(Copy, Hash))
        {
            PackageLog(Name, L"a package file is missing or its copy does not match its hash, last error", GetLastError());
            Ok = FALSE;
            break;
        }
        if (_wcsicmp(Relative, L"install.cmd") == 0)
            HasInstall = TRUE;
    }
    if (Ok && !HasInstall)
    {
        PackageLog(Name, L"install.cmd is not part of the package", 0);
        Ok = FALSE;
    }

Quit:
    if (Files)
        HeapFree(ProcessHeap, 0, Files);
    HeapFree(ProcessHeap, 0, Raw);
    return Ok;
}

static DWORD
PackageRun(
    _In_ PCWSTR Name,
    _In_ PCWSTR Directory)
{
    WCHAR Shell[MAX_PATH], CommandLine[2 * MAX_PATH];
    STARTUPINFOW StartupInfo;
    PROCESS_INFORMATION ProcessInfo;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION Limits;
    HANDLE hJob;
    DWORD ExitCode = ERROR_GEN_FAILURE;

    if (!GetSystemDirectoryW(Shell, ARRAYSIZE(Shell)) ||
        FAILED(StringCchCatW(Shell, ARRAYSIZE(Shell), L"\\cmd.exe")) ||
        FAILED(StringCchPrintfW(CommandLine, ARRAYSIZE(CommandLine), L"\"%s\" /c \"\"%s\\install.cmd\"\"", Shell, Directory)))
        return ERROR_BUFFER_OVERFLOW;

    /* everything the package starts belongs to one job: a timeout or the end of the run stops all of it */
    hJob = CreateJobObjectW(NULL, NULL);
    if (!hJob)
        return GetLastError();
    ZeroMemory(&Limits, sizeof(Limits));
    Limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &Limits, sizeof(Limits)))
    {
        ExitCode = GetLastError();
        CloseHandle(hJob);
        return ExitCode;
    }

    ZeroMemory(&StartupInfo, sizeof(StartupInfo));
    StartupInfo.cb = sizeof(StartupInfo);
    if (!CreateProcessW(Shell, CommandLine, NULL, NULL, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED, NULL, Directory,
                        &StartupInfo, &ProcessInfo))
    {
        ExitCode = GetLastError();
        CloseHandle(hJob);
        return ExitCode;
    }
    if (!AssignProcessToJobObject(hJob, ProcessInfo.hProcess))
    {
        ExitCode = GetLastError();
        TerminateProcess(ProcessInfo.hProcess, ExitCode);
        CloseHandle(ProcessInfo.hThread);
        CloseHandle(ProcessInfo.hProcess);
        CloseHandle(hJob);
        return ExitCode;
    }
    ResumeThread(ProcessInfo.hThread);

    if (WaitForSingleObject(ProcessInfo.hProcess, 30 * 60 * 1000) == WAIT_OBJECT_0)
    {
        GetExitCodeProcess(ProcessInfo.hProcess, &ExitCode);
    }
    else
    {
        PackageLog(Name, L"install.cmd did not finish in 30 minutes and was stopped", 0);
        TerminateJobObject(hJob, WAIT_TIMEOUT);
        ExitCode = WAIT_TIMEOUT;
    }
    CloseHandle(ProcessInfo.hThread);
    CloseHandle(ProcessInfo.hProcess);
    CloseHandle(hJob);
    return ExitCode;
}

/* a package the image build put on the system drive under \OrosiPackages is removed once it is installed and recorded */
static VOID
PackageRemoveImageCopy(
    _In_ PCWSTR Name,
    _In_ PCWSTR Directory)
{
    WCHAR Prefix[MAX_PATH];
    SIZE_T Length;

    if (!GetWindowsDirectoryW(Prefix, ARRAYSIZE(Prefix)) || Prefix[0] == UNICODE_NULL || Prefix[1] != L':' ||
        FAILED(StringCchCopyW(&Prefix[2], ARRAYSIZE(Prefix) - 2, L"\\OrosiPackages\\")))
        return;
    Length = wcslen(Prefix);
    if (_wcsnicmp(Directory, Prefix, Length) != 0 || Directory[Length] == UNICODE_NULL)
        return;
    PackageRemoveTree(Directory);
    PackageLog(Name, L"the image's copy of the package was removed", 0);
}

static DWORD
PackageInstallEntry(
    _In_ PCWSTR Name,
    _In_ PCWSTR Directory,
    _In_ PCWSTR Hash)
{
    WCHAR Staging[MAX_PATH];
    DWORD Result;

    if (!PackageNameOk(Name) || !PackageDirectoryOk(Directory) || wcslen(Hash) != 64)
    {
        PackageLog(Name, L"entry refused (name, directory or hash not acceptable)", 0);
        return ERROR_INVALID_PARAMETER;
    }
    if (PackageRecorded(Name))
    {
        PackageLog(Name, L"already installed", 0);
        return ERROR_SUCCESS;
    }
    if (!GetWindowsDirectoryW(Staging, ARRAYSIZE(Staging)) ||
        FAILED(StringCchCatW(Staging, ARRAYSIZE(Staging), L"\\SetupPackages\\")) ||
        FAILED(StringCchCatW(Staging, ARRAYSIZE(Staging), Name)))
        return ERROR_BUFFER_OVERFLOW;
    /* the tree below Staging is deleted as SYSTEM: it must be exactly one level below SetupPackages */
    if (wcsstr(Name, L"\\") || wcsstr(Name, L"/") || _wcsicmp(wcsrchr(Staging, L'\\') + 1, Name) != 0)
    {
        PackageLog(Name, L"entry refused (staging path)", 0);
        return ERROR_INVALID_PARAMETER;
    }
    if (!PackageStage(Name, Directory, Hash, Staging))
    {
        PackageLog(Name, L"not installed: verification failed", 0);
        PackageRemoveTree(Staging);
        return (DWORD)TRUST_E_NOSIGNATURE;
    }
    Result = PackageRun(Name, Staging);
    PackageLog(Name, L"install.cmd finished with", Result);
    if (Result == ERROR_SUCCESS)
    {
        PackageRecord(Name);
        PackageRemoveImageCopy(Name, Directory);
    }
    PackageRemoveTree(Staging);
    return Result;
}

/* "directory|sha256" or, in Packages.lst, "name|directory|sha256" */
static BOOL
PackageSplit(
    _Inout_ PWSTR Text,
    _Outptr_ PWSTR *Directory,
    _Outptr_ PWSTR *Hash)
{
    PWSTR Bar = wcschr(Text, L'|');

    if (!Bar)
        return FALSE;
    *Bar++ = UNICODE_NULL;
    *Directory = PackageTrim(Text);
    *Hash = PackageTrim(Bar);
    return TRUE;
}

static VOID
LoadOptionalPackages(
    _Inout_ POOBE_APP* Items,
    _Inout_ PULONG Count,
    _In_ BOOL IncludePresent)
{
    WCHAR Path[MAX_PATH];
    PWSTR List, Cursor, Line;
    POOBE_APP NewItems, App;

    if (!GetWindowsDirectoryW(Path, ARRAYSIZE(Path)) ||
        FAILED(StringCchCatW(Path, ARRAYSIZE(Path), L"\\Setup\\OptionalPackages.lst")))
        return;
    List = PackageReadText(Path);
    if (!List)
        return;
    Cursor = List;
    while ((Line = PackageNextLine(&Cursor)) != NULL)
    {
        WCHAR Directory[MAX_PATH];
        PWSTR Fields[4], Bar;
        ULONG Field;
        DWORD Length;
        BOOL Present;

        Fields[0] = PackageTrim(Line);
        if (!*Fields[0] || *Fields[0] == L'#')
            continue;
        for (Field = 1; Field < ARRAYSIZE(Fields); Field++)
        {
            Bar = wcschr(Fields[Field - 1], L'|');
            if (!Bar)
                break;
            *Bar++ = UNICODE_NULL;
            Fields[Field] = Bar;
        }
        if (Field != ARRAYSIZE(Fields))
            continue;
        for (Field = 0; Field < ARRAYSIZE(Fields); Field++)
            Fields[Field] = PackageTrim(Fields[Field]);
        Length = ExpandEnvironmentStringsW(Fields[1], Directory, ARRAYSIZE(Directory));
        if (Length == 0 || Length > ARRAYSIZE(Directory) ||
            !PackageNameOk(Fields[0]) || !PackageDirectoryOk(Directory) || wcslen(Fields[2]) != 64 || !*Fields[3])
        {
            DPRINT1("Optional package line %S refused\n", Fields[0]);
            continue;
        }
        Present = PackageRecorded(Fields[0]);
        if (Present && !IncludePresent)
            continue;
        if (!Present && GetFileAttributesW(Directory) == INVALID_FILE_ATTRIBUTES)
            continue;

        NewItems = *Items ? HeapReAlloc(ProcessHeap, HEAP_ZERO_MEMORY, *Items, (*Count + 1) * sizeof(**Items))
                          : HeapAlloc(ProcessHeap, HEAP_ZERO_MEMORY, sizeof(**Items));
        if (!NewItems)
            break;
        *Items = NewItems;
        App = &(*Items)[*Count];
        if (FAILED(StringCchCopyW(App->PackageName, ARRAYSIZE(App->PackageName), Fields[0])) ||
            FAILED(StringCchCopyW(App->Directory, ARRAYSIZE(App->Directory), Directory)) ||
            FAILED(StringCchCopyW(App->Sha256, ARRAYSIZE(App->Sha256), Fields[2])) ||
            FAILED(StringCchCopyW(App->Name, ARRAYSIZE(App->Name), Fields[3])))
        {
            ZeroMemory(App, sizeof(*App));
            continue;
        }
        App->Package = TRUE;
        App->Present = Present;
        App->Selected = FALSE;
        App->Result = ERROR_SUCCESS;
        (*Count)++;
    }
    HeapFree(ProcessHeap, 0, List);
}

VOID
RunSetupPackages(VOID)
{
    WCHAR Path[MAX_PATH];
    PWSTR List, Cursor, Line, Section;
    DWORD Size = 0x4000, Count;

    /* the list written when the image is built */
    if (GetWindowsDirectoryW(Path, ARRAYSIZE(Path)) && SUCCEEDED(StringCchCatW(Path, ARRAYSIZE(Path), L"\\Setup\\Packages.lst")))
    {
        List = PackageReadText(Path);
        if (List)
        {
            Cursor = List;
            while ((Line = PackageNextLine(&Cursor)) != NULL)
            {
                PWSTR Name = PackageTrim(Line), Directory, Hash, Rest;

                if (!*Name || *Name == L'#')
                    continue;
                Rest = wcschr(Name, L'|');
                if (!Rest)
                    continue;
                *Rest++ = UNICODE_NULL;
                Name = PackageTrim(Name);
                if (PackageSplit(Rest, &Directory, &Hash))
                    PackageInstallEntry(Name, Directory, Hash);
            }
            HeapFree(ProcessHeap, 0, List);
        }
    }

    /* the answer file of an unattended image: [Packages] name = directory|sha256 */
    if (GetWindowsDirectoryW(Path, ARRAYSIZE(Path)) && SUCCEEDED(StringCchCatW(Path, ARRAYSIZE(Path), L"\\unattend.inf")))
    {
        Section = HeapAlloc(ProcessHeap, 0, Size * sizeof(WCHAR));
        if (Section)
        {
            Count = GetPrivateProfileSectionW(L"Packages", Section, Size, Path);
            if (Count != 0 && Count < Size - 2)
            {
                for (Line = Section; *Line; Line += wcslen(Line) + 1)
                {
                    PWSTR Equals = wcschr(Line, L'='), Directory, Hash;

                    if (!Equals)
                        continue;
                    *Equals++ = UNICODE_NULL;
                    if (PackageSplit(Equals, &Directory, &Hash))
                        PackageInstallEntry(PackageTrim(Line), Directory, Hash);
                }
            }
            HeapFree(ProcessHeap, 0, Section);
        }
    }
}
