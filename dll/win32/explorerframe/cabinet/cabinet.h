/*
 * PROJECT:     LiberNT Explorer
 * LICENSE:     LGPL-2.1-or-later (https://spdx.org/licenses/LGPL-2.1-or-later)
 * PURPOSE:     File Explorer window declarations
 * COPYRIGHT:   Copyright 2026 Ahmed ARIF <arif.ing@outlook.com>
 */

#pragma once

#define COBJMACROS
#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlwapi.h>
#include <shellapi.h>
#include <commctrl.h>
#include <uxtheme.h>
#include <strsafe.h>
#include <propkey.h>
#include <quickaccesspins.h>
#include "cabinet_res.h"

#ifndef IID_PPV_ARG
#define IID_PPV_ARG(Itype, ppType) IID_##Itype, reinterpret_cast<void **>((static_cast<Itype **>(ppType)))
#endif

#include "bands.h"

#define CABINET_CLASS L"CabinetWClass"
#define CABINET_MAX_TABS 32
#define CABINET_MAX_HISTORY 64

class CCabinetWindow;
struct CabinetDetailsJob;

struct CabinetTab
{
    IExplorerBrowser *Browser;
    IUnknown *Site;
    DWORD EventsCookie;
    IConnectionPoint *ViewEvents;
    DWORD ViewEventsCookie;
    PIDLIST_ABSOLUTE Pidl;
    PIDLIST_ABSOLUTE History[CABINET_MAX_HISTORY];
    int HistoryCount;
    int HistoryIndex;
    WCHAR Title[MAX_PATH];
    int IconIndex;
};

enum class CabinetCommand
{
    None = 0,
    Back,
    Forward,
    Up,
    Refresh,
    NewItem,
    Cut,
    Copy,
    Paste,
    Rename,
    Delete,
    Sort,
    View,
    More,
    Details,
    Preview,
    Properties,
    NewTab,
    ViewDetails,
    ViewLarge,
    Count
};

HINSTANCE CabinetModule();
HRESULT CabinetSite_Create(CCabinetWindow *window, IExplorerBrowser *browser, IUnknown **site);

class CCabinetWindow : public ICabinetBandHost
{
public:
    CCabinetWindow();
    ~CCabinetWindow();

    HRESULT Open(PCIDLIST_ABSOLUTE pidl, PCUITEMID_CHILD select, int showCmd);
    BOOL TranslateAcceleratorMessage(MSG *msg);

    void OnNavigationComplete(IExplorerBrowser *browser, PCIDLIST_ABSOLUTE pidl);
    void OnNavigationFailed(IExplorerBrowser *browser, PCIDLIST_ABSOLUTE pidl);
    void OnViewCreated(IExplorerBrowser *browser, IShellView *view);
    void OnSelectionChanged();
    HRESULT OnDefaultCommand(IShellView *view);
    void OnNavigationItem(IShellItem *item, BOOL newTab);
    void PaintNavigationItem(HDC dc, const RECT &rc, const NSTCCUSTOMDRAW *item);
    void OnViewEvent(DISPID dispid);

    void OnTabSelect(int index) override;
    void OnTabClose(int index) override;
    void OnTabMove(int from, int to) override;
    void OnTabMenu(int index, POINT screen) override;
    void OnNewTab() override;
    void OnAddressNavigate(PCIDLIST_ABSOLUTE pidl) override;
    void OnAddressText(LPCWSTR text) override;
    void OnAddressCancel() override;

private:
    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT OnNotify(NMHDR *header);
    void OnCreate();
    void OnSize();
    void LayoutChildren(HDWP *hdwp);
    int Scale(int value) const;

    CabinetTab *ActiveTab() { return m_ActiveTab >= 0 ? &m_Tabs[m_ActiveTab] : NULL; }
    int AddTab(PCIDLIST_ABSOLUTE pidl, BOOL activate);
    void CloseTab(int index);
    void ActivateTab(int index);
    void PlaceBrowsers(HDWP *hdwp = NULL);
    void Navigate(PCIDLIST_ABSOLUTE pidl);
    HRESULT BrowseTab(CabinetTab *tab, PCIDLIST_ABSOLUTE pidl);
    void NavigateHistory(int delta);
    void NavigateUp();
    void Refresh();
    void UpdateTitle(CabinetTab *tab);
    void UpdateAddress();
    void NavigateToAddress(LPCWSTR text);
    void EditAddress();
    void UpdateStatus(BOOL mouseIdle = FALSE);
    BOOL DeferSelectionUpdate();
    void CancelSelectionSize();
    void UpdateSelectionSize();
    void UpdateCommands();
    IShellView *CurrentView();
    BOOL CommandEnabled(CabinetCommand command, int selected = -1);
    int SelectionCount();
    void ExecuteCommand(CabinetCommand command);
    void InvokeSelectionVerb(LPCSTR verb);
    void InvokeBackgroundVerb(LPCSTR verb);
    void ShowNewMenu();
    void ShowSortMenu();
    void ShowViewMenu();
    void ShowMoreMenu();
    RECT MenuAnchor(CabinetCommand command);
    void LoadText(UINT id, LPWSTR buffer, int length);
    void CreateBands();
    void CreateNavigationPane();
    void PopulateNavigationRoots();
    void SetNavigationBackground(COLORREF color);
    void SyncNavigationPane();
    BOOL NavigationShown() const;
    void UpdateFolderPanes();
    void ToggleNavigationPane();
    void WatchFolder();
    void UpdateDetails();
    void ShowTabMenu(int index, POINT screen);
    void StartSearch();
    void RunPendingSearch(CabinetTab *tab);
    void RefreshAllViews();
    void SetPane(BOOL details, BOOL preview);
    void ClearPreview();
    void UpdatePreview();
    void PlacePanes();
    void ShowPreviewMessage(UINT id);
    BOOL ShowPreviewHandler(IShellItem *item, PCWSTR path);
    BOOL ShowPreviewLines(PCWSTR lines);
    void RequestDetailsJob(IShellItem *item, PCWSTR path, UINT parts, int rowIndex);
    void StartDetailsJob();
    void OnDetailsJobReady(CabinetDetailsJob *job);
    void SetPreviewBitmap(HBITMAP bitmap);
    void SyncTabs();
    void MoveTab(int from, int to);
    void FocusView();
    void RestoreFocus();
    void CycleFocus();
    void SavePlacement();
    void ExtendFrame();
    void RefreshGlyphs();
    void PaintBackground(HDC dc);
    void FitCommandBar(int width);
    void UpdateViewToggles();
    int CaptionButtonsWidth();
    BOOL SystemCaptionButtons(RECT *bounds);
    BOOL GetCaptionButton(int ht, RECT *rc);
    int CaptionButtonAt(POINT clientPt);
    void PaintCaptionButtons(HDC dc);
    void SetCaptionState(int hot, int down);
    BOOL ClientCaption();
    int TabStripHeight() const { return Scale(40); }
    int AddressBottom() const { return TabStripHeight() + Scale(48); }
    int CommandBottom() const { return AddressBottom() + Scale(55); }

    HWND m_hwnd;
    CabinetTab m_Tabs[CABINET_MAX_TABS];
    int m_TabCount;
    int m_ActiveTab;
    CCabinetTabBand *m_TabBand;
    int m_CaptionHot;
    int m_CaptionDown;
    CCabinetAddressBand *m_AddressBand;
    CCabinetSearchBox *m_SearchBox;
    HWND m_NavBar;
    HWND m_AddressEdit;
    HWND m_SearchEdit;
    HWND m_CommandBar;
    HWND m_DetailsBar;
    HWND m_ViewBar;
    HWND m_Status;
    POINT m_SelectionMousePosition;
    IShellItemArray *m_SelectionSizeView;
    ULONG m_SelectionSizeGeneration;
    int m_SelectionSizeIndex;
    int m_SelectionSizeCount;
    int m_SelectionSizeVisited;
    DWORD m_SelectionSizeLimit;
    ULONGLONG m_SelectionSize;
    BOOL m_SelectionSizeReady;
    BOOL m_SelectionSizeHaveSize;
    HWND m_DetailsIcon;
    HWND m_DetailsName;
    HWND m_DetailsList;
    HWND m_PreviewHost;
    HWND m_PreviewText;
    HWND m_PreviewImage;
    HWND m_PreviewLabel;
    HIMAGELIST m_Images[8];
    HFONT m_Font;
    HFONT m_TitleFont;
    HWND m_DetailsType;
    INameSpaceTreeControl *m_Navigation;
    HWND m_NavigationWindow;
    IShellItem *m_NavigationRoots[QUICKACCESS_MAX_PINS + 2]; // pinned Quick access folders, then the locations
    UINT m_NavigationRootCount;
    UINT m_PinnedCount;
    HICON m_PinIcon;
    HWND m_FocusSave;
    RECT m_PanelRect;
    RECT m_ViewRect;
    RECT m_PaneRect;
    BOOL m_DetailsPane;
    BOOL m_PreviewPane;
    IPreviewHandler *m_PreviewHandler;
    HBITMAP m_PreviewBitmap;
    PIDLIST_ABSOLUTE m_PreviewPidl;
    HICON m_DetailsIconHandle;
    HBITMAP m_DetailsBitmap;
    ULONG m_DetailsGeneration;
    ULONG m_PreviewGeneration;
    CabinetDetailsJob *m_PendingJob;
    BOOL m_JobRunning;
    BOOL m_InHistoryNavigation;
    BOOL m_FocusViewOnNavigate;
    ULONG m_NavigationDepth;
    BOOL m_ClosePending;
    ULONG m_ChangeNotify;
    BOOL m_NavigationVisible;      // the user's setting for the navigation pane
    DWORD m_FolderNavigationState; // EP_NavPane state the current folder asked for (IExplorerPaneVisibility)
    BOOL m_FolderNavigationShown;  // shown anyway in a folder that turns it off by default
    IExplorerBrowser *m_SearchBrowser;
    WCHAR m_SearchQuery[MAX_PATH];
    WCHAR m_SearchPaths[26][MAX_PATH];
    int m_SearchPathCount;
    BOOL m_SearchActive;
};

HRESULT CabinetNavigation_Create(CCabinetWindow *window, IUnknown **events);
HRESULT CabinetViewEvents_Create(CCabinetWindow *window, IUnknown **events);
HRESULT Cabinet_GetDefaultFolder(PIDLIST_ABSOLUTE *pidl);
HRESULT ShellFind_StartSearch(HWND hwndView, PCWSTR *rgszPaths, SIZE_T cPaths, PCWSTR pszQuery);
HRESULT Cabinet_RunWindow(PCIDLIST_ABSOLUTE pidl, PCUITEMID_CHILD select, int showCmd);
HRESULT Cabinet_OpenWindow(PCIDLIST_ABSOLUTE pidl, PCUITEMID_CHILD select, int showCmd);
