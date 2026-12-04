#pragma once

#include <windef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Called on the window thread with its OpenGL context current.
int dx11_init(HWND window);
int dx11_ready(void);
int dx11_begin(int width, int height, unsigned int* framebuffer);
// Returns -1 if the compositor is busy, 0 on failure, or 1 after presenting.
int dx11_present(int x, int y, int width, int height, int vsync, int sharpen);
void dx11_shutdown(void);

#ifdef __cplusplus
}
#endif
