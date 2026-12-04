#pragma once

#include <d3d12.h>
#include <wrl/client.h>
#include <utility>

// One scene frame. The caller owns GPU synchronization and must wait before replacing it.
// Draw the scene in RENDER_TARGET/DEPTH_WRITE, then transition to the states required by the consumer.
class Dx12Scene {
public:
    static constexpr DXGI_FORMAT color_format = DXGI_FORMAT_R8G8B8A8_UNORM;
    static constexpr DXGI_FORMAT depth_format = DXGI_FORMAT_D32_FLOAT;

    static D3D12_RESOURCE_DESC render_texture(UINT width, UINT height, DXGI_FORMAT format,
                                               D3D12_RESOURCE_FLAGS flags)
    {
        D3D12_RESOURCE_DESC texture = {};
        texture.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        texture.Width = width;
        texture.Height = height;
        texture.DepthOrArraySize = texture.MipLevels = texture.SampleDesc.Count = 1;
        texture.Format = format;
        texture.Flags = flags;
        return texture;
    }

    HRESULT create(ID3D12Device& device, UINT width, UINT height)
    {
        if (!width || !height || width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
            height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION) return E_INVALIDARG;

        Dx12Scene next;
        D3D12_DESCRIPTOR_HEAP_DESC heap = {D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1};
        HRESULT hr = device.CreateDescriptorHeap(&heap, IID_PPV_ARGS(&next.rtv_));
        if (FAILED(hr)) return hr;
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
        hr = device.CreateDescriptorHeap(&heap, IID_PPV_ARGS(&next.dsv_));
        if (FAILED(hr)) return hr;

        D3D12_HEAP_PROPERTIES memory = {};
        memory.Type = D3D12_HEAP_TYPE_DEFAULT;
        memory.CreationNodeMask = memory.VisibleNodeMask = 1;
        auto texture = render_texture(width, height, color_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
        hr = device.CreateCommittedResource(&memory, D3D12_HEAP_FLAG_NONE, &texture,
            D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&next.color_));
        if (FAILED(hr)) return hr;

        texture.Format = DXGI_FORMAT_R32_TYPELESS; // D32_FLOAT for depth writes, R32_FLOAT for sampling.
        texture.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        D3D12_CLEAR_VALUE clear = {};
        clear.Format = depth_format;
        clear.DepthStencil.Depth = 1.0f;
        hr = device.CreateCommittedResource(&memory, D3D12_HEAP_FLAG_NONE, &texture,
            D3D12_RESOURCE_STATE_DEPTH_WRITE, &clear, IID_PPV_ARGS(&next.depth_));
        if (FAILED(hr)) return hr;

        device.CreateRenderTargetView(next.color(), nullptr, next.rtv());
        D3D12_DEPTH_STENCIL_VIEW_DESC depth_view = {};
        depth_view.Format = depth_format;
        depth_view.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        device.CreateDepthStencilView(next.depth(), &depth_view, next.dsv());
        *this = std::move(next);
        return S_OK;
    }

    ID3D12Resource* color() const { return color_.Get(); }
    ID3D12Resource* depth() const { return depth_.Get(); }
    D3D12_CPU_DESCRIPTOR_HANDLE rtv() const { return rtv_->GetCPUDescriptorHandleForHeapStart(); }
    D3D12_CPU_DESCRIPTOR_HANDLE dsv() const { return dsv_->GetCPUDescriptorHandleForHeapStart(); }

private:
    Microsoft::WRL::ComPtr<ID3D12Resource> color_, depth_;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> rtv_, dsv_;
};
