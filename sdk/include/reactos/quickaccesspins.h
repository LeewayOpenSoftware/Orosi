/*
 * PROJECT:     Orosi shell
 * LICENSE:     GPL-3.0-or-later
 * PURPOSE:     Quick access pinned-folder store (pintohome / unpinfromhome)
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 *
 * Language: C++ (header-only, shared by shell32 and explorerframe so the verb
 * handler and the navigation pane read and write one store).
 *
 * The store is per user: HKCU\Software\Microsoft\Windows\CurrentVersion\Explorer\QuickAccess,
 * value "Pinned" (REG_MULTI_SZ), one entry per pinned folder in display order. A known
 * folder is stored as "knownfolder:{GUID}" so it follows a redirected location; any
 * other folder is stored by its desktop-absolute parsing name. With no "Pinned" value
 * the defaults apply (Desktop, Downloads, Documents, Pictures, Music, Videos); an empty
 * value means the user unpinned everything. Writers broadcast WM_SETTINGCHANGE with
 * lParam "QuickAccess" so every open Explorer window rebuilds its pane.
 */

#pragma once

#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <strsafe.h>

#define QUICKACCESS_KEY        L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\QuickAccess"
#define QUICKACCESS_VALUE      L"Pinned"
#define QUICKACCESS_CHANGED    L"QuickAccess"
#define QUICKACCESS_MAX_PINS   64
#define QUICKACCESS_ENTRY_CCH  (MAX_PATH * 2)

namespace QuickAccess
{

static const KNOWNFOLDERID *const DefaultFolders[] =
{
    &FOLDERID_Desktop, &FOLDERID_Downloads, &FOLDERID_Documents, &FOLDERID_Pictures, &FOLDERID_Music,
    &FOLDERID_Videos
};

struct EntryList
{
    WCHAR Entries[QUICKACCESS_MAX_PINS][QUICKACCESS_ENTRY_CCH];
    UINT Count;
};

static inline void
KnownFolderEntry(REFKNOWNFOLDERID id, PWSTR pszEntry, SIZE_T cch)
{
    WCHAR szGuid[40];

    StringFromGUID2(id, szGuid, _countof(szGuid));
    StringCchPrintfW(pszEntry, cch, L"knownfolder:%s", szGuid);
}

static inline void
LoadDefaults(EntryList *list)
{
    list->Count = 0;
    for (UINT i = 0; i < _countof(DefaultFolders); i++)
        KnownFolderEntry(*DefaultFolders[i], list->Entries[list->Count++], QUICKACCESS_ENTRY_CCH);
}

/* Reads the store; FALSE only when the value exists but cannot be read (the defaults are then used). */
static inline BOOL
Load(EntryList *list)
{
    HKEY hKey;
    DWORD type = 0, cb = 0;
    PWSTR buffer;
    BOOL fOk = TRUE;

    list->Count = 0;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, QUICKACCESS_KEY, 0, KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS)
    {
        LoadDefaults(list);
        return TRUE;
    }
    if (RegQueryValueExW(hKey, QUICKACCESS_VALUE, NULL, &type, NULL, &cb) != ERROR_SUCCESS)
    {
        RegCloseKey(hKey);
        LoadDefaults(list);
        return TRUE;
    }
    buffer = (type == REG_MULTI_SZ && cb <= 1024 * 1024) ?
             (PWSTR)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, cb + 2 * sizeof(WCHAR)) : NULL;
    if (!buffer || RegQueryValueExW(hKey, QUICKACCESS_VALUE, NULL, &type, (LPBYTE)buffer, &cb) != ERROR_SUCCESS ||
        type != REG_MULTI_SZ)
    {
        fOk = FALSE;
        LoadDefaults(list);
    }
    else
    {
        /* buffer carries two extra zero characters, so the walk ends even on an unterminated value */
        for (PCWSTR p = buffer; *p && list->Count < QUICKACCESS_MAX_PINS; p += lstrlenW(p) + 1)
        {
            if (SUCCEEDED(StringCchCopyW(list->Entries[list->Count], QUICKACCESS_ENTRY_CCH, p)))
                list->Count++;
        }
    }
    if (buffer)
        HeapFree(GetProcessHeap(), 0, buffer);
    RegCloseKey(hKey);
    return fOk;
}

static inline HRESULT
Save(const EntryList *list)
{
    HKEY hKey;
    SIZE_T cch = 1;
    PWSTR buffer, p;
    LSTATUS status;

    for (UINT i = 0; i < list->Count; i++)
        cch += lstrlenW(list->Entries[i]) + 1;
    buffer = (PWSTR)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, (cch + 1) * sizeof(WCHAR));
    if (!buffer)
        return E_OUTOFMEMORY;
    p = buffer;
    for (UINT i = 0; i < list->Count; i++)
    {
        SIZE_T len = lstrlenW(list->Entries[i]) + 1;
        CopyMemory(p, list->Entries[i], len * sizeof(WCHAR));
        p += len;
    }
    /* An empty list is a single terminator: "nothing pinned", unlike a missing value */
    status = RegCreateKeyExW(HKEY_CURRENT_USER, QUICKACCESS_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &hKey, NULL);
    if (status == ERROR_SUCCESS)
    {
        status = RegSetValueExW(hKey, QUICKACCESS_VALUE, 0, REG_MULTI_SZ, (const BYTE *)buffer,
                                (DWORD)((list->Count ? cch : 2) * sizeof(WCHAR)));
        RegCloseKey(hKey);
    }
    HeapFree(GetProcessHeap(), 0, buffer);
    if (status != ERROR_SUCCESS)
        return HRESULT_FROM_WIN32(status);
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)QUICKACCESS_CHANGED,
                        SMTO_ABORTIFHUNG | SMTO_NOTIMEOUTIFNOTHUNG, 2000, NULL);
    return S_OK;
}

/* Resolves a stored entry to a shell item (NULL for a folder that no longer exists). */
static inline HRESULT
EntryToItem(PCWSTR pszEntry, IShellItem **ppItem)
{
    *ppItem = NULL;
    if (!_wcsnicmp(pszEntry, L"knownfolder:", 12))
    {
        KNOWNFOLDERID id;
        HRESULT hr = CLSIDFromString((LPOLESTR)(pszEntry + 12), &id);
        if (FAILED(hr))
            return hr;
        return SHGetKnownFolderItem(id, KF_FLAG_DEFAULT, NULL, IID_IShellItem, (void **)ppItem);
    }
    return SHCreateItemFromParsingName(pszEntry, NULL, IID_IShellItem, (void **)ppItem);
}

/* The store entry for an item: a default known folder by GUID, anything else by parsing name. */
static inline HRESULT
ItemToEntry(IShellItem *item, PWSTR pszEntry, SIZE_T cch)
{
    PWSTR pszName = NULL;
    HRESULT hr = item->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &pszName);

    if (FAILED(hr))
        return hr;
    for (UINT i = 0; i < _countof(DefaultFolders); i++)
    {
        IShellItem *known = NULL;
        PWSTR pszKnown = NULL;
        BOOL same = FALSE;

        if (SUCCEEDED(SHGetKnownFolderItem(*DefaultFolders[i], KF_FLAG_DEFAULT, NULL, IID_IShellItem, (void **)&known)))
        {
            if (SUCCEEDED(known->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &pszKnown)))
            {
                same = !lstrcmpiW(pszKnown, pszName);
                CoTaskMemFree(pszKnown);
            }
            known->Release();
        }
        if (same)
        {
            CoTaskMemFree(pszName);
            KnownFolderEntry(*DefaultFolders[i], pszEntry, cch);
            return S_OK;
        }
    }
    hr = StringCchCopyW(pszEntry, cch, pszName);
    CoTaskMemFree(pszName);
    return hr;
}

static inline INT
Find(const EntryList *list, PCWSTR pszEntry)
{
    for (UINT i = 0; i < list->Count; i++)
    {
        if (!lstrcmpiW(list->Entries[i], pszEntry))
            return (INT)i;
    }
    return -1;
}

static inline BOOL
IsPinned(IShellItem *item)
{
    EntryList *list = (EntryList *)HeapAlloc(GetProcessHeap(), 0, sizeof(EntryList));
    WCHAR szEntry[QUICKACCESS_ENTRY_CCH];
    BOOL pinned = FALSE;

    if (!list)
        return FALSE;
    Load(list);
    if (SUCCEEDED(ItemToEntry(item, szEntry, _countof(szEntry))))
        pinned = Find(list, szEntry) >= 0;
    HeapFree(GetProcessHeap(), 0, list);
    return pinned;
}

/* Pins (appended at the end, as Windows does) or unpins one folder. S_FALSE: already in that state. */
static inline HRESULT
SetPinned(IShellItem *item, BOOL pin)
{
    EntryList *list = (EntryList *)HeapAlloc(GetProcessHeap(), 0, sizeof(EntryList));
    WCHAR szEntry[QUICKACCESS_ENTRY_CCH];
    HRESULT hr;
    INT index;

    if (!list)
        return E_OUTOFMEMORY;
    Load(list);
    hr = ItemToEntry(item, szEntry, _countof(szEntry));
    if (SUCCEEDED(hr))
    {
        index = Find(list, szEntry);
        if (pin && index < 0)
        {
            if (list->Count >= QUICKACCESS_MAX_PINS)
                hr = HRESULT_FROM_WIN32(ERROR_TOO_MANY_NAMES);
            else
            {
                hr = StringCchCopyW(list->Entries[list->Count], QUICKACCESS_ENTRY_CCH, szEntry);
                if (SUCCEEDED(hr))
                {
                    list->Count++;
                    hr = Save(list);
                }
            }
        }
        else if (!pin && index >= 0)
        {
            MoveMemory(list->Entries[index], list->Entries[index + 1],
                       (list->Count - index - 1) * sizeof(list->Entries[0]));
            list->Count--;
            hr = Save(list);
        }
        else
        {
            hr = S_FALSE;
        }
    }
    HeapFree(GetProcessHeap(), 0, list);
    return hr;
}

} // namespace QuickAccess
