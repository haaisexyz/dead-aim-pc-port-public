#include <initializer_list>
// Built with MSVC to keep the static NGX SDK and its CRT out of the MinGW game.
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <nvsdk_ngx.h>
#include <nvsdk_ngx_helpers_d3d.h>
using Microsoft::WRL::ComPtr;
namespace {
using Image = ComPtr<ID3D12Resource>;
using List = ID3D12GraphicsCommandList;
constexpr auto readState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
constexpr auto writeState = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
struct Context {
    ID3D12Device* dev = nullptr;
    NVSDK_NGX_Handle* feature = nullptr;
    NVSDK_NGX_Parameter* params = nullptr;
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pipeline;
    ComPtr<ID3D12DescriptorHeap> heap;
    Image color, depth, motion, history, output;
    unsigned frame = 0;
    UINT stride = 0;
    wchar_t folder[MAX_PATH]{};
    const wchar_t* search = nullptr;
    NVSDK_NGX_FeatureCommonInfo info{};
} s;
void barrier(List* l,ID3D12Resource* r,D3D12_RESOURCE_STATES from,D3D12_RESOURCE_STATES to) {
    D3D12_RESOURCE_BARRIER b{};
    b.Transition={r,D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,from,to};
    l->ResourceBarrier(1,&b);
}
// Estimate current-to-previous motion from unjittered luma and GS depth.
// Keep history on the direct queue and never read it back to the CPU.
const char shader[]=R"(
Texture2D<float4> src:register(t0);
Texture2D<float2> prev:register(t1);
RWTexture2D<float4> color:register(u0);
RWTexture2D<float> depth:register(u1);
RWTexture2D<float2> motion:register(u2);
RWTexture2D<float2> nextFrame:register(u3);
cbuffer Params:register(b0) {int2 size; int2 full; float2 jitter; uint reset;};
float2 sampleAt(int2 pos) {
    int2 p=clamp(pos,0,size-1);
    float3 raw=src.Load(int3(p+int2(full.x,0),0)).rgb;
    float z=dot(raw,float3(1,1./255,1./65025));
    return float2(dot(src.Load(int3(p*2,0)).rgb,float3(.299,.587,.114)),z);
}
float cost(int2 p,int2 delta) {
    float err=0.0015*length(float2(delta));
    [loop] for(int y=-2;y<=2;y+=2) [loop] for(int x=-2;x<=2;x+=2) {
        int2 q=p+int2(x,y);
        float2 d=abs(sampleAt(q)-prev.Load(int3(clamp(q+delta,0,size-1),0)));
        err+=d.x+d.y*0.7;
    }
    return err;
}
groupshared float2 mv[4];
[numthreads(8,8,1)]
void main(uint3 pos:SV_DispatchThreadID,uint3 tid:SV_GroupThreadID) {
    int2 p=pos.xy;
    uint i=(tid.x/4)+2*(tid.y/4);
    if((tid.x%4)==0 && (tid.y%4)==0) {
        int2 best=0;
        if(!reset) {
            float score=cost(p+2,0);
            if(score>.05) {
                [loop] for(int step=4;step>0;step/=2) {
                    int2 start=best;
                    [loop] for(int y=-1;y<=1;y++) [loop] for(int x=-1;x<=1;x++) {
                        int2 trial=start+int2(x,y)*step;
                        float v=cost(p+2,trial);
                        if(v<score){best=trial;score=v;}
                    }
                }
                if(score>1.7) best=0;
            }
        }
        mv[i]=float2(best);
    }
    GroupMemoryBarrierWithGroupSync();
    if(any(p>=size))return;
    float2 current=sampleAt(p);
    nextFrame[p]=current;
    depth[p]=current.y;
    motion[p]=mv[i];
    color[p]=float4(src.Load(int3(p*2+int2(jitter.x>0,jitter.y>0),0)).rgb,1);
}
)";
Image nextFrame;
bool image(Image& img, UINT w,UINT h,DXGI_FORMAT fmt,D3D12_RESOURCE_STATES initial) {
    D3D12_HEAP_PROPERTIES heap{D3D12_HEAP_TYPE_DEFAULT};
    heap.CreationNodeMask=heap.VisibleNodeMask=1;
    D3D12_RESOURCE_DESC d{};
    d.Dimension=D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width=w;d.Height=h;d.DepthOrArraySize=1;d.MipLevels=1;
    d.SampleDesc.Count=1;d.Format=fmt;
    d.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    return SUCCEEDED(s.dev->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&d,initial,nullptr,IID_PPV_ARGS(&img)));
}
bool prepare(UINT w,UINT h) {
    const UINT x=w/2,y=h/2;
    if(!image(s.color,x,y,DXGI_FORMAT_R16G16B16A16_FLOAT,writeState) ||
       !image(s.depth,x,y,DXGI_FORMAT_R32_FLOAT,writeState) ||
       !image(s.motion,x,y,DXGI_FORMAT_R16G16_FLOAT,writeState) ||
       !image(s.history,x,y,DXGI_FORMAT_R16G16_FLOAT,readState) ||
       !image(nextFrame,x,y,DXGI_FORMAT_R16G16_FLOAT,writeState) ||
       !image(s.output,w,h,DXGI_FORMAT_R8G8B8A8_UNORM,writeState)) return false;
    const D3D12_DESCRIPTOR_RANGE ranges[]={{D3D12_DESCRIPTOR_RANGE_TYPE_SRV,2,0,0,0},
                                            {D3D12_DESCRIPTOR_RANGE_TYPE_UAV,4,0,0,2}};
    D3D12_ROOT_PARAMETER prm[2]{};
    prm[0].ParameterType=D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    prm[0].DescriptorTable={2,ranges};
    prm[1].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    prm[1].Constants={0,0,7};
    D3D12_ROOT_SIGNATURE_DESC desc{2,prm};
    ComPtr<ID3DBlob> blob,code,error;
    if(FAILED(D3D12SerializeRootSignature(&desc,D3D_ROOT_SIGNATURE_VERSION_1,&blob,&error)) ||
       FAILED(s.dev->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),IID_PPV_ARGS(&s.root))))return false;
    if(FAILED(D3DCompile(shader,sizeof(shader)-1,nullptr,nullptr,nullptr,"main","cs_5_0",0,0,&code,&error)))return false;
    D3D12_COMPUTE_PIPELINE_STATE_DESC pipe{};
    pipe.pRootSignature=s.root.Get();pipe.CS={code->GetBufferPointer(),code->GetBufferSize()};
    D3D12_DESCRIPTOR_HEAP_DESC hd{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,18,D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    s.stride=s.dev->GetDescriptorHandleIncrementSize(hd.Type);
    return SUCCEEDED(s.dev->CreateComputePipelineState(&pipe,IID_PPV_ARGS(&s.pipeline))) &&
           SUCCEEDED(s.dev->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&s.heap)));
}
unsigned initialize(ID3D12Device* dev,List* list,UINT w,UINT h,const wchar_t* folder) {
    wcscpy_s(s.folder,folder);
    s.search=s.folder;
    s.info.PathListInfo={&s.search,1};
    auto r=NVSDK_NGX_D3D12_Init_with_ProjectID("d3a742a8-451b-442c-8f8a-38e10356b907",NVSDK_NGX_ENGINE_TYPE_CUSTOM,"1.0",s.folder,dev,&s.info);
    if(NVSDK_NGX_FAILED(r))return r;
    s.dev=dev;
    r=NVSDK_NGX_D3D12_GetCapabilityParameters(&s.params);
    if(NVSDK_NGX_FAILED(r))return r;
    int available=0;
    s.params->Get(NVSDK_NGX_Parameter_SuperSampling_Available,&available);
    if(!available)return 0xf001;
    if(!prepare(w,h))return 0xf002;
    NVSDK_NGX_DLSS_Create_Params cp{};
    cp.Feature.InWidth=w/2;cp.Feature.InHeight=h/2;
    cp.Feature.InTargetWidth=w;cp.Feature.InTargetHeight=h;
    cp.Feature.InPerfQualityValue=NVSDK_NGX_PerfQuality_Value_MaxPerf;
    cp.InFeatureCreateFlags=NVSDK_NGX_DLSS_Feature_Flags_MVLowRes |
        NVSDK_NGX_DLSS_Feature_Flags_DepthInverted | NVSDK_NGX_DLSS_Feature_Flags_AutoExposure;
    r=NGX_D3D12_CREATE_DLSS_EXT(list,1,1,&s.feature,s.params,&cp);
    return NVSDK_NGX_FAILED(r)?r:0;
}
}
extern "C" __declspec(dllexport) void rda_dlss_shutdown() {
    if(s.feature)NVSDK_NGX_D3D12_ReleaseFeature(s.feature);
    if(s.params)NVSDK_NGX_D3D12_DestroyParameters(s.params);
    if(s.dev)NVSDK_NGX_D3D12_Shutdown1(s.dev);
    nextFrame.Reset();s=Context{};
}
extern "C" __declspec(dllexport) unsigned rda_dlss_eval(ID3D12Device* dev,List* l,
    ID3D12Resource* src,UINT w,UINT h,UINT slot,UINT reset,const wchar_t* folder) {
    if(!s.feature) {
        unsigned code=initialize(dev,l,w,h,folder);
        if(code)return code;
    }
    auto gpu=s.heap->GetGPUDescriptorHandleForHeapStart();
    auto cpu=s.heap->GetCPUDescriptorHandleForHeapStart();
    gpu.ptr+=slot*6*s.stride;cpu.ptr+=slot*6*s.stride;
    for(auto r:{src,s.history.Get()}) {
        dev->CreateShaderResourceView(r,nullptr,cpu);cpu.ptr+=s.stride;
    }
    for(auto r:{s.color.Get(),s.depth.Get(),s.motion.Get(),nextFrame.Get()}) {
        dev->CreateUnorderedAccessView(r,nullptr,nullptr,cpu);cpu.ptr+=s.stride;
    }
    barrier(l,src,D3D12_RESOURCE_STATE_COMMON,readState);
    l->SetDescriptorHeaps(1,s.heap.GetAddressOf());
    l->SetComputeRootSignature(s.root.Get());
    l->SetPipelineState(s.pipeline.Get());
    l->SetComputeRootDescriptorTable(0,gpu);
    struct {UINT x,y,w,h;float jx,jy;UINT reset;} params={w/2,h/2,w,h,
        (s.frame&1)?.25f:-.25f,(s.frame&2)?.25f:-.25f,reset||!s.frame};
    l->SetComputeRoot32BitConstants(1,7,&params,0);
    l->Dispatch((w/2+7)/8,(h/2+7)/8,1);
    for(auto r:{s.color.Get(),s.depth.Get(),s.motion.Get(),nextFrame.Get()})
        barrier(l,r,writeState,readState);
    barrier(l,s.history.Get(),readState,writeState);
    s.history.Swap(nextFrame);
    NVSDK_NGX_D3D12_DLSS_Eval_Params ep{};
    ep.Feature.pInColor=s.color.Get();ep.Feature.pInOutput=s.output.Get();
    ep.pInDepth=s.depth.Get();ep.pInMotionVectors=s.motion.Get();
    ep.InMVScaleX=ep.InMVScaleY=1;ep.InReset=params.reset;
    ep.InRenderSubrectDimensions={w/2,h/2};
    ep.InJitterOffsetX=params.jx;ep.InJitterOffsetY=params.jy;
    auto result=NGX_D3D12_EVALUATE_DLSS_EXT(l,s.feature,s.params,&ep);
    for(auto r:{s.color.Get(),s.depth.Get(),s.motion.Get()})barrier(l,r,readState,writeState);
    if(NVSDK_NGX_FAILED(result)) {
        barrier(l,src,readState,D3D12_RESOURCE_STATE_COMMON);
        return result;
    }
    barrier(l,s.output.Get(),writeState,D3D12_RESOURCE_STATE_COPY_SOURCE);
    barrier(l,src,readState,D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION a{src,D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    D3D12_TEXTURE_COPY_LOCATION b{s.output.Get(),D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    l->CopyTextureRegion(&a,0,0,0,&b,nullptr);
    barrier(l,src,D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_COMMON);
    barrier(l,s.output.Get(),D3D12_RESOURCE_STATE_COPY_SOURCE,writeState);
    ++s.frame;
    return 0;
}
