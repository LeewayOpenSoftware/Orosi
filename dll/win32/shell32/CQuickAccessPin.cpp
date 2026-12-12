/*
 * PROJECT:     Orosi shell32
 * LICENSE:     GPL-3.0-or-later
 * PURPOSE:     Quick access pin/unpin verb (pintohome / unpinfromhome)
 * COPYRIGHT:   Copyright 2026 Leeway Open Software
 *
 * Language: C++ (COM verb handler over the shared store in quickaccesspins.h).
 */

#include "precomp.h"
#include <quickaccesspins.h>

WINE_DEFAULT_DEBUG_CHANNEL(shell);

/* Only file-system folders, drives and network folders can be pinned (not files, not Quick access itself). */
static BOOL
QuickAccessCanPin(IShellItem *item)
{
    SFGAOF attributes = 0;

    if (FAILED(item->GetAttributes(SFGAO_FOLDER | SFGAO_STREAM, &attributes)))
        return FALSE;
    return (attributes & SFGAO_FOLDER) && !(attributes & SFGAO_STREAM);
}

HRESULT WINAPI CQuickAccessPin::Initialize(LPCWSTR pszCommandName, IPropertyBag *ppb)
{
    m_bUnpin = pszCommandName && !lstrcmpiW(pszCommandName, L"unpinfromhome");
    return S_OK;
}

HRESULT WINAPI CQuickAccessPin::GetState(IShellItemArray *psiItemArray, BOOL fOkToBeSlow, EXPCMDSTATE *pCmdState)
{
    DWORD count = 0;
    BOOL anyPinned = FALSE, anyUnpinned = FALSE;

    if (!pCmdState)
        return E_POINTER;
    *pCmdState = ECS_HIDDEN;
    if (!psiItemArray || FAILED(psiItemArray->GetCount(&count)) || !count)
        return S_OK;
    for (DWORD i = 0; i < count; i++)
    {
        CComPtr<IShellItem> item;
        if (FAILED(psiItemArray->GetItemAt(i, &item)) || !QuickAccessCanPin(item))
            return S_OK;
        if (QuickAccess::IsPinned(item))
            anyPinned = TRUE;
        else
            anyUnpinned = TRUE;
    }
    /* As in Windows: "Pin" while any selected folder is unpinned, "Unpin" once all of them are pinned */
    if (m_bUnpin ? !anyUnpinned : anyUnpinned)
        *pCmdState = ECS_ENABLED;
    return S_OK;
}

HRESULT WINAPI CQuickAccessPin::Execute()
{
    DWORD count = 0;
    HRESULT hr = S_FALSE;

    if (!m_pSelection || FAILED(m_pSelection->GetCount(&count)))
        return E_FAIL;
    for (DWORD i = 0; i < count; i++)
    {
        CComPtr<IShellItem> item;
        if (FAILED(m_pSelection->GetItemAt(i, &item)) || !QuickAccessCanPin(item))
            continue;
        HRESULT hrItem = QuickAccess::SetPinned(item, !m_bUnpin);
        if (FAILED(hrItem))
        {
            ERR("Quick access %s failed: 0x%08lx\n", m_bUnpin ? "unpin" : "pin", hrItem);
            return hrItem;
        }
        if (hrItem == S_OK)
            hr = S_OK;
    }
    return hr;
}

HRESULT WINAPI CQuickAccessPin::SetSelection(IShellItemArray *psia)
{
    m_pSelection = psia;
    return S_OK;
}

HRESULT WINAPI CQuickAccessPin::GetSelection(REFIID riid, void **ppv)
{
    if (!ppv)
        return E_POINTER;
    *ppv = NULL;
    if (!m_pSelection)
        return E_FAIL;
    return m_pSelection->QueryInterface(riid, ppv);
}

HRESULT WINAPI CQuickAccessPin::SetSite(IUnknown *pUnkSite)
{
    m_pSite = pUnkSite;
    return S_OK;
}

HRESULT WINAPI CQuickAccessPin::GetSite(REFIID riid, void **ppvSite)
{
    if (!ppvSite)
        return E_POINTER;
    *ppvSite = NULL;
    if (!m_pSite)
        return E_FAIL;
    return m_pSite->QueryInterface(riid, ppvSite);
}
