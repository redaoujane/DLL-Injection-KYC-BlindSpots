#include "FrameSource.h"
#include <windows.h>
#include <cstdio>
#include <vector>

// A deliberately simple, exported read function stands in for the specific
// frame-read call in YOUR test application. It produces a moving RGB24 test pattern.
extern "C" __declspec(dllexport) int __stdcall FrameSource_Read(
    std::uint8_t* pixels, int width, int height, int stride, int format) {
    if (!pixels || width <= 0 || height <= 0 || stride < width * 3 || format != PIXEL_FORMAT_RGB24) return 0;
    static unsigned tick = 0;
    ++tick;
    for (int y = 0; y < height; ++y) {
        auto* row = pixels + static_cast<size_t>(y) * stride;
        for (int x = 0; x < width; ++x) {
            row[x * 3 + 0] = static_cast<std::uint8_t>((x + tick) & 255); // R
            row[x * 3 + 1] = static_cast<std::uint8_t>((y * 2) & 255);    // G
            row[x * 3 + 2] = static_cast<std::uint8_t>((x + y) & 255);    // B
        }
    }
    return 1;
}

int main() {
    constexpr int w = 640, h = 480, stride = w * 3;
    std::vector<std::uint8_t> frame(static_cast<size_t>(stride) * h);
    std::puts("CameraTestTarget running. Inject HookCamera.dll into this PID.");
    std::printf("PID: %lu\n", GetCurrentProcessId());
    for (;;) {
        FrameSource_Read(frame.data(), w, h, stride, PIXEL_FORMAT_RGB24);
        Sleep(33);
    }
}
