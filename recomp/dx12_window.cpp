#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#ifndef RDA_D3D12_NATIVE_ONLY
#include <GL/gl.h>
#endif
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <type_traits>
#include "dx12_window.h"
#include "dx12_native_window.h"
#include "dx_output.h"


namespace {
struct SuperResolution {
    HMODULE mod{};
    wchar_t dir[MAX_PATH]{};
    unsigned (*eval)(ID3D12Device*,ID3D12GraphicsCommandList*,ID3D12Resource*,UINT,UINT,UINT,UINT,const wchar_t*){};
    void (*stop)(){};
    bool attempted{}, failed{}, valid{}, reset=true;
    unsigned frames{};
    bool load() {
        if(attempted) return eval && !failed;
        attempted=true;
        if(!getenv("RDA_DLSS") || atoi(getenv("RDA_DLSS"))!=1) return false;
        wchar_t path[MAX_PATH]{};
        DWORD len=GetModuleFileNameW(nullptr,dir,MAX_PATH);
        if(!len || len>=MAX_PATH-24 || !wcsrchr(dir,L'\\')) return false;
        wcsrchr(dir,L'\\')[1]=0;
        wcscat(dir,L"ngx");
        swprintf(path,MAX_PATH,L"%ls\\rda_dlss.dll",dir);
        mod=LoadLibraryExW(path,nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
        if(mod) {
            stop=reinterpret_cast<decltype(stop)>(GetProcAddress(mod,"rda_dlss_shutdown"));
            if(stop) eval=reinterpret_cast<decltype(eval)>(GetProcAddress(mod,"rda_dlss_eval"));
        }
        std::fprintf(stderr,"[dlss] bridge=%d\n",eval!=nullptr);
        return eval!=nullptr;
    }
} sr;
}
extern "C" int dx12_dlss_active() { return sr.eval && !sr.failed; }
extern "C" void dx12_dlss_frame(int valid) {
    sr.valid=valid;
    if(!valid) sr.reset=true;
}
namespace {
using Microsoft::WRL::ComPtr;
constexpr UINT buffers = 3; // storage capacity, only allocate the third image for high refresh
constexpr DXGI_FORMAT format = Dx12Scene::color_format;
#ifndef RDA_D3D12_NATIVE_ONLY
constexpr GLenum framebuffer = 0x8D40, color_attachment = 0x8CE0;
constexpr GLenum complete = 0x8CD5, rgba8 = 0x8058, dedicated_memory = 0x9581;
constexpr GLenum d3d12_resource = 0x958A, d3d12_fence = 0x9594, fence_value = 0x9595;
constexpr GLenum layout_general = 0x958D, device_luid = 0x9599;

struct GlInterop {
    void (APIENTRY *gen_fbo)(GLsizei, GLuint*);
    void (APIENTRY *delete_fbo)(GLsizei, const GLuint*);
    void (APIENTRY *bind_fbo)(GLenum, GLuint);
    void (APIENTRY *attach)(GLenum, GLenum, GLenum, GLuint, GLint);
    GLenum (APIENTRY *check)(GLenum);
    void (APIENTRY *gen_memory)(GLsizei, GLuint*);
    void (APIENTRY *delete_memory)(GLsizei, const GLuint*);
    void (APIENTRY *memory_parameter)(GLuint, GLenum, const GLint*);
    void (APIENTRY *import_memory)(GLuint, uint64_t, GLenum, void*);
    void (APIENTRY *storage)(GLenum, GLsizei, GLenum, GLsizei, GLsizei, GLuint, uint64_t);
    void (APIENTRY *gen_semaphore)(GLsizei, GLuint*);
    void (APIENTRY *delete_semaphore)(GLsizei, const GLuint*);
    void (APIENTRY *import_semaphore)(GLuint, GLenum, void*);
    void (APIENTRY *parameter)(GLuint, GLenum, const uint64_t*);
    void (APIENTRY *wait)(GLuint, GLuint, const GLuint*, GLuint, const GLuint*, const GLenum*);
    void (APIENTRY *signal)(GLuint, GLuint, const GLuint*, GLuint, const GLuint*, const GLenum*);
    void (APIENTRY *get_bytes)(GLenum, GLubyte*);
} gl;

template<class Proc>
bool load(Proc& dst, const char* name)
{
    const PROC p = wglGetProcAddress(name);
    if (reinterpret_cast<UINT_PTR>(p) <= 3 || p == reinterpret_cast<PROC>(-1)) return false;
    dst = reinterpret_cast<Proc>(p);
    return true;
}

bool load_interop()
{
    const char* extensions = reinterpret_cast<const char*>(glGetString(GL_EXTENSIONS));
    if (!extensions || !std::strstr(extensions, "GL_EXT_memory_object_win32") ||
        !std::strstr(extensions, "GL_EXT_semaphore_win32")) {
        std::fprintf(stderr, "[dx12] the OpenGL driver has no GL_EXT_memory_object_win32/GL_EXT_semaphore_win32\n");
        return false;
    }
    return load(gl.gen_fbo, "glGenFramebuffers") && load(gl.delete_fbo, "glDeleteFramebuffers") &&
        load(gl.bind_fbo, "glBindFramebuffer") && load(gl.attach, "glFramebufferTexture2D") &&
        load(gl.check, "glCheckFramebufferStatus") && load(gl.gen_memory, "glCreateMemoryObjectsEXT") &&
        load(gl.delete_memory, "glDeleteMemoryObjectsEXT") && load(gl.memory_parameter, "glMemoryObjectParameterivEXT") &&
        load(gl.import_memory, "glImportMemoryWin32HandleEXT") && load(gl.storage, "glTexStorageMem2DEXT") &&
        load(gl.gen_semaphore, "glGenSemaphoresEXT") && load(gl.delete_semaphore, "glDeleteSemaphoresEXT") &&
        load(gl.import_semaphore, "glImportSemaphoreWin32HandleEXT") && load(gl.parameter, "glSemaphoreParameterui64vEXT") &&
        load(gl.wait, "glWaitSemaphoreEXT") && load(gl.signal, "glSignalSemaphoreEXT") &&
        load(gl.get_bytes, "glGetUnsignedBytevEXT");
}
#endif

struct Frame {
    ComPtr<ID3D12Resource> backbuffer, image;
    ComPtr<ID3D12Fence> fence;
    ComPtr<ID3D12CommandAllocator> commands;
    Dx12Scene scene;
#ifndef RDA_D3D12_NATIVE_ONLY
    GLuint texture = 0, fbo = 0, memory = 0, semaphore = 0;
#endif
    uint64_t released = 0;
};
struct Presenter {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<IDXGISwapChain3> swap;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pipeline;
    ComPtr<ID3D12DescriptorHeap> rtv, srv;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> idle;
    std::array<Frame, buffers> frames;
    HANDLE latency = nullptr, event = nullptr;
    UINT flags = 0, count = 2, last = buffers;
    int width = 0, height = 0;
    int render_width = 0, render_height = 0;
    bool ready = false, failed = false;
    bool native = false, recording = false;
    uint64_t idle_value = 0;
} d;

bool create_pipeline()
{
    D3D12_DESCRIPTOR_RANGE range = {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0};
    D3D12_ROOT_PARAMETER params[2] = {};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[0].DescriptorTable = {1, &range};
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[1].Constants = {0, 0, 9};
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC rd = {};
    rd.NumParameters = 2;
    rd.pParameters = params;
    D3D12_STATIC_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxAnisotropy = 1;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    rd.NumStaticSamplers = 1;
    rd.pStaticSamplers = &sampler;
    const std::unique_ptr<std::remove_pointer_t<HMODULE>, decltype(&FreeLibrary)> dll(
        LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), FreeLibrary);
    if (!dll) {
        std::fprintf(stderr, "[dx12] d3dcompiler_47.dll not found (error %lu)\n", GetLastError());
        return false;
    }
    ComPtr<ID3DBlob> root, vs, ps, error;
    if (FAILED(D3D12SerializeRootSignature(&rd, D3D_ROOT_SIGNATURE_VERSION_1, &root, &error)) ||
        FAILED(d.device->CreateRootSignature(0, root->GetBufferPointer(), root->GetBufferSize(), IID_PPV_ARGS(&d.root))))
        return false;
    const auto compile = reinterpret_cast<pD3DCompile>(GetProcAddress(dll.get(), "D3DCompile"));
    const D3D_SHADER_MACRO defines[] = {{"DX12_OUTPUT", "1"}, {nullptr, nullptr}};
    auto shader = [&](const char* entry, const char* profile, ID3DBlob** out) {
        return compile && SUCCEEDED(compile(dx_output::shader, sizeof dx_output::shader - 1, "DX12 output",
            defines, nullptr, entry, profile, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out, error.ReleaseAndGetAddressOf()));
    };
    const bool compiled = shader("VS", "vs_5_0", &vs) && shader("PS", "ps_5_0", &ps);
    if (!compiled) std::fprintf(stderr, "[dx12] output shaders failed %s\n", error ? static_cast<const char*>(error->GetBufferPointer()) : "");
    if (!compiled) return false;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = {};
    desc.pRootSignature = d.root.Get();
    desc.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    desc.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    desc.BlendState.RenderTarget[0] = {FALSE, FALSE, D3D12_BLEND_ONE, D3D12_BLEND_ZERO, D3D12_BLEND_OP_ADD,
        D3D12_BLEND_ONE, D3D12_BLEND_ZERO, D3D12_BLEND_OP_ADD, D3D12_LOGIC_OP_NOOP, D3D12_COLOR_WRITE_ENABLE_ALL};
    desc.SampleMask = UINT_MAX;
    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    desc.RasterizerState.DepthClipEnable = TRUE;
    desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.NumRenderTargets = 1;
    desc.RTVFormats[0] = format;
    desc.SampleDesc.Count = 1;
    return SUCCEEDED(d.device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&d.pipeline)));
}

bool create_device(HWND window)
{
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory)))) return false;
#ifndef RDA_D3D12_NATIVE_ONLY
    if (!d.native) {
        LUID luid = {};
        gl.get_bytes(device_luid, reinterpret_cast<GLubyte*>(&luid));
        if (FAILED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter)))) {
            std::fprintf(stderr, "[dx12] no DXGI adapter matches the OpenGL device\n");
            return false;
        }
    }
#endif
    const HRESULT made = D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&d.device));
    if (FAILED(made)) {
        std::fprintf(stderr, "[dx12] D3D12CreateDevice failed, hr 0x%08lx\n", static_cast<unsigned long>(made));
        return false;
    }
    const D3D12_COMMAND_QUEUE_DESC queue = {};
    if (FAILED(d.device->CreateCommandQueue(&queue, IID_PPV_ARGS(&d.queue))) ||
        FAILED(d.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&d.idle)))) return false;
    d.event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!d.event) return false;
    D3D12_DESCRIPTOR_HEAP_DESC heap = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, buffers, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    if (FAILED(d.device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&d.rtv)))) return false;
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(d.device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&d.srv)))) return false;
    d.flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    ComPtr<IDXGIFactory5> factory5;
    BOOL tearing = FALSE;
    if (SUCCEEDED(factory.As(&factory5)) && SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING,
        &tearing, sizeof tearing)) && tearing) d.flags |= DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = d.count;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.Flags = d.flags;
    ComPtr<IDXGISwapChain1> swap;
    const HRESULT chain = factory->CreateSwapChainForHwnd(d.queue.Get(), window, &desc, nullptr, nullptr, &swap);
    if (FAILED(chain)) {
        std::fprintf(stderr, "[dx12] CreateSwapChainForHwnd failed, hr 0x%08lx\n", static_cast<unsigned long>(chain));
        return false;
    }
    if (FAILED(swap.As(&d.swap)) || FAILED(d.swap->SetMaximumFrameLatency(1))) return false;
    factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);
    d.latency = d.swap->GetFrameLatencyWaitableObject();
    return d.latency != nullptr;
}

bool wait_idle()
{
    const uint64_t value = ++d.idle_value;
    if (FAILED(d.queue->Signal(d.idle.Get(), value))) return false;
    uint64_t completed = d.idle->GetCompletedValue();
    if (completed >= value) return completed != UINT64_MAX;
    if (FAILED(d.idle->SetEventOnCompletion(value, d.event))) return false;

    // A previous timed-out wait may signal this event after we register a new value.
    const ULONGLONG start = GetTickCount64();
    constexpr DWORD timeout_ms = 1500;
    for (;;) {
        const ULONGLONG elapsed = GetTickCount64() - start;
        if (elapsed >= timeout_ms) return false;
        const DWORD wait = WaitForSingleObject(d.event, timeout_ms - static_cast<DWORD>(elapsed));
        if (wait != WAIT_OBJECT_0) return false;
        completed = d.idle->GetCompletedValue();
        if (completed >= value) return completed != UINT64_MAX;
    }
}

void release_frames()
{
    d.last = buffers;
    d.list.Reset();
    for (Frame& f : d.frames) {
#ifndef RDA_D3D12_NATIVE_ONLY
        if (f.fbo) gl.delete_fbo(1, &f.fbo);
        if (f.texture) glDeleteTextures(1, &f.texture);
        if (f.memory) gl.delete_memory(1, &f.memory);
        if (f.semaphore) gl.delete_semaphore(1, &f.semaphore);
#endif
        f = {};
    }
}

#ifndef RDA_D3D12_NATIVE_ONLY
bool create_shared_image(Frame& f, int w, int h)
{
    D3D12_HEAP_PROPERTIES heap = {};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    if(sr.load()) w+=w/2;
    const auto image = Dx12Scene::render_texture(w, h, format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    if (FAILED(d.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_SHARED, &image,
        D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&f.image)))) return false;
    HANDLE image_handle = nullptr, fence_handle = nullptr;
    const bool shared = SUCCEEDED(d.device->CreateSharedHandle(f.image.Get(), nullptr, GENERIC_ALL, nullptr, &image_handle)) &&
        SUCCEEDED(d.device->CreateSharedHandle(f.fence.Get(), nullptr, GENERIC_ALL, nullptr, &fence_handle));
    if (shared) {
        const GLint dedicated = GL_TRUE;
        gl.gen_memory(1, &f.memory);
        gl.memory_parameter(f.memory, dedicated_memory, &dedicated);
        gl.import_memory(f.memory, 0, d3d12_resource, image_handle);
        gl.gen_semaphore(1, &f.semaphore);
        gl.import_semaphore(f.semaphore, d3d12_fence, fence_handle);
    }
    if (image_handle) CloseHandle(image_handle);
    if (fence_handle) CloseHandle(fence_handle);
    if (!shared) return false;
    glGenTextures(1, &f.texture);
    glBindTexture(GL_TEXTURE_2D, f.texture);
    gl.storage(GL_TEXTURE_2D, 1, rgba8, w, h, f.memory, 0);
    gl.gen_fbo(1, &f.fbo);
    gl.bind_fbo(framebuffer, f.fbo);
    gl.attach(framebuffer, color_attachment, GL_TEXTURE_2D, f.texture, 0);
    const GLenum status = gl.check(framebuffer), error = glGetError();
    const bool ok = status == complete && error == GL_NO_ERROR;
    if (!ok) std::fprintf(stderr, "[dx12] GPU interop framebuffer 0x%x, GL error 0x%x\n", status, error);
    gl.bind_fbo(framebuffer, 0);
    return ok;
}
#endif

void bind_input(Frame& frame, UINT index)
{
    D3D12_CPU_DESCRIPTOR_HANDLE srv = d.srv->GetCPUDescriptorHandleForHeapStart();
    srv.ptr += index * d.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    d.device->CreateShaderResourceView(frame.image.Get(), nullptr, srv);
}

bool create_frame(Frame& f, UINT i, int w, int h)
{
    if (FAILED(d.swap->GetBuffer(i, IID_PPV_ARGS(&f.backbuffer))) ||
        FAILED(d.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&f.commands))) ||
        FAILED(d.device->CreateFence(0, d.native ? D3D12_FENCE_FLAG_NONE : D3D12_FENCE_FLAG_SHARED,
                                     IID_PPV_ARGS(&f.fence)))) return false;
    if (d.native) {
        if (FAILED(f.scene.create(*d.device.Get(), w, h))) return false;
        f.image = f.scene.color();
    }
#ifndef RDA_D3D12_NATIVE_ONLY
    else if (!create_shared_image(f, w, h)) return false;
#endif
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = d.rtv->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += i * d.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    d.device->CreateRenderTargetView(f.backbuffer.Get(), nullptr, rtv);
    bind_input(f, i);
    return true;
}

bool resize(int w, int h, int render_width, int render_height)
{
    if (d.width && !wait_idle()) {
        std::fprintf(stderr, "[dx12] Cannot resize: the command queue did not reach its idle fence\n");
        return false;
    }
    if (d.native && w == d.width && h == d.height) {
        std::array<Dx12Scene, buffers> next;
        for (UINT i = 0; i < d.count; ++i)
            if (FAILED(next[i].create(*d.device.Get(), render_width, render_height))) return false;
        for (UINT i = 0; i < d.count; ++i) {
            Frame& frame = d.frames[i];
            frame.scene = std::move(next[i]);
            frame.image = frame.scene.color();
            bind_input(frame, i);
        }
        d.render_width = render_width;
        d.render_height = render_height;
        std::fprintf(stderr, "[dx12] %dx%d internal targets resized without changing the swap chain\n",
                     render_width, render_height);
        return true;
    }
    if(sr.stop) sr.stop();
    sr.reset=true;
    release_frames();
#ifndef RDA_D3D12_NATIVE_ONLY
    if (!d.native) while (glGetError() != GL_NO_ERROR) {}
#endif
    if (FAILED(d.swap->ResizeBuffers(d.count, w, h, format, d.flags))) return false;
    for (UINT i = 0; i < d.count; ++i)
        if (!create_frame(d.frames[i], i, render_width, render_height)) return false;
    if (FAILED(d.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, d.frames[0].commands.Get(),
        d.pipeline.Get(), IID_PPV_ARGS(&d.list))) || FAILED(d.list->Close())) return false;
    d.width = w;
    d.height = h;
    d.render_width = render_width;
    d.render_height = render_height;
    std::fprintf(stderr, "[dx12] %dx%d output, %dx%d input (%s)\n", w, h, render_width, render_height,
                 d.native ? "native D3D12" : "shared GPU textures and fences");
    return true;
}

D3D12_RESOURCE_BARRIER transition(ID3D12Resource* res, D3D12_RESOURCE_STATES from, D3D12_RESOURCE_STATES to)
{
    D3D12_RESOURCE_BARRIER b = {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = {res, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from, to};
    return b;
}
}

#ifndef RDA_D3D12_NATIVE_ONLY
int dx12_init(HWND window)
{
    if (!load_interop() || !create_device(window) || !create_pipeline()) {
        dx12_shutdown();
        return 0;
    }
    std::fprintf(stderr, "[dx12] Direct3D 12 output, DXGI flip-discard, waitable queue (%u)\n", d.count - 1);
    return 1;
}
#endif

bool dx12_native_init(HWND window)
{
    if (d.device) return false;
    d.native = true;
    if (create_device(window) && create_pipeline()) return true;
    dx12_shutdown();
    return false;
}

ID3D12Device* dx12_native_device() { return d.native ? d.device.Get() : nullptr; }

dx12_frame_status dx12_ready(void)
{
    if (d.failed || !d.swap) return DX12_FRAME_FAILED;
    if (d.width) {
        const Frame& f = d.frames[d.swap->GetCurrentBackBufferIndex()];
        const uint64_t completed = f.fence->GetCompletedValue();
        if (completed == UINT64_MAX) {
            std::fprintf(stderr, "[dx12] Device removed (0x%08lx)\n",
                         static_cast<unsigned long>(d.device->GetDeviceRemovedReason()));
            d.failed = true;
            return DX12_FRAME_FAILED;
        }
        if (completed < f.released) return DX12_FRAME_WAITING;
    }
    if (d.ready) return DX12_FRAME_READY;
    const DWORD wait = WaitForSingleObject(d.latency, 0);
    if (wait == WAIT_TIMEOUT) return DX12_FRAME_WAITING;
    if (wait != WAIT_OBJECT_0) {
        std::fprintf(stderr, "[dx12] Frame latency wait failed (result 0x%08lx, error %lu)\n",
                     static_cast<unsigned long>(wait),
                     wait == WAIT_FAILED ? static_cast<unsigned long>(GetLastError()) : 0UL);
        d.failed = true;
        return DX12_FRAME_FAILED;
    }
    d.ready = true;
    return DX12_FRAME_READY;
}

HANDLE dx12_wait_handle(void) { return d.ready ? nullptr : d.latency; }
void dx12_wake(void) { d.ready = true; }

#ifndef RDA_D3D12_NATIVE_ONLY
int dx12_refresh_mode(int enabled)
{
    const UINT count = enabled ? 3 : 2;
    if (d.count == count) return 1;
    if (!d.swap || d.failed || d.native) return 0;
    d.count = count;
    if ((d.width && !resize(d.width, d.height, d.width, d.height)) ||
        FAILED(d.swap->SetMaximumFrameLatency(count - 1))) {
        d.failed = true;
        return 0;
    }
    return 1;
}

int dx12_begin(int w, int h, unsigned int* fbo)
{
    if (d.native || d.failed || !d.swap || w <= 0 || h <= 0 || w > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        h > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)
        return 0;
    if ((w != d.width || h != d.height) && !resize(w, h, w, h)) return 0;
    Frame& f = d.frames[d.swap->GetCurrentBackBufferIndex()];
    gl.parameter(f.semaphore, fence_value, &f.released);
    gl.wait(f.semaphore, 0, nullptr, 1, &f.texture, &layout_general);
    *fbo = f.fbo;
    gl.bind_fbo(framebuffer, *fbo);
    return 1;
}
#endif

bool dx12_native_begin(int w, int h, int render_width, int render_height,
                       ID3D12GraphicsCommandList** commands, const Dx12Scene** scene)
{
    if (!commands || !scene || !d.native || d.recording || w <= 0 || h <= 0 ||
        render_width <= 0 || render_height <= 0 ||
        w > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION || h > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        render_width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION || render_height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        dx12_ready() != DX12_FRAME_READY) return false;
    if ((w != d.width || h != d.height || render_width != d.render_width || render_height != d.render_height) &&
        !resize(w, h, render_width, render_height)) {
        d.failed = true;
        return false;
    }
    Frame& frame = d.frames[d.swap->GetCurrentBackBufferIndex()];
    if (FAILED(frame.commands->Reset()) || FAILED(d.list->Reset(frame.commands.Get(), nullptr))) {
        d.failed = true;
        return false;
    }
    *commands = d.list.Get();
    *scene = &frame.scene;
    d.recording = true;
    return true;
}

static bool present_frame(int x, int y, int w, int h, int vsync, int sharpen, uint64_t interop_value, bool repeat = false)
{
    const UINT index = d.swap->GetCurrentBackBufferIndex();
    Frame& f = d.frames[index];
    // Reuse the last GL composition on the same D3D queue. The swap buffer
    // and the source image can now belong to different frame slots.
    const UINT source = repeat ? d.last : index;
    Frame& input = d.frames[source];
    const auto input_state = d.native ? D3D12_RESOURCE_STATE_RENDER_TARGET : D3D12_RESOURCE_STATE_COMMON;
    if(!repeat && !d.native && interop_value && sr.valid && dx12_dlss_active()) {
        unsigned result=sr.eval(d.device.Get(),d.list.Get(),input.image.Get(),d.width,d.height,index,sr.reset,sr.dir);
        sr.failed=result!=0;
        if(sr.failed || sr.frames++%120==0)
            std::fprintf(stderr,"[dlss] eval=%08x frames=%u size=%ux%u reset=%d\n",result,sr.frames,d.width,d.height,sr.reset);
        sr.reset=false;
    }
    d.list->SetPipelineState(d.pipeline.Get());
    const D3D12_RESOURCE_BARRIER to_draw[] = {
        transition(f.backbuffer.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET),
        transition(input.image.Get(), input_state, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)
    };
    d.list->ResourceBarrier(2, to_draw);
    d.list->SetGraphicsRootSignature(d.root.Get());
    d.list->SetDescriptorHeaps(1, d.srv.GetAddressOf());
    D3D12_GPU_DESCRIPTOR_HANDLE srv = d.srv->GetGPUDescriptorHandleForHeapStart();
    srv.ptr += source * d.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    d.list->SetGraphicsRootDescriptorTable(0, srv);
    const struct { int rect[4], height; float sharpness, grade, vignette; int native; } output =
        {{x, y, x + w - 1, y + h - 1}, d.height, (sharpen & 1) ? 0.45f : 0.0f,
         (sharpen & 2) ? 1.0f : 0.0f, (sharpen & 2) ? 0.12f : 0.0f, d.native ? 1 : 0};
    d.list->SetGraphicsRoot32BitConstants(1, 9, &output, 0);
    const D3D12_VIEWPORT vp = {0, 0, static_cast<float>(d.width), static_cast<float>(d.height), 0, 1};
    const D3D12_RECT sc = {0, 0, d.width, d.height};
    d.list->RSSetViewports(1, &vp);
    d.list->RSSetScissorRects(1, &sc);
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = d.rtv->GetCPUDescriptorHandleForHeapStart();
    rtv.ptr += index * d.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    d.list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    d.list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    d.list->DrawInstanced(3, 1, 0, 0);
    const D3D12_RESOURCE_BARRIER finished[] = {
        transition(f.backbuffer.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT),
        transition(input.image.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, input_state)
    };
    d.list->ResourceBarrier(2, finished);
    if (FAILED(d.list->Close()) || (interop_value && FAILED(d.queue->Wait(f.fence.Get(), interop_value)))) return false;
    ID3D12CommandList* lists[] = {d.list.Get()};
    d.queue->ExecuteCommandLists(1, lists);
    f.released = (interop_value ? interop_value : f.released) + 1;
    if (FAILED(d.queue->Signal(f.fence.Get(), f.released))) return 0;
    // GL must wait for the last read of this image, including repeats.
    if (source != index && FAILED(d.queue->Signal(input.fence.Get(), ++input.released))) return false;
    d.last = source;
    const UINT flags = !vsync && (d.flags & DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING) ? DXGI_PRESENT_ALLOW_TEARING : 0;
    const HRESULT hr = d.swap->Present((UINT)(vsync < 0 ? 0 : vsync > 4 ? 4 : vsync), flags);
    d.ready = false;
    if (FAILED(hr)) std::fprintf(stderr, "[dx12] Present failed (0x%08lx)\n", static_cast<unsigned long>(hr));
    return SUCCEEDED(hr);
}

bool dx12_native_present(int vsync)
{
    if (!d.native || !d.recording) return false;
    d.recording = false;
    if (present_frame(0, 0, d.width, d.height, vsync, 0, 0)) return true;
    d.failed = true;
    return false;
}

#ifndef RDA_D3D12_NATIVE_ONLY
int dx12_repeat(int w, int h, int x, int y, int vw, int vh, int sharpen)
{
    if (d.failed || d.last >= d.count || d.width != w || d.height != h) return 0;
    Frame& f = d.frames[d.swap->GetCurrentBackBufferIndex()];
    if (FAILED(f.commands->Reset()) || FAILED(d.list->Reset(f.commands.Get(), d.pipeline.Get()))) return -1;
    return present_frame(x, y, vw, vh, 1, sharpen, 0, true) ? 1 : -1;
}

int dx12_present(int x, int y, int w, int h, int vsync, int sharpen)
{
    if (d.native) return 0;
    Frame& f = d.frames[d.swap->GetCurrentBackBufferIndex()];
    gl.bind_fbo(framebuffer, 0);
    const uint64_t available = f.released + 1;
    gl.parameter(f.semaphore, fence_value, &available);
    gl.signal(f.semaphore, 0, nullptr, 1, &f.texture, &layout_general);
    glFlush();
    if (FAILED(f.commands->Reset()) || FAILED(d.list->Reset(f.commands.Get(), d.pipeline.Get()))) return 0;
    return present_frame(x, y, w, h, vsync, sharpen, available);
}
#endif

void dx12_shutdown(void)
{
    if (d.width && !wait_idle())
        std::fprintf(stderr, "[dx12] Shutdown without idle confirmation (device status 0x%08lx)\n",
                     static_cast<unsigned long>(d.device->GetDeviceRemovedReason()));
#ifndef RDA_D3D12_NATIVE_ONLY
    if (!d.native && gl.bind_fbo) gl.bind_fbo(framebuffer, 0);
#endif
    if(sr.stop) sr.stop();
    if(sr.mod) FreeLibrary(sr.mod);
    sr={};
    release_frames();
    if (d.event) CloseHandle(d.event);
    if (d.latency) CloseHandle(d.latency);
    d = {};
}
