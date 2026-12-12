/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Test the width of a task dialog with and without TDF_SIZE_TO_CONTENT
 * COPYRIGHT:   Copyright 2026 Leeway Open Software <281492504+LeewayOpenSoftware@users.noreply.github.com>
 */

#include "wine/test.h"

#include <windows.h>
#include <commctrl.h>

typedef HRESULT (WINAPI *FN_TaskDialogIndirect)(const TASKDIALOGCONFIG *, int *, int *, BOOL *);

typedef struct
{
    RECT rcClient;
    LONG Min;
    LONG Max;
    BOOL Created;
} SIZE_RESULT;

static HRESULT CALLBACK
SizeCallback(HWND hwnd, UINT uNotification, WPARAM wParam, LPARAM lParam, LONG_PTR lpRefData)
{
    SIZE_RESULT *Result = (SIZE_RESULT *)lpRefData;

    if (uNotification == TDN_CREATED)
    {
        HDC hdc = GetDC(NULL);
        int dpi = GetDeviceCaps(hdc, LOGPIXELSX);

        ReleaseDC(NULL, hdc);
        Result->Created = TRUE;
        GetClientRect(hwnd, &Result->rcClient);
        Result->Min = MulDiv(350, dpi, 96);
        Result->Max = MulDiv(556, dpi, 96);
        PostMessageW(hwnd, TDM_CLICK_BUTTON, IDOK, 0);
    }
    return S_OK;
}

static LONG
GetClientWidth(FN_TaskDialogIndirect pTaskDialogIndirect, PCWSTR pszContent, DWORD dwFlags, SIZE_RESULT *Result)
{
    TASKDIALOGCONFIG Config;
    int Button = 0;
    HRESULT hr;

    ZeroMemory(&Config, sizeof(Config));
    ZeroMemory(Result, sizeof(*Result));
    Config.cbSize = sizeof(Config);
    Config.hInstance = GetModuleHandleW(NULL);
    Config.dwFlags = dwFlags;
    Config.pszWindowTitle = L"TaskDialogSize";
    Config.pszMainIcon = TD_ERROR_ICON;
    Config.pszContent = pszContent;
    Config.dwCommonButtons = TDCBF_OK_BUTTON;
    Config.pfCallback = SizeCallback;
    Config.lpCallbackData = (LONG_PTR)Result;

    hr = pTaskDialogIndirect(&Config, &Button, NULL, NULL);
    ok(hr == S_OK, "TaskDialogIndirect returned 0x%08lx\n", hr);
    ok(Result->Created, "the dialog was not created\n");
    return Result->rcClient.right - Result->rcClient.left;
}

START_TEST(TaskDialogSize)
{
    static const WCHAR s_Words[] = L"Lorem ipsum dolor sit amet, consectetur adipiscing elit, sed do eiusmod tempor "
                                   L"incididunt ut labore et dolore magna aliqua. ";
    FN_TaskDialogIndirect pTaskDialogIndirect;
    HMODULE hComctl32 = LoadLibraryW(L"comctl32.dll");
    WCHAR szText[401];
    SIZE_RESULT Result;
    LONG Width;
    UINT i;

    pTaskDialogIndirect = (FN_TaskDialogIndirect)GetProcAddress(hComctl32, "TaskDialogIndirect");
    if (!pTaskDialogIndirect)
    {
        skip("TaskDialogIndirect is not available\n");
        return;
    }

    for (i = 0; i < _countof(szText) - 1; i++)
        szText[i] = s_Words[i % (_countof(s_Words) - 1)];
    szText[i] = 0;

    /* Windows 11 at 96 DPI: a 350 pixel client by default; TDF_SIZE_TO_CONTENT grows with the content up to 556 */
    Width = GetClientWidth(pTaskDialogIndirect, szText, 0, &Result);
    ok(abs(Width - Result.Min) <= 2, "default width %ld, expected %ld\n", Width, Result.Min);

    szText[30] = 0;
    Width = GetClientWidth(pTaskDialogIndirect, szText, TDF_SIZE_TO_CONTENT, &Result);
    ok(abs(Width - Result.Min) <= 2, "short content width %ld, expected %ld\n", Width, Result.Min);
    szText[30] = s_Words[30];

    szText[70] = 0;
    Width = GetClientWidth(pTaskDialogIndirect, szText, TDF_SIZE_TO_CONTENT, &Result);
    ok(Width > Result.Min + 2 && Width < Result.Max - 2, "medium content width %ld, expected between %ld and %ld\n",
       Width, Result.Min, Result.Max);
    szText[70] = s_Words[70 % (_countof(s_Words) - 1)];

    Width = GetClientWidth(pTaskDialogIndirect, szText, TDF_SIZE_TO_CONTENT, &Result);
    ok(abs(Width - Result.Max) <= 2, "long content width %ld, expected %ld\n", Width, Result.Max);
}
