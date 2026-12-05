#pragma once
#include <cstdint>

// Contract used by the local test target and the injected DLL.
// RGB24, top-down, packed rows, stride == width * 3.
using FrameReadFn = int(__stdcall*)(std::uint8_t* pixels, int width, int height,
                                    int stride, int pixelFormat);
constexpr int PIXEL_FORMAT_RGB24 = 1;
