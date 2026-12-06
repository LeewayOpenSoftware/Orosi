/*
 * PROJECT:     LiberNT API tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Report how far Direct3D 11 / DXGI / WGL bring-up gets (HRESULTs printed, never fails)
 */

#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <stdio.h>
#include <wine/test.h>

static const D3D_FEATURE_LEVEL Levels[] =
{
    D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
    D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3, D3D_FEATURE_LEVEL_9_2, D3D_FEATURE_LEVEL_9_1,
};

static void ProbeDevice(const char *name, D3D_DRIVER_TYPE type, IDXGIAdapter *adapter, HWND window)
{
    ID3D11Device *device = NULL;
    ID3D11DeviceContext *context = NULL;
    D3D_FEATURE_LEVEL level = 0;
    HRESULT hr;

    hr = D3D11CreateDevice(adapter, type, NULL, 0, Levels, ARRAY_SIZE(Levels),
                           D3D11_SDK_VERSION, &device, &level, &context);
    printf("PROBE D3D11CreateDevice(%s) hr=0x%08lx level=0x%04x\n", name, (unsigned long)hr, level);
    if (FAILED(hr) || !device)
        return;

    {
        UINT support = 0;
        hr = ID3D11Device_CheckFormatSupport(device, DXGI_FORMAT_B8G8R8A8_UNORM, &support);
        printf("PROBE CheckFormatSupport(B8G8R8A8_UNORM) hr=0x%08lx support=0x%08x\n", (unsigned long)hr, support);
    }

    {
        IDXGIDevice *dxgi_device = NULL;
        IDXGIAdapter *used = NULL;
        IDXGIFactory2 *factory2 = NULL;

        hr = ID3D11Device_QueryInterface(device, &IID_IDXGIDevice, (void **)&dxgi_device);
        printf("PROBE QI IDXGIDevice hr=0x%08lx\n", (unsigned long)hr);
        if (SUCCEEDED(hr))
        {
            hr = IDXGIDevice_GetAdapter(dxgi_device, &used);
            printf("PROBE IDXGIDevice::GetAdapter hr=0x%08lx\n", (unsigned long)hr);
            if (SUCCEEDED(hr))
            {
                hr = IDXGIAdapter_GetParent(used, &IID_IDXGIFactory2, (void **)&factory2);
                printf("PROBE GetParent(IDXGIFactory2) hr=0x%08lx\n", (unsigned long)hr);
            }
        }
        if (factory2)
        {
            DXGI_SWAP_CHAIN_DESC1 desc = {0};
            IDXGISwapChain1 *swapchain = NULL;
            DXGI_FORMAT formats[] = { DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM };
            DXGI_SWAP_EFFECT effects[] = { DXGI_SWAP_EFFECT_FLIP_DISCARD, DXGI_SWAP_EFFECT_DISCARD };
            unsigned f, e;

            for (e = 0; e < ARRAY_SIZE(effects); ++e)
            for (f = 0; f < ARRAY_SIZE(formats); ++f)
            {
                desc.Width = 64;
                desc.Height = 64;
                desc.Format = formats[f];
                desc.SampleDesc.Count = 1;
                desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
                desc.BufferCount = effects[e] == DXGI_SWAP_EFFECT_FLIP_DISCARD ? 2 : 1;
                desc.SwapEffect = effects[e];
                hr = IDXGIFactory2_CreateSwapChainForHwnd(factory2, (IUnknown *)device, window,
                                                           &desc, NULL, NULL, &swapchain);
                printf("PROBE CreateSwapChainForHwnd(format=%u effect=%u) hr=0x%08lx\n",
                       formats[f], effects[e], (unsigned long)hr);
                if (SUCCEEDED(hr))
                {
                    DXGI_SWAP_CHAIN_DESC1 got;
                    hr = IDXGISwapChain1_GetDesc1(swapchain, &got);
                    printf("PROBE GetDesc1 hr=0x%08lx fmt=%u buffers=%u\n", (unsigned long)hr, got.Format, got.BufferCount);
                    hr = IDXGISwapChain1_Present(swapchain, 0, 0);
                    printf("PROBE Present hr=0x%08lx\n", (unsigned long)hr);
                    IDXGISwapChain1_Release(swapchain);
                    swapchain = NULL;
                }
            }
            IDXGIFactory2_Release(factory2);
        }
        if (used) IDXGIAdapter_Release(used);
        if (dxgi_device) IDXGIDevice_Release(dxgi_device);
    }

    ID3D11DeviceContext_Release(context);
    ID3D11Device_Release(device);
}

static void ProbeWgl(HWND window)
{
    HMODULE gl = LoadLibraryA("opengl32.dll");
    HDC dc = GetDC(window);
    PIXELFORMATDESCRIPTOR pfd = { sizeof(pfd), 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER,
                                  PFD_TYPE_RGBA, 32, 0,0,0,0,0,0,0,0,0,0,0,0,0, 24, 8, 0, PFD_MAIN_PLANE };
    int format;
    HGLRC rc;
    typedef HGLRC (WINAPI *create_t)(HDC);
    typedef BOOL (WINAPI *current_t)(HDC, HGLRC);
    typedef PROC (WINAPI *proc_t)(LPCSTR);
    typedef const unsigned char *(WINAPI *getstring_t)(unsigned);
    create_t create;
    current_t make;
    proc_t getproc;
    getstring_t getstring;
    static const char *const names[] = { "glCreateShader", "glGenVertexArrays", "glBindFramebuffer",
                                         "glTexStorage2D", "glDrawElementsBaseVertex" };
    unsigned i;

    printf("PROBE opengl32 module=%p\n", gl);
    if (!gl) return;
    format = ChoosePixelFormat(dc, &pfd);
    printf("PROBE ChoosePixelFormat=%d SetPixelFormat=%d\n", format, format ? SetPixelFormat(dc, format, &pfd) : 0);
    create = (create_t)GetProcAddress(gl, "wglCreateContext");
    make = (current_t)GetProcAddress(gl, "wglMakeCurrent");
    getproc = (proc_t)GetProcAddress(gl, "wglGetProcAddress");
    getstring = (getstring_t)GetProcAddress(gl, "glGetString");
    if (!create || !make || !getproc) { printf("PROBE wgl entry points missing\n"); return; }
    rc = create(dc);
    printf("PROBE wglCreateContext=%p gle=%lu\n", rc, GetLastError());
    if (!rc) return;
    printf("PROBE wglMakeCurrent=%d\n", make(dc, rc));
    if (getstring)
    {
        printf("PROBE GL_VERSION=%s\n", (const char *)getstring(0x1F02));
        printf("PROBE GL_RENDERER=%s\n", (const char *)getstring(0x1F01));
    }
    for (i = 0; i < ARRAY_SIZE(names); ++i)
        printf("PROBE wglGetProcAddress(%s)=%p\n", names[i], getproc(names[i]));
    printf("PROBE wglCreateContextAttribsARB=%p\n", getproc("wglCreateContextAttribsARB"));
    make(NULL, NULL);
}

START_TEST(probe_device)
{
    HWND window = CreateWindowA("static", "d3d11 probe", WS_OVERLAPPEDWINDOW, 0, 0, 128, 128, NULL, NULL, NULL, NULL);
    IDXGIFactory1 *factory = NULL;
    IDXGIAdapter *adapter = NULL;
    HRESULT hr;
    UINT i;

    printf("PROBE window=%p\n", window);
    hr = CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory);
    printf("PROBE CreateDXGIFactory1 hr=0x%08lx\n", (unsigned long)hr);
    if (SUCCEEDED(hr))
    {
        for (i = 0; IDXGIFactory1_EnumAdapters(factory, i, &adapter) == S_OK; ++i)
        {
            DXGI_ADAPTER_DESC desc;
            if (SUCCEEDED(IDXGIAdapter_GetDesc(adapter, &desc)))
                printf("PROBE adapter %u vendor=0x%04x device=0x%04x vram=%I64u name=%ls\n", i,
                       desc.VendorId, desc.DeviceId, (unsigned long long)desc.DedicatedVideoMemory, desc.Description);
            IDXGIAdapter_Release(adapter);
        }
        printf("PROBE adapters=%u\n", i);
        IDXGIFactory1_Release(factory);
    }
    ProbeDevice("HARDWARE", D3D_DRIVER_TYPE_HARDWARE, NULL, window);
    ProbeDevice("WARP", D3D_DRIVER_TYPE_WARP, NULL, window);
    ProbeDevice("REFERENCE", D3D_DRIVER_TYPE_REFERENCE, NULL, window);
    ProbeWgl(window);
    ok(TRUE, "probe finished\n");
    if (window) DestroyWindow(window);
}
