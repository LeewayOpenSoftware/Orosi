/*
 * PROJECT:     Orosi shell32
 * LICENSE:     GPL-3.0-or-later
 * PURPOSE:     Quick access pin/unpin verb (pintohome / unpinfromhome)
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 *
 * Language: C++ (COM verb handler; same model as the Windows "Pin To Frequent Command",
 * CLSID {b455f46e-e4af-4035-b0a4-cf18d2f6f28e}, used as both DelegateExecute and
 * CommandStateHandler of HKCR\Folder\shell\pintohome).
 */

#pragma once

class CQuickAccessPin :
    public CComCoClass<CQuickAccessPin, &CLSID_PinToFrequentCommand>,
    public CComObjectRootEx<CComMultiThreadModelNoCS>,
    public IExecuteCommand,
    public IObjectWithSelection,
    public IObjectWithSite,
    public IInitializeCommand,
    public IExplorerCommandState
{
private:
    CComPtr<IShellItemArray> m_pSelection;
    CComPtr<IUnknown> m_pSite;
    BOOL m_bUnpin;

public:
    CQuickAccessPin() : m_bUnpin(FALSE) {}

    // IExecuteCommand
    STDMETHOD(SetKeyState)(DWORD grfKeyState) override { return S_OK; }
    STDMETHOD(SetParameters)(LPCWSTR pszParameters) override { return S_OK; }
    STDMETHOD(SetPosition)(POINT pt) override { return S_OK; }
    STDMETHOD(SetShowWindow)(int nShow) override { return S_OK; }
    STDMETHOD(SetNoShowUI)(BOOL fNoShowUI) override { return S_OK; }
    STDMETHOD(SetDirectory)(LPCWSTR pszDirectory) override { return S_OK; }
    STDMETHOD(Execute)() override;

    // IObjectWithSelection
    STDMETHOD(SetSelection)(IShellItemArray *psia) override;
    STDMETHOD(GetSelection)(REFIID riid, void **ppv) override;

    // IObjectWithSite
    STDMETHOD(SetSite)(IUnknown *pUnkSite) override;
    STDMETHOD(GetSite)(REFIID riid, void **ppvSite) override;

    // IInitializeCommand
    STDMETHOD(Initialize)(LPCWSTR pszCommandName, IPropertyBag *ppb) override;

    // IExplorerCommandState
    STDMETHOD(GetState)(IShellItemArray *psiItemArray, BOOL fOkToBeSlow, EXPCMDSTATE *pCmdState) override;

    DECLARE_REGISTRY_RESOURCEID(IDR_QUICKACCESSPIN)
    DECLARE_NOT_AGGREGATABLE(CQuickAccessPin)
    DECLARE_PROTECT_FINAL_CONSTRUCT()

    BEGIN_COM_MAP(CQuickAccessPin)
        COM_INTERFACE_ENTRY_IID(IID_IExecuteCommand, IExecuteCommand)
        COM_INTERFACE_ENTRY_IID(IID_IObjectWithSelection, IObjectWithSelection)
        COM_INTERFACE_ENTRY_IID(IID_IObjectWithSite, IObjectWithSite)
        COM_INTERFACE_ENTRY_IID(IID_IInitializeCommand, IInitializeCommand)
        COM_INTERFACE_ENTRY_IID(IID_IExplorerCommandState, IExplorerCommandState)
    END_COM_MAP()
};
