/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Test the Vista+ MessageBox layout (content area, button band, right-aligned buttons)
 * COPYRIGHT:   Copyright 2026 Leeway Open Software <281492504+LeewayOpenSoftware@users.noreply.github.com>
 */

#include "precomp.h"

static const WCHAR s_Caption[] = L"MessageBoxLayout test";
static const WCHAR s_Text[] = L"The system cannot find the file specified.";
static PCWSTR g_pszText = s_Text;

typedef struct _CHILDREN
{
    HWND hwndIcon;
    HWND hwndText;
    HWND hwndButton;
} CHILDREN;

static DWORD WINAPI MessageBoxThread(LPVOID Param)
{
    return MessageBoxW(NULL, g_pszText, s_Caption, (UINT)(ULONG_PTR)Param);
}

static BOOL CALLBACK FindChildren(HWND hwnd, LPARAM lParam)
{
    CHILDREN *pChildren = (CHILDREN *)lParam;
    WCHAR szClass[16];
    LONG Style = GetWindowLongW(hwnd, GWL_STYLE);

    GetClassNameW(hwnd, szClass, _countof(szClass));
    if (!lstrcmpiW(szClass, L"Button"))
        pChildren->hwndButton = hwnd;
    else if (!lstrcmpiW(szClass, L"Static") && (Style & SS_TYPEMASK) == SS_ICON)
        pChildren->hwndIcon = hwnd;
    else if (!lstrcmpiW(szClass, L"Static"))
        pChildren->hwndText = hwnd;
    return TRUE;
}

static HWND WaitForMessageBox(void)
{
    HWND hwnd = NULL;
    DWORD i;

    for (i = 0; i < 100 && !hwnd; i++)
    {
        Sleep(50);
        hwnd = FindWindowW(L"#32770", s_Caption);
    }
    return hwnd;
}

static void GetChildClientRect(HWND hwndParent, HWND hwnd, RECT *prc)
{
    GetWindowRect(hwnd, prc);
    MapWindowPoints(NULL, hwndParent, (LPPOINT)prc, 2);
}

static BOOL SameColor(COLORREF a, COLORREF b)
{
    return abs(GetRValue(a) - GetRValue(b)) <= 2 &&
           abs(GetGValue(a) - GetGValue(b)) <= 2 &&
           abs(GetBValue(a) - GetBValue(b)) <= 2;
}

static void TestLayout(UINT uType, BOOL bIcon, LONG MaxTextWidth)
{
    HANDLE hThread;
    HWND hwnd;
    CHILDREN Children = { NULL, NULL, NULL };
    RECT rcClient, rcButton, rcText, rcIcon;
    HDC hdc;
    COLORREF crTop, crBand;
    DWORD Result = 0;

    hThread = CreateThread(NULL, 0, MessageBoxThread, (LPVOID)(ULONG_PTR)uType, 0, NULL);
    ok(hThread != NULL, "CreateThread failed: %lu\n", GetLastError());
    if (!hThread)
        return;

    hwnd = WaitForMessageBox();
    ok(hwnd != NULL, "Message box not found\n");
    if (!hwnd)
    {
        TerminateThread(hThread, 0);
        CloseHandle(hThread);
        return;
    }

    EnumChildWindows(hwnd, FindChildren, (LPARAM)&Children);
    ok(Children.hwndButton != NULL, "No button\n");
    ok(Children.hwndText != NULL, "No text\n");
    ok((Children.hwndIcon != NULL) == bIcon, "Icon present %d, expected %d\n", Children.hwndIcon != NULL, bIcon);

    GetClientRect(hwnd, &rcClient);
    if (Children.hwndButton && Children.hwndText)
    {
        GetChildClientRect(hwnd, Children.hwndButton, &rcButton);
        GetChildClientRect(hwnd, Children.hwndText, &rcText);

        ok(rcClient.right - rcButton.right >= 8 && rcClient.right - rcButton.right <= 20,
           "Button right margin %ld, expected the button at the right edge\n", rcClient.right - rcButton.right);
        ok(rcClient.bottom - rcButton.bottom >= 6 && rcClient.bottom - rcButton.bottom <= 14,
           "Button bottom margin %ld\n", rcClient.bottom - rcButton.bottom);
        ok(rcButton.left > rcText.left, "Button left %ld not right of text left %ld\n", rcButton.left, rcText.left);
        ok(rcButton.top - rcText.bottom >= 20, "Gap text-button %ld, expected a content area above the band\n",
           rcButton.top - rcText.bottom);

        if (MaxTextWidth)
        {
            HDC hdcScreen = GetDC(NULL);
            LONG Max = MulDiv(MaxTextWidth, GetDeviceCaps(hdcScreen, LOGPIXELSX), 96);
            LONG LineHeight = MulDiv(13, GetDeviceCaps(hdcScreen, LOGPIXELSY), 96);

            ReleaseDC(NULL, hdcScreen);
            ok(rcText.right - rcText.left <= Max + 1 && rcText.right - rcText.left >= Max - 24,
               "Text width %ld, expected it to wrap at %ld\n", rcText.right - rcText.left, Max);
            ok(rcText.bottom - rcText.top >= 2 * LineHeight, "Text height %ld, expected more than one line\n",
               rcText.bottom - rcText.top);
        }

        if (Children.hwndIcon)
        {
            LONG IconCenter, TextCenter;

            GetChildClientRect(hwnd, Children.hwndIcon, &rcIcon);
            ok(rcIcon.left >= 12 && rcIcon.left <= 28, "Icon left %ld\n", rcIcon.left);
            ok(rcIcon.right < rcText.left, "Icon right %ld overlaps text left %ld\n", rcIcon.right, rcText.left);
            IconCenter = (rcIcon.top + rcIcon.bottom) / 2;
            TextCenter = (rcText.top + rcText.bottom) / 2;
            ok(MaxTextWidth || abs(IconCenter - TextCenter) <= 4, "Icon center %ld, text center %ld\n", IconCenter, TextCenter);
        }

        RedrawWindow(hwnd, NULL, NULL, RDW_ERASE | RDW_INVALIDATE | RDW_ALLCHILDREN | RDW_UPDATENOW);
        hdc = GetDC(hwnd);
        crTop = GetPixel(hdc, rcClient.left + 2, rcClient.top + 2);
        crBand = GetPixel(hdc, rcClient.left + 2, rcClient.bottom - 2);
        ReleaseDC(hwnd, hdc);
        ok(SameColor(crTop, GetSysColor(COLOR_WINDOW)), "Content area color 0x%06lx, expected COLOR_WINDOW 0x%06lx\n",
           crTop, GetSysColor(COLOR_WINDOW));
        ok(SameColor(crBand, GetSysColor(COLOR_3DFACE)), "Band color 0x%06lx, expected COLOR_3DFACE 0x%06lx\n",
           crBand, GetSysColor(COLOR_3DFACE));
    }

    PostMessageW(hwnd, WM_COMMAND, IDOK, 0);
    ok(WaitForSingleObject(hThread, 5000) == WAIT_OBJECT_0, "Message box did not close\n");
    GetExitCodeThread(hThread, &Result);
    ok(Result == IDOK, "MessageBoxW returned %lu\n", Result);
    CloseHandle(hThread);
}

START_TEST(MessageBoxLayout)
{
    WCHAR szLong[301];
    UINT i;

    TestLayout(MB_OK | MB_ICONWARNING, TRUE, 0);
    TestLayout(MB_OK | MB_ICONERROR, TRUE, 0);
    TestLayout(MB_OK, FALSE, 0);

    /* Windows 11 wraps the text at 371 pixels, 320 beside an icon (96 DPI), whatever the screen size */
    for (i = 0; i < _countof(szLong) - 1; i++)
        szLong[i] = (i % 6 == 5) ? L' ' : L'i';
    szLong[i] = 0;
    g_pszText = szLong;
    TestLayout(MB_OK, FALSE, 371);
    TestLayout(MB_OK | MB_ICONERROR, TRUE, 320);
    g_pszText = s_Text;
}
