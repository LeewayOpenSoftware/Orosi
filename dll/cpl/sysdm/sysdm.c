/*
 * PROJECT:     ReactOS System Control Panel Applet
 * LICENSE:     GPL - See COPYING in the top level directory
 * FILE:        dll/cpl/sysdm/sysdm.c
 * PURPOSE:     dll entry file
 * COPYRIGHT:   Copyright Thomas Weidenmueller <w3seek@reactos.org>
 *
 */

#include "precomp.h"

#include <regstr.h>

static LONG APIENTRY SystemApplet(HWND hwnd, UINT uMsg, LPARAM wParam, LPARAM lParam);
HINSTANCE hApplet = 0;

/* Applets */
APPLET Applets[NUM_APPLETS] =
{
    {IDI_CPLSYSTEM, IDS_CPLSYSTEMNAME, IDS_CPLSYSTEMDESCRIPTION, SystemApplet}
};

#define MAX_SYSTEM_PAGES    32


INT __cdecl
ResourceMessageBox(
    _In_opt_ HINSTANCE hInstance,
    _In_opt_ HWND hwnd,
    _In_ UINT uType,
    _In_ UINT uCaption,
    _In_ UINT uText,
    ...)
{
    va_list args;
    WCHAR szCaption[MAX_STR_LENGTH];
    WCHAR szText[MAX_STR_LENGTH];
    WCHAR szCookedText[2*MAX_STR_LENGTH];

    LoadStringW(hInstance, uCaption, szCaption, _countof(szCaption));
    LoadStringW(hInstance, uText, szText, _countof(szText));

    va_start(args, uText);
    StringCchVPrintfW(szCookedText, _countof(szCookedText),
                      szText, args);
    va_end(args);

    return MessageBoxW(hwnd,
                       szCookedText,
                       szCaption,
                       uType);
}


static BOOL CALLBACK
PropSheetAddPage(HPROPSHEETPAGE hpage, LPARAM lParam)
{
    PROPSHEETHEADER *ppsh = (PROPSHEETHEADER *)lParam;
    if (ppsh != NULL && ppsh->nPages < MAX_SYSTEM_PAGES)
    {
        ppsh->phpage[ppsh->nPages++] = hpage;
        return TRUE;
    }

    return FALSE;
}

static BOOL
InitPropSheetPage(PROPSHEETHEADER *ppsh, WORD idDlg, DLGPROC DlgProc)
{
    HPROPSHEETPAGE hPage;
    PROPSHEETPAGE psp;

    if (ppsh->nPages < MAX_SYSTEM_PAGES)
    {
        ZeroMemory(&psp, sizeof(psp));
        psp.dwSize = sizeof(psp);
        psp.dwFlags = PSP_DEFAULT;
        psp.hInstance = hApplet;
        psp.pszTemplate = MAKEINTRESOURCE(idDlg);
        psp.pfnDlgProc = DlgProc;

        hPage = CreatePropertySheetPage(&psp);
        if (hPage != NULL)
        {
            return PropSheetAddPage(hPage, (LPARAM)ppsh);
        }
    }

    return FALSE;
}

/* Records the sheet index of page number N when the statement added a page */
#define ADD_SYSDM_PAGE(N, Statement)                \
    do                                              \
    {                                               \
        nBefore = psh.nPages;                       \
        Statement;                                  \
        if (psh.nPages > nBefore)                   \
            PageIndex[(N)] = (INT)nBefore;          \
    } while (0)

typedef HPROPSHEETPAGE (WINAPI *PCreateNetIDPropertyPage)(VOID);

static HMODULE
AddNetIdPage(PROPSHEETHEADER *ppsh)
{
    HPROPSHEETPAGE hPage;
    HMODULE hMod;
    PCreateNetIDPropertyPage pCreateNetIdPage;

    hMod = LoadLibrary(TEXT("netid.dll"));
    if (hMod != NULL)
    {
        pCreateNetIdPage = (PCreateNetIDPropertyPage)GetProcAddress(hMod,
                                                                    "CreateNetIDPropertyPage");
        if (pCreateNetIdPage != NULL)
        {
            hPage = pCreateNetIdPage();
            if (hPage == NULL)
                goto Fail;

            if (!PropSheetAddPage(hPage, (LPARAM)ppsh))
            {
                DestroyPropertySheetPage(hPage);
                goto Fail;
            }
        }
        else
        {
Fail:
            FreeLibrary(hMod);
            hMod = NULL;
        }
    }

    return hMod;
}

static int CALLBACK
PropSheetProc(HWND hwndDlg, UINT uMsg, LPARAM lParam)
{
    // NOTE: This callback is needed to set large icon correctly.
    HICON hIcon;
    switch (uMsg)
    {
        case PSCB_INITIALIZED:
        {
            hIcon = LoadIconW(hApplet, MAKEINTRESOURCEW(IDI_CPLSYSTEM));
            SendMessageW(hwndDlg, WM_SETICON, ICON_BIG, (LPARAM)hIcon);
            break;
        }
    }
    return 0;
}

/* First Applet */
LONG CALLBACK
SystemApplet(HWND hwnd, UINT uMsg, LPARAM wParam, LPARAM lParam)
{
    HPROPSHEETPAGE hpsp[MAX_SYSTEM_PAGES];
    PROPSHEETHEADER psh;
    HMODULE hNetIdDll;
    HPSXA hpsxa = NULL;
    INT nPage = 0;
    INT PageIndex[6];
    UINT nBefore, nBuiltIn, i;
    LONG Ret;
    static INITCOMMONCONTROLSEX icc = {sizeof(INITCOMMONCONTROLSEX), ICC_LINK_CLASS};

    if (!InitCommonControlsEx(&icc))
        return 0;

    if (uMsg == CPL_STARTWPARMSW && lParam != 0)
    {
        nPage = _wtoi((PWSTR)lParam);
    }

    if (nPage == -1)
    {
        ShowPerformanceOptions(hwnd);
        return TRUE;
    }

    /* the license terms, from the System page of the Control Panel */
    if (nPage == -2)
    {
        DialogBoxW(hApplet, MAKEINTRESOURCEW(IDD_LICENCE), hwnd, LicenceDlgProc);
        return TRUE;
    }

    /* roll back the last Orosi update: started elevated from the System Protection page */
    if (nPage == -3)
    {
        DialogBoxW(hApplet, MAKEINTRESOURCEW(IDD_REVERTUPDATE), hwnd, RevertUpdateDlgProc);
        return TRUE;
    }

    ZeroMemory(&psh, sizeof(PROPSHEETHEADER));
    psh.dwSize = sizeof(PROPSHEETHEADER);
    psh.dwFlags =  PSH_PROPTITLE | PSH_USEICONID | PSH_USECALLBACK;
    psh.hwndParent = hwnd;
    psh.hInstance = hApplet;
    psh.pszIcon = MAKEINTRESOURCEW(IDI_CPLSYSTEM);
    psh.pszCaption = MAKEINTRESOURCE(IDS_CPLSYSTEMNAME);
    psh.nPages = 0;
    psh.nStartPage = 0;
    psh.phpage = hpsp;
    psh.pfnCallback = PropSheetProc;

    /* sysdm.cpl,,N uses the Windows page numbers: 0 General, 1 Computer Name, 2 Hardware, 3 Advanced,
     * 4 System Protection, 5 Remote. A page that failed to load (netid.dll) shifts the ones after it, so
     * each number is mapped to the index its page really got. */
    for (i = 0; i < _countof(PageIndex); i++)
        PageIndex[i] = -1;
    ADD_SYSDM_PAGE(0, InitPropSheetPage(&psh, IDD_PROPPAGEGENERAL, GeneralPageProc));
    ADD_SYSDM_PAGE(1, hNetIdDll = AddNetIdPage(&psh));
    ADD_SYSDM_PAGE(2, InitPropSheetPage(&psh, IDD_PROPPAGEHARDWARE, HardwarePageProc));
    ADD_SYSDM_PAGE(3, InitPropSheetPage(&psh, IDD_PROPPAGEADVANCED, AdvancedPageProc));
    ADD_SYSDM_PAGE(4, InitPropSheetPage(&psh, IDD_PROPPAGEPROTECTION, ProtectionPageProc));
    ADD_SYSDM_PAGE(5, InitPropSheetPage(&psh, IDD_PROPPAGEREMOTE, RemotePageProc));

    nBuiltIn = psh.nPages;

    /* Load additional pages provided by shell extensions */
    hpsxa = SHCreatePropSheetExtArray(HKEY_LOCAL_MACHINE, REGSTR_PATH_CONTROLSFOLDER TEXT("\\System"), MAX_SYSTEM_PAGES - psh.nPages);
    if (hpsxa != NULL)
    {
        SHAddFromPropSheetExtArray(hpsxa, PropSheetAddPage, (LPARAM)&psh);
    }

    if (nPage > 0 && nPage < (INT)_countof(PageIndex))
    {
        if (PageIndex[nPage] >= 0)
            psh.nStartPage = PageIndex[nPage];
    }
    else if (nPage >= (INT)_countof(PageIndex) &&
             nBuiltIn + (UINT)(nPage - _countof(PageIndex)) < psh.nPages)
    {
        /* page 6 is the first shell extension page, whichever built-in pages loaded */
        psh.nStartPage = nBuiltIn + (UINT)(nPage - _countof(PageIndex));
    }

    Ret = (LONG)(PropertySheet(&psh) != -1);

    if (hpsxa != NULL)
    {
        SHDestroyPropSheetExtArray(hpsxa);
    }

    if (hNetIdDll != NULL)
        FreeLibrary(hNetIdDll);

    return Ret;
}

/* Control Panel Callback */
LONG CALLBACK
CPlApplet(HWND hwndCPl,
          UINT uMsg,
          LPARAM lParam1,
          LPARAM lParam2)
{
    UINT i = (UINT)lParam1;

    UNREFERENCED_PARAMETER(hwndCPl);

    switch (uMsg)
    {
        case CPL_INIT:
            return TRUE;

        case CPL_GETCOUNT:
            return NUM_APPLETS;

        case CPL_INQUIRE:
            if (i < NUM_APPLETS)
            {
                 CPLINFO *CPlInfo = (CPLINFO*)lParam2;
                 CPlInfo->lData = 0;
                 CPlInfo->idIcon = Applets[i].idIcon;
                 CPlInfo->idName = Applets[i].idName;
                 CPlInfo->idInfo = Applets[i].idDescription;
            }
            else
            {
                return TRUE;
            }
            break;

        case CPL_DBLCLK:
            if (i < NUM_APPLETS)
                Applets[i].AppletProc(hwndCPl, uMsg, lParam1, lParam2);
            else
                return TRUE;
            break;

        case CPL_STARTWPARMSW:
            if (i < NUM_APPLETS)
                return Applets[i].AppletProc(hwndCPl, uMsg, lParam1, lParam2);
            break;
    }

    return FALSE;
}


BOOL WINAPI
DllMain(HINSTANCE hinstDLL,
        DWORD dwReason,
        LPVOID lpvReserved)
{
    UNREFERENCED_PARAMETER(lpvReserved);

    switch (dwReason)
    {
        case DLL_PROCESS_ATTACH:
        case DLL_THREAD_ATTACH:
            hApplet = hinstDLL;
            break;
    }

    return TRUE;
}
