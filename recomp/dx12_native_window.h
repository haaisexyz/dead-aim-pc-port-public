#pragma once

#include "dx12_scene.h"
#include "dx12_window.h"

// On the window thread. The caller records scene draws between begin and present
// and leaves the color and depth resources in RENDER_TARGET and DEPTH_WRITE.
bool dx12_native_init(HWND window);
ID3D12Device* dx12_native_device();
bool dx12_native_begin(int output_width, int output_height, int render_width, int render_height,
                       ID3D12GraphicsCommandList** commands, const Dx12Scene** scene);
bool dx12_native_present(int vsync);
