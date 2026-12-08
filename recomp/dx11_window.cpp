#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_5.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include "dx11_window.h"
#include "dx_output.h"

namespace {
using Microsoft::WRL::ComPtr;

constexpr GLenum framebuffer_target = 0x8D40, color_attachment = 0x8CE0;
constexpr GLenum framebuffer_complete = 0x8CD5;
constexpr GLenum rgba8 = 0x8058;
constexpr GLenum wgl_write_discard = 0x0002;

struct Transfer {
    ComPtr<ID3D11Texture2D> image;
    ComPtr<ID3D11ShaderResourceView> view;
    GLuint texture = 0, framebuffer = 0;
    HANDLE object = nullptr;
};

struct Output {
    int region[4];
    int height;
    float sharpness;
    float grade;      // modern look: local contrast, saturation and vignette (0 = off)
    float vignette;
};
static_assert(sizeof(Output) == 32, "Keep the output constants in HLSL register order.");

struct Presenter {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGISwapChain1> swapchain;
    ComPtr<ID3D11RenderTargetView> target;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11Buffer> constants;
    Transfer frames[2];
    std::unique_ptr<unsigned char[]> pixels;
    int width = 0, height = 0, slot = 0;
    Output output = {};
    UINT flags = 0;
    HANDLE interop = nullptr, frame_latency = nullptr;
    ULONGLONG retry_after = 0;
    bool locked = false, frame_ready = false;
};

Presenter d;
void (APIENTRY *gen_fbo)(GLsizei, GLuint*);
void (APIENTRY *delete_fbo)(GLsizei, const GLuint*);
void (APIENTRY *bind_fbo)(GLenum, GLuint);
void (APIENTRY *attach_fbo)(GLenum, GLenum, GLenum, GLuint, GLint);
GLenum (APIENTRY *check_fbo)(GLenum);
HANDLE (WINAPI *open_dx)(void*);
BOOL (WINAPI *close_dx)(HANDLE);
HANDLE (WINAPI *register_dx)(HANDLE, void*, GLuint, GLenum, GLenum);
BOOL (WINAPI *unregister_dx)(HANDLE, HANDLE);
BOOL (WINAPI *lock_dx)(HANDLE, GLint, HANDLE*);
BOOL (WINAPI *unlock_dx)(HANDLE, GLint, HANDLE*);

template<class Proc>
bool load_gl(Proc& dst, const char* name)
{
    const PROC p = wglGetProcAddress(name);
    if (reinterpret_cast<UINT_PTR>(p) <= 3 || p == reinterpret_cast<PROC>(-1)) return false;
    dst = reinterpret_cast<Proc>(p);
    return true;
}

bool create_shaders()
{
    HMODULE dll = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) dll = LoadLibraryW(L"d3dcompiler_47.dll");   // trimmed Windows builds: a copy next to the game
    if (!dll) {
        std::fprintf(stderr, "[dx11] d3dcompiler_47.dll not found (error %lu)\n", GetLastError());
        return false;
    }
    const auto compile = reinterpret_cast<pD3DCompile>(GetProcAddress(dll, "D3DCompile"));
    bool ok = false;
    {
        ComPtr<ID3DBlob> vs, ps, error;
        HRESULT hr = compile ? compile(dx_output::shader, sizeof dx_output::shader - 1, "DX11 output", nullptr, nullptr,
            "VS", "vs_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vs, &error) : E_NOINTERFACE;
        if (SUCCEEDED(hr)) hr = compile(dx_output::shader, sizeof dx_output::shader - 1, "DX11 output", nullptr, nullptr,
            "PS", "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &ps, error.ReleaseAndGetAddressOf());
        if (SUCCEEDED(hr)) hr = d.device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &d.vs);
        if (SUCCEEDED(hr)) hr = d.device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &d.ps);
        if (FAILED(hr)) std::fprintf(stderr, "[dx11] output shaders failed, hr 0x%08lx %s\n", static_cast<unsigned long>(hr),
            error ? static_cast<const char*>(error->GetBufferPointer()) : "");
        ok = SUCCEEDED(hr);
    }
    FreeLibrary(dll);
    D3D11_BUFFER_DESC cb = {};
    cb.ByteWidth = sizeof(Output);
    cb.Usage = D3D11_USAGE_DEFAULT;
    cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (!ok) return false;
    const HRESULT hr = d.device->CreateBuffer(&cb, nullptr, &d.constants);
    if (FAILED(hr)) std::fprintf(stderr, "[dx11] CreateBuffer failed, hr 0x%08lx\n", static_cast<unsigned long>(hr));
    return SUCCEEDED(hr);
}

bool create_swapchain(HWND window)
{
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        levels, ARRAYSIZE(levels), D3D11_SDK_VERSION, &d.device, nullptr, &d.context);
    if (hr == E_INVALIDARG)   // runtimes without feature level 11_1
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            levels + 1, 1, D3D11_SDK_VERSION, &d.device, nullptr, &d.context);
    if (FAILED(hr)) {
        std::fprintf(stderr, "[dx11] D3D11CreateDevice failed, hr 0x%08lx\n", static_cast<unsigned long>(hr));
        return false;
    }

    ComPtr<IDXGIDevice1> device;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(d.device.As(&device)) || FAILED(device->GetAdapter(&adapter)) ||
        FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) {
        std::fprintf(stderr, "[dx11] no DXGI 1.2 factory for the device\n");
        return false;
    }

    ComPtr<IDXGIFactory5> check;
    BOOL tearing = FALSE;
    if (SUCCEEDED(factory.As(&check)) && SUCCEEDED(check->CheckFeatureSupport(
        DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof tearing)) && tearing)
        d.flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;

    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.Flags = d.flags | DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    hr = factory->CreateSwapChainForHwnd(d.device.Get(), window, &desc, nullptr, nullptr, &d.swapchain);
    if (SUCCEEDED(hr)) {
        d.flags = desc.Flags;
        ComPtr<IDXGISwapChain2> paced;
        if (SUCCEEDED(d.swapchain.As(&paced)) && SUCCEEDED(paced->SetMaximumFrameLatency(1)))
            d.frame_latency = paced->GetFrameLatencyWaitableObject();
    } else {
        std::fprintf(stderr, "[dx11] waitable swap chain failed, hr 0x%08lx; trying a plain one\n", static_cast<unsigned long>(hr));
        desc.Flags = d.flags;
        hr = factory->CreateSwapChainForHwnd(d.device.Get(), window, &desc, nullptr, nullptr, &d.swapchain);
        if (FAILED(hr)) {
            std::fprintf(stderr, "[dx11] CreateSwapChainForHwnd failed, hr 0x%08lx\n", static_cast<unsigned long>(hr));
            return false;
        }
        device->SetMaximumFrameLatency(1);
    }
    factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);
    return true;
}

void clear_transfer()
{
    if (d.locked) {
        unlock_dx(d.interop, 1, &d.frames[d.slot].object);
        d.locked = false;
    }
    for (Transfer& frame : d.frames) {
        if (frame.object) unregister_dx(d.interop, frame.object);
        if (frame.framebuffer) delete_fbo(1, &frame.framebuffer);
        if (frame.texture) glDeleteTextures(1, &frame.texture);
        frame = {};
    }
    d.pixels.reset();
    d.slot = 0;
}

bool make_transfer(Transfer& frame, int w, int h, bool share)
{
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (share ? D3D11_BIND_RENDER_TARGET : 0);
    if (FAILED(d.device->CreateTexture2D(&desc, nullptr, &frame.image)) ||
        FAILED(d.device->CreateShaderResourceView(frame.image.Get(), nullptr, &frame.view))) return false;

    glGenTextures(1, &frame.texture);
    gen_fbo(1, &frame.framebuffer);
    if (!frame.texture || !frame.framebuffer) return false;
    if (share) {
        frame.object = register_dx(d.interop, frame.image.Get(), frame.texture, GL_TEXTURE_2D, wgl_write_discard);
        if (!frame.object || !lock_dx(d.interop, 1, &frame.object)) return false;
    } else {
        glBindTexture(GL_TEXTURE_2D, frame.texture);
        glTexImage2D(GL_TEXTURE_2D, 0, rgba8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    }
    bind_fbo(framebuffer_target, frame.framebuffer);
    attach_fbo(framebuffer_target, color_attachment, GL_TEXTURE_2D, frame.texture, 0);
    const bool complete = check_fbo(framebuffer_target) == framebuffer_complete;
    bind_fbo(framebuffer_target, 0);
    if (share && !unlock_dx(d.interop, 1, &frame.object)) {
        d.slot = static_cast<int>(&frame - d.frames);
        d.locked = true;
        return false;
    }
    return complete;
}

bool use_cpu_transfer(int w, int h)
{
    clear_transfer();
    if (d.interop) close_dx(d.interop);
    d.interop = nullptr;
    d.pixels.reset(new (std::nothrow) unsigned char[static_cast<size_t>(w) * h * 4]);
    return d.pixels && make_transfer(d.frames[0], w, h, false);
}

bool resize(int w, int h)
{
    d.context->ClearState();
    d.target.Reset();
    clear_transfer();
    if (FAILED(d.swapchain->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, d.flags))) return false;
    ComPtr<ID3D11Texture2D> backbuffer;
    if (FAILED(d.swapchain->GetBuffer(0, IID_PPV_ARGS(&backbuffer))) ||
        FAILED(d.device->CreateRenderTargetView(backbuffer.Get(), nullptr, &d.target))) return false;

    if (d.interop && make_transfer(d.frames[0], w, h, true) && make_transfer(d.frames[1], w, h, true)) {
        std::fprintf(stderr, "[dx11] %dx%d, shared GPU textures\n", w, h);
    } else {
        if (!use_cpu_transfer(w, h)) return false;
        std::fprintf(stderr, "[dx11] %dx%d, frame upload through system memory\n", w, h);
    }
    d.width = w;
    d.height = h;
    const D3D11_VIEWPORT viewport = {0, 0, static_cast<float>(w), static_cast<float>(h), 0, 1};
    d.context->RSSetViewports(1, &viewport);
    d.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    d.context->VSSetShader(d.vs.Get(), nullptr, 0);
    d.context->PSSetShader(d.ps.Get(), nullptr, 0);
    d.context->PSSetConstantBuffers(0, 1, d.constants.GetAddressOf());
    return true;
}
}

int dx11_init(HWND window)
{
    if (!load_gl(gen_fbo, "glGenFramebuffers") || !load_gl(delete_fbo, "glDeleteFramebuffers") ||
        !load_gl(bind_fbo, "glBindFramebuffer") || !load_gl(attach_fbo, "glFramebufferTexture2D") ||
        !load_gl(check_fbo, "glCheckFramebufferStatus")) {
        std::fprintf(stderr, "[dx11] OpenGL framebuffer functions are missing\n");
        return 0;
    }
    if (!create_swapchain(window) || !create_shaders()) {
        dx11_shutdown();
        return 0;
    }
    if (!GetEnvironmentVariableA("RDA_DX11_CPU_TRANSFER", nullptr, 0) &&
        load_gl(open_dx, "wglDXOpenDeviceNV") && load_gl(close_dx, "wglDXCloseDeviceNV") &&
        load_gl(register_dx, "wglDXRegisterObjectNV") && load_gl(unregister_dx, "wglDXUnregisterObjectNV") &&
        load_gl(lock_dx, "wglDXLockObjectsNV") && load_gl(unlock_dx, "wglDXUnlockObjectsNV"))
        d.interop = open_dx(d.device.Get());

    std::fprintf(stderr, "[dx11] Direct3D 11 output, DXGI flip-discard%s%s\n",
        d.flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING ? ", tearing supported" : "",
        d.frame_latency ? ", waitable one-frame queue" : "");
    return 1;
}

int dx11_ready(void)
{
    if (d.retry_after && GetTickCount64()<d.retry_after) return 0;
    if (!d.frame_latency || d.frame_ready) return 1;
    const DWORD wait = WaitForSingleObject(d.frame_latency, 0);
    if (wait == WAIT_TIMEOUT) return 0;
    if (wait == WAIT_FAILED) {
        CloseHandle(d.frame_latency);
        d.frame_latency = nullptr;
    }
    d.frame_ready = true;
    return 1;
}

int dx11_begin(int w, int h, GLuint* framebuffer)
{
    if (w <= 0 || h <= 0 || w > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || h > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION) return 0;
    if ((w != d.width || h != d.height) && !resize(w, h)) return 0;
    if (d.interop) {
        d.slot ^= 1;
        d.locked = lock_dx(d.interop, 1, &d.frames[d.slot].object);
        if (!d.locked) {
            if (!use_cpu_transfer(w, h)) return 0;
            std::fprintf(stderr, "[dx11] texture sharing lost, using frame uploads\n");
        }
    }
    *framebuffer = d.frames[d.slot].framebuffer;
    bind_fbo(framebuffer_target, *framebuffer);
    return 1;
}

int dx11_present(int x, int y, int width, int height, int vsync, int sharpen)
{
    Transfer& frame = d.frames[d.slot];
    if (!d.interop) {
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        glReadPixels(0, 0, d.width, d.height, GL_RGBA, GL_UNSIGNED_BYTE, d.pixels.get());
        d.context->UpdateSubresource(frame.image.Get(), 0, nullptr, d.pixels.get(), d.width * 4, 0);
    }
    bind_fbo(framebuffer_target, 0);
    if (d.locked) {
        if (!unlock_dx(d.interop, 1, &frame.object)) return 0;
        d.locked = false;
    }

    const Output output = {{x, y, x + width - 1, y + height - 1}, d.height, (sharpen & 1) ? 0.45f : 0.0f,
                           (sharpen & 2) ? 1.0f : 0.0f, (sharpen & 2) ? 0.12f : 0.0f};
    if (std::memcmp(&output, &d.output, sizeof output) != 0) {
        d.output = output;
        d.context->UpdateSubresource(d.constants.Get(), 0, nullptr, &d.output, 0, 0);
    }
    d.context->OMSetRenderTargets(1, d.target.GetAddressOf(), nullptr);
    d.context->PSSetShaderResources(0, 1, frame.view.GetAddressOf());
    d.context->Draw(3, 0);
    ID3D11ShaderResourceView* no_texture = nullptr;
    d.context->PSSetShaderResources(0, 1, &no_texture);
    UINT flags = DXGI_PRESENT_DO_NOT_WAIT;
    if (!vsync && (d.flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING)) flags |= DXGI_PRESENT_ALLOW_TEARING;
    const HRESULT result = d.swapchain->Present((UINT)(vsync < 0 ? 0 : vsync > 4 ? 4 : vsync), flags);
    if (result == DXGI_ERROR_WAS_STILL_DRAWING) {
        d.retry_after=GetTickCount64()+1;
        return -1;
    }
    d.retry_after=0;
    d.frame_ready = false;
    if (FAILED(result)) std::fprintf(stderr, "[dx11] DXGI Present failed (0x%08lx)\n", static_cast<unsigned long>(result));
    return SUCCEEDED(result);
}

void dx11_shutdown(void)
{
    if (bind_fbo) bind_fbo(framebuffer_target, 0);
    if (d.context) {
        d.context->ClearState();
        d.context->Flush();
    }
    clear_transfer();
    if (d.interop) close_dx(d.interop);
    if (d.frame_latency) CloseHandle(d.frame_latency);
    d = {};
}
