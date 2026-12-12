/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Test enumerating a file system folder that no longer exists ("Location is not available")
 * COPYRIGHT:   Copyright 2026 Leeway Open Software <281492504+LeewayOpenSoftware@users.noreply.github.com>
 */

#include "shelltest.h"

typedef struct
{
    DWORD dwThreadId;
    HWND hwndDialog;
    RECT rcClient;
    WCHAR szTitle[128];
} WATCH;

static BOOL CALLBACK FindDialog(HWND hwnd, LPARAM lParam)
{
    WCHAR szClass[16];

    GetClassNameW(hwnd, szClass, _countof(szClass));
    if (IsWindowVisible(hwnd) && !lstrcmpW(szClass, L"#32770"))
    {
        *(HWND *)lParam = hwnd;
        return FALSE;
    }
    return TRUE;
}

static DWORD WINAPI WatchThread(LPVOID pv)
{
    WATCH *pWatch = (WATCH *)pv;
    HWND hwnd = NULL;

    for (int i = 0; i < 100 && !hwnd; i++)
    {
        Sleep(50);
        EnumThreadWindows(pWatch->dwThreadId, FindDialog, (LPARAM)&hwnd);
    }
    if (!hwnd)
        return 0;
    Sleep(300);
    pWatch->hwndDialog = hwnd;
    GetClientRect(hwnd, &pWatch->rcClient);
    GetWindowTextW(hwnd, pWatch->szTitle, _countof(pWatch->szTitle));
    PostMessageW(hwnd, TDM_CLICK_BUTTON, IDOK, 0);
    Sleep(1000);
    if (IsWindow(hwnd))
        PostMessageW(hwnd, WM_COMMAND, IDOK, 0);
    return 0;
}

START_TEST(FSFolderGone)
{
    WCHAR szTemp[MAX_PATH], szDir[MAX_PATH];
    CComPtr<IShellFolder> psfDesktop, psfGone;
    CComHeapPtr<ITEMIDLIST> pidl;
    CComPtr<IEnumIDList> penum;
    WATCH Watch = { GetCurrentThreadId() };
    HANDLE hThread;
    HWND hwndOwner;
    HRESULT hr;
    HDC hdc;
    int dpi;

    CoInitialize(NULL);
    GetTempPathW(_countof(szTemp), szTemp);
    wsprintfW(szDir, L"%sFSFolderGone-%lu", szTemp, GetCurrentProcessId());
    ok(CreateDirectoryW(szDir, NULL), "CreateDirectoryW failed with %lu\n", GetLastError());

    hr = SHGetDesktopFolder(&psfDesktop);
    ok_hr(hr, S_OK);
    hr = psfDesktop->ParseDisplayName(NULL, NULL, szDir, NULL, &pidl, NULL);
    ok_hr(hr, S_OK);
    hr = psfDesktop->BindToObject(pidl, NULL, IID_IShellFolder, (void **)&psfGone);
    ok_hr(hr, S_OK);
    RemoveDirectoryW(szDir);
    if (FAILED(hr))
    {
        CoUninitialize();
        return;
    }

    /* Windows 11: without a window the error comes back as it is */
    hr = psfGone->EnumObjects(NULL, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS, &penum);
    ok_hr(hr, HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND));
    ok(penum == NULL, "enumerator %p\n", (IEnumIDList *)penum);
    penum.Release();

    /* With a window: a size-to-content task dialog, then ERROR_CANCELLED */
    hwndOwner = CreateWindowExW(0, L"Static", L"owner", WS_POPUP, 0, 0, 100, 100, NULL, NULL, NULL, NULL);
    hThread = CreateThread(NULL, 0, WatchThread, &Watch, 0, NULL);
    hr = psfGone->EnumObjects(hwndOwner, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS, &penum);
    ok_hr(hr, HRESULT_FROM_WIN32(ERROR_CANCELLED));
    ok(penum == NULL, "enumerator %p\n", (IEnumIDList *)penum);
    WaitForSingleObject(hThread, 10000);
    CloseHandle(hThread);
    DestroyWindow(hwndOwner);

    hdc = GetDC(NULL);
    dpi = GetDeviceCaps(hdc, LOGPIXELSX);
    ReleaseDC(NULL, hdc);
    ok(Watch.hwndDialog != NULL, "no dialog was shown\n");
    ok(Watch.szTitle[0] != 0, "the dialog has no title\n");
    ok(abs(Watch.rcClient.right - MulDiv(556, dpi, 96)) <= 4, "dialog client width %ld, expected %d\n",
       Watch.rcClient.right, MulDiv(556, dpi, 96));

    CoUninitialize();
}
