#pragma once
#include <windef.h>

#ifdef __cplusplus
extern "C" {
#endif

int dx12_init(HWND window);
enum dx12_frame_status { DX12_FRAME_FAILED = -1, DX12_FRAME_WAITING, DX12_FRAME_READY };
enum dx12_frame_status dx12_ready(void);
HANDLE dx12_wait_handle(void);
void dx12_wake(void);
int dx12_refresh_mode(int enabled);
int dx12_repeat(int w, int h, int x, int y, int vw, int vh, int sharpen);
int dx12_begin(int width, int height, unsigned int* framebuffer);
int dx12_present(int x, int y, int width, int height, int vsync, int sharpen);
void dx12_shutdown(void);

#ifdef __cplusplus
}
#endif
