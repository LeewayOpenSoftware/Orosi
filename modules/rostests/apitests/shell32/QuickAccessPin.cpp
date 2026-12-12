/*
 * PROJECT:     Orosi api tests
 * LICENSE:     GPL-3.0-or-later
 * PURPOSE:     Quick access pin store and the pintohome / unpinfromhome verbs
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 *
 * Language: C++ (COM client of shell32's Pin To Frequent Command).
 */

#include "shelltest.h"
#include <shellutils.h>
#include <shlguid_undoc.h>
#include <quickaccesspins.h>

/* Saved user store, restored at the end so the test leaves the profile as it found it */
static BYTE *g_Saved;
static DWORD g_SavedSize, g_SavedType;
static BOOL g_HadValue;

static void SaveStore(void)
{
    HKEY hKey;

    g_HadValue = FALSE;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, QUICKACCESS_KEY, 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS)
        return;
    if (RegQueryValueExW(hKey, QUICKACCESS_VALUE, NULL, &g_SavedType, NULL, &g_SavedSize) == ERROR_SUCCESS)
    {
        g_Saved = (BYTE *)HeapAlloc(GetProcessHeap(), 0, g_SavedSize + 2);
        g_HadValue = g_Saved &&
            RegQueryValueExW(hKey, QUICKACCESS_VALUE, NULL, &g_SavedType, g_Saved, &g_SavedSize) == ERROR_SUCCESS;
    }
    RegCloseKey(hKey);
}

static void ResetStore(void)
{
    HKEY hKey;

    if (RegOpenKeyExW(HKEY_CURRENT_USER, QUICKACCESS_KEY, 0, KEY_SET_VALUE, &hKey) == ERROR_SUCCESS)
    {
        RegDeleteValueW(hKey, QUICKACCESS_VALUE);
        RegCloseKey(hKey);
    }
}

static void RestoreStore(void)
{
    HKEY hKey;

    ResetStore();
    if (g_HadValue && RegCreateKeyExW(HKEY_CURRENT_USER, QUICKACCESS_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &hKey,
                                      NULL) == ERROR_SUCCESS)
    {
        RegSetValueExW(hKey, QUICKACCESS_VALUE, 0, g_SavedType, g_Saved, g_SavedSize);
        RegCloseKey(hKey);
    }
    if (g_Saved)
        HeapFree(GetProcessHeap(), 0, g_Saved);
    g_Saved = NULL;
}

static HRESULT MakeArray(IShellItem *item, IShellItemArray **ppArray)
{
    return SHCreateShellItemArrayFromShellItem(item, IID_PPV_ARG(IShellItemArray, ppArray));
}

/* State of one verb (pintohome / unpinfromhome) on one item, as the context menu asks for it */
static EXPCMDSTATE VerbState(PCWSTR verb, IShellItem *item)
{
    CComPtr<IExplorerCommandState> state;
    CComPtr<IInitializeCommand> init;
    CComPtr<IShellItemArray> array;
    EXPCMDSTATE result = (EXPCMDSTATE)-1;

    if (FAILED(CoCreateInstance(CLSID_PinToFrequentCommand, NULL, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARG(IExplorerCommandState, &state))))
        return result;
    if (SUCCEEDED(state->QueryInterface(IID_PPV_ARG(IInitializeCommand, &init))))
        init->Initialize(verb, NULL);
    if (SUCCEEDED(MakeArray(item, &array)))
        state->GetState(array, TRUE, &result);
    return result;
}

static HRESULT RunVerb(PCWSTR verb, IShellItem *item)
{
    CComPtr<IExecuteCommand> exec;
    CComPtr<IInitializeCommand> init;
    CComPtr<IObjectWithSelection> selection;
    CComPtr<IShellItemArray> array;
    HRESULT hr;

    hr = CoCreateInstance(CLSID_PinToFrequentCommand, NULL, CLSCTX_INPROC_SERVER, IID_PPV_ARG(IExecuteCommand, &exec));
    if (FAILED(hr))
        return hr;
    if (SUCCEEDED(exec->QueryInterface(IID_PPV_ARG(IInitializeCommand, &init))))
        init->Initialize(verb, NULL);
    hr = MakeArray(item, &array);
    if (SUCCEEDED(hr))
        hr = exec->QueryInterface(IID_PPV_ARG(IObjectWithSelection, &selection));
    if (SUCCEEDED(hr))
        hr = selection->SetSelection(array);
    if (SUCCEEDED(hr))
        hr = exec->Execute();
    return hr;
}

static void TestRegistration(void)
{
    WCHAR value[64];
    DWORD cb = sizeof(value);

    ok_long(RegGetValueW(HKEY_CLASSES_ROOT, L"Folder\\shell\\pintohome\\command", L"DelegateExecute", RRF_RT_REG_SZ,
                         NULL, value, &cb), ERROR_SUCCESS);
    ok(!lstrcmpiW(value, L"{B455F46E-E4AF-4035-B0A4-CF18D2F6F28E}"), "pintohome DelegateExecute %S\n", value);
    cb = sizeof(value);
    ok_long(RegGetValueW(HKEY_CLASSES_ROOT, L"Folder\\shell\\unpinfromhome", L"CommandStateHandler", RRF_RT_REG_SZ,
                         NULL, value, &cb), ERROR_SUCCESS);
    ok(!lstrcmpiW(value, L"{B455F46E-E4AF-4035-B0A4-CF18D2F6F28E}"), "unpinfromhome CommandStateHandler %S\n", value);
}

static void TestDefaultsAndVerbs(void)
{
    CComPtr<IShellItem> documents, folder, file;
    QuickAccess::EntryList *list = (QuickAccess::EntryList *)HeapAlloc(GetProcessHeap(), 0, sizeof(*list));
    WCHAR szDir[MAX_PATH], szFile[MAX_PATH];
    HANDLE hFile;

    if (!list)
        return;
    ResetStore();
    QuickAccess::Load(list);
    ok_int(list->Count, 6);
    ok(SUCCEEDED(SHGetKnownFolderItem(FOLDERID_Documents, KF_FLAG_DEFAULT, NULL, IID_PPV_ARG(IShellItem, &documents))),
       "no Documents item\n");
    if (!documents)
        goto done;

    /* The defaults are pinned: only Unpin is offered */
    ok_long(VerbState(L"pintohome", documents), ECS_HIDDEN);
    ok_long(VerbState(L"unpinfromhome", documents), ECS_ENABLED);

    /* Unpin a default: it leaves the store, which is now written explicitly */
    ok_hr(RunVerb(L"unpinfromhome", documents), S_OK);
    QuickAccess::Load(list);
    ok_int(list->Count, 5);
    ok(!QuickAccess::IsPinned(documents), "Documents still pinned\n");
    ok_long(VerbState(L"pintohome", documents), ECS_ENABLED);
    ok_long(VerbState(L"unpinfromhome", documents), ECS_HIDDEN);
    ok_hr(RunVerb(L"unpinfromhome", documents), S_FALSE);

    /* Pin it back: appended at the end, by known-folder id */
    ok_hr(RunVerb(L"pintohome", documents), S_OK);
    QuickAccess::Load(list);
    ok_int(list->Count, 6);
    ok(list->Count && !_wcsnicmp(list->Entries[list->Count - 1], L"knownfolder:", 12), "last entry %S\n",
       list->Count ? list->Entries[list->Count - 1] : L"");

    /* An ordinary folder is stored by path; a file cannot be pinned */
    GetTempPathW(_countof(szDir), szDir);
    PathAppendW(szDir, L"QuickAccessPinTest");
    CreateDirectoryW(szDir, NULL);
    StringCchPrintfW(szFile, _countof(szFile), L"%s\\file.txt", szDir);
    hFile = CreateFileW(szFile, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (hFile != INVALID_HANDLE_VALUE)
        CloseHandle(hFile);
    ok_hr(SHCreateItemFromParsingName(szDir, NULL, IID_PPV_ARG(IShellItem, &folder)), S_OK);
    ok_hr(SHCreateItemFromParsingName(szFile, NULL, IID_PPV_ARG(IShellItem, &file)), S_OK);
    if (folder)
    {
        ok_long(VerbState(L"pintohome", folder), ECS_ENABLED);
        ok_hr(RunVerb(L"pintohome", folder), S_OK);
        QuickAccess::Load(list);
        ok_int(list->Count, 7);
        ok(list->Count && !lstrcmpiW(list->Entries[list->Count - 1], szDir), "last entry %S\n",
           list->Count ? list->Entries[list->Count - 1] : L"");
        ok_long(VerbState(L"unpinfromhome", folder), ECS_ENABLED);
        ok_hr(RunVerb(L"unpinfromhome", folder), S_OK);
        ok(!QuickAccess::IsPinned(folder), "temp folder still pinned\n");
    }
    if (file)
    {
        ok_long(VerbState(L"pintohome", file), ECS_HIDDEN);
        ok_long(VerbState(L"unpinfromhome", file), ECS_HIDDEN);
    }
    folder.Release();
    file.Release();
    DeleteFileW(szFile);
    RemoveDirectoryW(szDir);

done:
    HeapFree(GetProcessHeap(), 0, list);
}

/* Everything unpinned is an empty list, not the defaults */
static void TestEmptyStore(void)
{
    QuickAccess::EntryList *list = (QuickAccess::EntryList *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*list));

    if (!list)
        return;
    ok_hr(QuickAccess::Save(list), S_OK);
    list->Count = 99;
    QuickAccess::Load(list);
    ok_int(list->Count, 0);
    HeapFree(GetProcessHeap(), 0, list);
}

START_TEST(QuickAccessPin)
{
    HKEY hKey;

    if (RegOpenKeyExW(HKEY_CLASSES_ROOT, L"Folder\\shell\\unpinfromhome", 0, KEY_READ, &hKey) != ERROR_SUCCESS)
    {
        skip("Orosi Quick access store not present (unpinfromhome verb missing)\n");
        return;
    }
    RegCloseKey(hKey);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    SaveStore();
    TestRegistration();
    TestDefaultsAndVerbs();
    TestEmptyStore();
    RestoreStore();
    CoUninitialize();
}
