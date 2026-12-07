/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     A WARP Direct3D 11 device accepts R8G8B8A8 and B8G8R8A8 swapchains and render targets
 */

#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <stdio.h>
#include <wine/test.h>

static const DXGI_FORMAT Formats[] =
{
    DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R10G10B10A2_UNORM,
    DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
};

typedef struct { DWORD cb; DWORD PageFaultCount; SIZE_T PeakWorkingSetSize; SIZE_T WorkingSetSize; SIZE_T rest[6]; } WS_COUNTERS;

static SIZE_T working_set(void)
{
    typedef BOOL (WINAPI *get_info_t)(HANDLE, WS_COUNTERS *, DWORD);
    get_info_t get_info = (get_info_t)GetProcAddress(GetModuleHandleA("kernel32.dll"), "K32GetProcessMemoryInfo");
    WS_COUNTERS c = {0};

    c.cb = sizeof(c);
    return get_info && get_info(GetCurrentProcess(), &c, sizeof(c)) ? c.WorkingSetSize : 0;
}

/* Memory cost of keeping a hardware and a WARP device alive in one process (warp-fl11 risk). */
static void test_two_device_memory(void)
{
    ID3D11Device *hw = NULL, *warp = NULL;
    D3D_FEATURE_LEVEL level;
    SIZE_T base = working_set(), after_hw, after_warp;
    HRESULT hr;

    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &hw, &level, NULL);
    after_hw = working_set();
    printf("MEM hardware device hr=%#lx level=%#x: working set %lu KiB (base %lu KiB)\n", (unsigned long)hr, level,
            (unsigned long)(after_hw / 1024), (unsigned long)(base / 1024));
    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &warp, &level, NULL);
    after_warp = working_set();
    printf("MEM + WARP device hr=%#lx level=%#x: working set %lu KiB (delta %ld KiB)\n", (unsigned long)hr, level,
            (unsigned long)(after_warp / 1024), (long)((long)after_warp - (long)after_hw) / 1024);
    if (warp) ID3D11Device_Release(warp);
    if (hw) ID3D11Device_Release(hw);
}

/* Feature level matrix: every driver type with the default list, the full list and single requests. */
static void test_feature_level_matrix(void)
{
    static const D3D_FEATURE_LEVEL full[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
            D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3, D3D_FEATURE_LEVEL_9_2, D3D_FEATURE_LEVEL_9_1};
    static const struct { D3D_DRIVER_TYPE type; const char *name; } types[] =
    {
        {D3D_DRIVER_TYPE_HARDWARE, "HARDWARE"}, {D3D_DRIVER_TYPE_WARP, "WARP"},
        {D3D_DRIVER_TYPE_REFERENCE, "REFERENCE"}, {D3D_DRIVER_TYPE_NULL, "NULL"},
    };
    unsigned int t, l;

    for (t = 0; t < ARRAY_SIZE(types); ++t)
    {
        for (l = 0; l < 1 + 1 + 3; ++l)
        {
            const D3D_FEATURE_LEVEL *list = NULL;
            UINT count = 0;
            D3D_FEATURE_LEVEL level = 0;
            ID3D11Device *device = NULL;
            const char *what = "default";
            HRESULT hr;

            if (l == 1) { list = full; count = ARRAY_SIZE(full); what = "full(11_1..9_1)"; }
            if (l >= 2) { list = &full[l - 2]; count = 1; what = l == 2 ? "only11_1" : l == 3 ? "only11_0" : "only10_1"; }
            hr = D3D11CreateDevice(NULL, types[t].type, NULL, 0, list, count, D3D11_SDK_VERSION, &device, &level, NULL);
            printf("FLMATRIX %s %s: hr=%#lx level=%#x\n", types[t].name, what, (unsigned long)hr, level);
            if (device) ID3D11Device_Release(device);
        }
    }
}

static void test_hardware_fp16_flip(void)
{
    HWND window = CreateWindowA("static", "hw fp16", WS_POPUP | WS_VISIBLE, 0, 0, 128, 128, NULL, NULL, NULL, NULL);
    ID3D11Device *device = NULL;
    ID3D11DeviceContext *context = NULL;
    D3D_FEATURE_LEVEL level;
    IDXGIDevice *dxgi_device = NULL;
    IDXGIAdapter *adapter = NULL;
    IDXGIFactory2 *factory = NULL;
    DXGI_SWAP_CHAIN_DESC1 desc = {0};
    IDXGISwapChain1 *swapchain = NULL;
    HRESULT hr;

    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &device, &level, &context);
    if (FAILED(hr) || level < D3D_FEATURE_LEVEL_10_0)
    {
        printf("HW device hr=%#lx level=%#x: FP16 flip swapchain skipped\n", (unsigned long)hr, level);
        if (device) { ID3D11DeviceContext_Release(context); ID3D11Device_Release(device); }
        DestroyWindow(window);
        return;
    }
    printf("HW level %#x\n", level);
    ID3D11Device_QueryInterface(device, &IID_IDXGIDevice, (void **)&dxgi_device);
    IDXGIDevice_GetAdapter(dxgi_device, &adapter);
    IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactory2, (void **)&factory);

    desc.Width = desc.Height = 64;
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    hr = IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)device, window, &desc, NULL, NULL, &swapchain);
    printf("HW FP16 flip: CreateSwapChainForHwnd hr=%#lx\n", (unsigned long)hr);
    ok(hr == S_OK, "FP16 flip swapchain on the hardware device returned %#lx.\n", hr);
    if (swapchain)
    {
        hr = IDXGISwapChain1_Present(swapchain, 0, 0);
        ok(hr == S_OK, "Present returned %#lx.\n", hr);
        IDXGISwapChain1_Release(swapchain);
    }
    IDXGIFactory2_Release(factory);
    IDXGIAdapter_Release(adapter);
    IDXGIDevice_Release(dxgi_device);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    DestroyWindow(window);
}

START_TEST(warp_swapchain)
{
    HWND window = CreateWindowA("static", "warp swapchain", WS_POPUP | WS_VISIBLE, 0, 0, 128, 128, NULL, NULL, NULL, NULL);
    ID3D11Device *device = NULL;
    ID3D11DeviceContext *context = NULL;
    D3D_FEATURE_LEVEL level;
    IDXGIDevice *dxgi_device = NULL;
    IDXGIAdapter *adapter = NULL;
    IDXGIFactory2 *factory = NULL;
    HRESULT hr;
    unsigned i, e;

    ShowWindow(window, SW_SHOWNORMAL);
    UpdateWindow(window);
    hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &device, &level, &context);
    ok(hr == S_OK, "D3D11CreateDevice(WARP) returned %#lx.\n", hr);
    if (FAILED(hr))
        return;
    printf("WARP level %#x\n", level);

    hr = ID3D11Device_QueryInterface(device, &IID_IDXGIDevice, (void **)&dxgi_device);
    ok(hr == S_OK, "QueryInterface(IDXGIDevice) returned %#lx.\n", hr);
    hr = IDXGIDevice_GetAdapter(dxgi_device, &adapter);
    ok(hr == S_OK, "GetAdapter returned %#lx.\n", hr);
    hr = IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactory2, (void **)&factory);
    ok(hr == S_OK, "GetParent(IDXGIFactory2) returned %#lx.\n", hr);

    for (i = 0; i < ARRAY_SIZE(Formats); ++i)
    {
        UINT support = 0;
        D3D11_TEXTURE2D_DESC tex = {0};
        ID3D11Texture2D *texture = NULL;
        DXGI_SWAP_CHAIN_DESC1 desc = {0};
        IDXGISwapChain1 *swapchain;
        static const DXGI_SWAP_EFFECT effects[] = { DXGI_SWAP_EFFECT_DISCARD, DXGI_SWAP_EFFECT_FLIP_DISCARD };

        hr = ID3D11Device_CheckFormatSupport(device, Formats[i], &support);
        printf("WARP format %u: CheckFormatSupport hr=%#lx support=%#x\n", Formats[i], hr, support);
        if (Formats[i] != DXGI_FORMAT_R10G10B10A2_UNORM)
            ok(hr == S_OK && support, "format %u: CheckFormatSupport returned %#lx, support %#x.\n", Formats[i], hr, support);

        tex.Width = tex.Height = 64;
        tex.MipLevels = tex.ArraySize = 1;
        tex.Format = Formats[i];
        tex.SampleDesc.Count = 1;
        tex.Usage = D3D11_USAGE_DEFAULT;
        tex.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        hr = ID3D11Device_CreateTexture2D(device, &tex, NULL, &texture);
        printf("WARP format %u: CreateTexture2D(RT|SRV) hr=%#lx\n", Formats[i], hr);
        if (texture) ID3D11Texture2D_Release(texture);

        if (Formats[i] == DXGI_FORMAT_R10G10B10A2_UNORM)
            continue;
        for (e = 0; e < ARRAY_SIZE(effects); ++e)
        {
            /* sRGB swapchains are blt-model only; FP16 is tested with flip. */
            BOOL srgb = Formats[i] == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB || Formats[i] == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
            BYTE want_g = (srgb || Formats[i] == DXGI_FORMAT_R16G16B16A16_FLOAT) ? 0xbc : 0x80;

            if ((srgb && effects[e] == DXGI_SWAP_EFFECT_FLIP_DISCARD)
                    || (Formats[i] == DXGI_FORMAT_R16G16B16A16_FLOAT && effects[e] == DXGI_SWAP_EFFECT_DISCARD))
                continue;
            swapchain = NULL;
            desc.Width = desc.Height = 64;
            desc.Format = Formats[i];
            desc.SampleDesc.Count = 1;
            desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            desc.BufferCount = effects[e] == DXGI_SWAP_EFFECT_FLIP_DISCARD ? 2 : 1;
            desc.SwapEffect = effects[e];
            hr = IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)device, window, &desc, NULL, NULL, &swapchain);
            printf("WARP format %u effect %u: CreateSwapChainForHwnd hr=%#lx\n", Formats[i], effects[e], (unsigned long)hr);
            if (Formats[i] == DXGI_FORMAT_R16G16B16A16_FLOAT)
            {
                /* Wide-gamut swapchains need feature level 10 or higher; Win11 WARP is level 12_1, so this
                 * expectation follows the device's actual level and turns green when WARP gains level 10+. */
                HRESULT expected = level < D3D_FEATURE_LEVEL_10_0 ? E_INVALIDARG : S_OK;

                ok(hr == expected, "format %u effect %u: CreateSwapChainForHwnd returned %#lx, expected %#lx at feature level %#x.\n",
                        Formats[i], effects[e], hr, expected, level);
            }
            else
                ok(hr == S_OK, "format %u effect %u: CreateSwapChainForHwnd returned %#lx.\n", Formats[i], effects[e], hr);
            if (swapchain)
            {
                ID3D11Texture2D *backbuffer = NULL;
                ID3D11RenderTargetView *rtv = NULL;
                static const float color[4] = {1.0f, 0.5f, 0.0f, 1.0f};

                hr = IDXGISwapChain1_GetBuffer(swapchain, 0, &IID_ID3D11Texture2D, (void **)&backbuffer);
                ok(hr == S_OK, "GetBuffer returned %#lx.\n", hr);
                if (SUCCEEDED(hr) && SUCCEEDED(hr = ID3D11Device_CreateRenderTargetView(device, (ID3D11Resource *)backbuffer, NULL, &rtv)))
                {
                    HDC dc;
                    COLORREF pixel;

                    ID3D11DeviceContext_ClearRenderTargetView(context, rtv, color);
                    hr = IDXGISwapChain1_Present(swapchain, 0, 0);
                    ok(hr == S_OK, "Present returned %#lx.\n", hr);
                    Sleep(200);
                    dc = GetDC(window);
                    pixel = GetPixel(dc, 20, 20);
                    ReleaseDC(window, dc);
                    printf("WARP format %u effect %u: presented pixel %02x%02x%02x (R,G,B), clear was ff8000 (expect G %02x)\n", Formats[i], effects[e],
                            GetRValue(pixel), GetGValue(pixel), GetBValue(pixel), want_g);
                    /* FP16 is not encoded yet on the GL present path (the window framebuffer is not
                     * sRGB-capable); sRGB 8-bit formats are correct. Tracked as card gl-present-fp16-encode. */
                    todo_if(Formats[i] == DXGI_FORMAT_R16G16B16A16_FLOAT)
                    ok(GetRValue(pixel) >= 0xfc && GetGValue(pixel) + 6 >= want_g && GetGValue(pixel) <= want_g + 6 && GetBValue(pixel) <= 0x04,
                            "format %u effect %u: presented pixel R=%#x G=%#x B=%#x, expected ff%02x00 (channels swapped or wrong encoding?).\n",
                            Formats[i], effects[e], GetRValue(pixel), GetGValue(pixel), GetBValue(pixel), want_g);
                    ID3D11RenderTargetView_Release(rtv);
                }
                else
                {
                    hr = IDXGISwapChain1_Present(swapchain, 0, 0);
                    ok(hr == S_OK, "Present returned %#lx.\n", hr);
                }
                if (backbuffer) ID3D11Texture2D_Release(backbuffer);
                IDXGISwapChain1_Release(swapchain);
            }
        }
    }

    IDXGIFactory2_Release(factory);
    IDXGIAdapter_Release(adapter);
    IDXGIDevice_Release(dxgi_device);
    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
    DestroyWindow(window);
    test_hardware_fp16_flip();
    test_two_device_memory();
    test_feature_level_matrix();
}
