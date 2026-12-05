#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif

#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <dshow.h>
#include <MinHook.h>
#include "FrameSource.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "strmiids.lib")

namespace {

std::mutex g_logMutex;
std::wstring g_logPath;
std::wstring g_iniPath;
std::wstring g_dllDir;
std::atomic<bool> g_mhInitialized{false};
std::atomic<uint64_t> g_readSampleHits{0};
std::atomic<uint64_t> g_frameReadHits{0};
std::atomic<uint64_t> g_asyncReadSampleHits{0};
std::atomic<uint64_t> g_mediaSourceStartHits{0};
std::atomic<uint64_t> g_directShowRenderHits{0};
std::atomic<uint64_t> g_readSampleOriginalMissingHits{0};
std::atomic<IMFSourceReader*> g_activeSourceReader{nullptr}; // ←←← زيدت هادي

std::wstring GetDllDir(HMODULE hModule) {
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(hModule, buf, MAX_PATH);
    std::wstring s(buf);
    const auto pos = s.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : s.substr(0, pos);
}

std::wstring ResolvePathAgainstDir(const std::wstring& rawPath, const std::wstring& baseDir) {
    if (rawPath.empty()) return L"";
    const bool isDriveOrUnc =
        (rawPath.size() >= 2 && rawPath[1] == L':') ||
        (rawPath.size() >= 2 && rawPath[0] == L'\\' && rawPath[1] == L'\\');
    if (isDriveOrUnc) return rawPath;
    if (rawPath[0] == L'\\' || rawPath[0] == L'/') {
        return baseDir + rawPath;
    }
    return baseDir + L"\\" + rawPath;
}

void LogMsg(const char* msg) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logPath.empty()) return;

    SYSTEMTIME st{};
    GetLocalTime(&st);
    char timeBuf[64]{};
    std::snprintf(timeBuf, sizeof(timeBuf), "%04u-%02u-%02u %02u:%02u:%02u",
                  st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

    std::ofstream ofs(g_logPath, std::ios::app);
    if (ofs.is_open()) {
        ofs << timeBuf << " " << msg << "\n";
        ofs.flush();
    }
}

struct ReplaceConfig {
    bool enabled = false;
    bool replaceEnabled = false;
    int offsetX = 0;
    int offsetY = 0;
    double scale = 1.0;
    std::wstring replaceImage;
};

ReplaceConfig ReadConfig() {
    ReplaceConfig cfg;
    if (g_iniPath.empty()) return cfg;
    cfg.enabled = GetPrivateProfileIntW(L"calibration", L"enabled", 1, g_iniPath.c_str()) != 0;
    cfg.replaceEnabled = GetPrivateProfileIntW(L"calibration", L"replace_enabled", 0, g_iniPath.c_str()) != 0;
    cfg.offsetX = GetPrivateProfileIntW(L"calibration", L"offset_x", 0, g_iniPath.c_str());
    cfg.offsetY = GetPrivateProfileIntW(L"calibration", L"offset_y", 0, g_iniPath.c_str());

    wchar_t scaleBuf[64]{};
    GetPrivateProfileStringW(L"calibration", L"scale", L"1.0", scaleBuf, _countof(scaleBuf), g_iniPath.c_str());
    double sc = _wtof(scaleBuf);
    cfg.scale = (sc >= 0.05 && sc <= 20.0) ? sc : 1.0;

    wchar_t imgBuf[MAX_PATH]{};
    GetPrivateProfileStringW(L"calibration", L"replace_image", L"", imgBuf, _countof(imgBuf), g_iniPath.c_str());
    cfg.replaceImage = ResolvePathAgainstDir(imgBuf, g_dllDir);
    return cfg;
}

bool LoadBmp24(const std::wstring& path, int& outW, int& outH, std::vector<uint8_t>& outRgb24TopDown) {
    if (path.empty()) return false;
    HANDLE hFile = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return false;

    DWORD fileSize = GetFileSize(hFile, nullptr);
    if (fileSize < sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) || fileSize > 64 * 1024 * 1024) {
        CloseHandle(hFile);
        return false;
    }

    std::vector<uint8_t> buf(fileSize);
    DWORD bytesRead = 0;
    if (!ReadFile(hFile, buf.data(), fileSize, &bytesRead, nullptr) || bytesRead != fileSize) {
        CloseHandle(hFile);
        return false;
    }
    CloseHandle(hFile);

    const auto* bfh = reinterpret_cast<const BITMAPFILEHEADER*>(buf.data());
    if (bfh->bfType != 0x4D42 || bfh->bfOffBits >= fileSize) return false;

    const auto* bih = reinterpret_cast<const BITMAPINFOHEADER*>(buf.data() + sizeof(BITMAPFILEHEADER));
    if (bih->biWidth <= 0 || bih->biHeight == 0 || bih->biBitCount != 24 || bih->biCompression != BI_RGB) {
        return false;
    }

    const int w = bih->biWidth;
    const int h = (bih->biHeight > 0) ? bih->biHeight : -bih->biHeight;
    const bool bottomUp = (bih->biHeight > 0);
    const size_t rowStride = ((static_cast<size_t>(w) * 3 + 3) / 4) * 4;
    const uint8_t* pixelBase = buf.data() + bfh->bfOffBits;

    if (bfh->bfOffBits + rowStride * static_cast<size_t>(h) > fileSize) return false;

    outW = w;
    outH = h;
    outRgb24TopDown.resize(static_cast<size_t>(w) * static_cast<size_t>(h) * 3);

    for (int y = 0; y < h; ++y) {
        const int srcY = bottomUp ? (h - 1 - y) : y;
        const uint8_t* srcRow = pixelBase + static_cast<size_t>(srcY) * rowStride;
        uint8_t* dstRow = outRgb24TopDown.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 3;
        std::memcpy(dstRow, srcRow, static_cast<size_t>(w) * 3);
    }
    return true;
}

void BlitScaledBmp24ToRgb24(const uint8_t* srcBmp, int srcW, int srcH,
                            uint8_t* dstFrame, int dstW, int dstH, int strideBytes,
                            int offsetX, int offsetY, double scale) {
    if (!srcBmp || !dstFrame || srcW <= 0 || srcH <= 0 || dstW <= 0 || dstH <= 0) return;

    const double effScale = (scale > 0.05 && scale <= 20.0) ? scale : 1.0;
    for (int y = 0; y < dstH; ++y) {
        uint8_t* rowPtr = dstFrame + static_cast<size_t>(y) * static_cast<size_t>(strideBytes);
        for (int x = 0; x < dstW; ++x) {
            const double sx = ((static_cast<double>(x) - offsetX) / effScale) * (static_cast<double>(srcW) / dstW);
            const double sy = ((static_cast<double>(y) - offsetY) / effScale) * (static_cast<double>(srcH) / dstH);
            const int ix = static_cast<int>(sx);
            const int iy = static_cast<int>(sy);
            if (ix >= 0 && ix < srcW && iy >= 0 && iy < srcH) {
                const uint8_t* sp = srcBmp + (static_cast<size_t>(iy) * srcW + ix) * 3;
                rowPtr[x * 3 + 0] = sp[0];
                rowPtr[x * 3 + 1] = sp[1];
                rowPtr[x * 3 + 2] = sp[2];
            } else {
                rowPtr[x * 3 + 0] = 0;
                rowPtr[x * 3 + 1] = 0;
                rowPtr[x * 3 + 2] = 0;
            }
        }
    }
}

inline uint8_t ClampU8(int v) {
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

inline void BgrToYuv(uint8_t b, uint8_t g, uint8_t r, uint8_t& y, uint8_t& u, uint8_t& v) {
    const int yi = ((66 * r + 129 * g + 25 * b + 128) >> 8) + 16;
    const int ui = ((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128;
    const int vi = ((112 * r - 94 * g - 18 * b + 128) >> 8) + 128;
    y = ClampU8(yi);
    u = ClampU8(ui);
    v = ClampU8(vi);
}

void BlitScaledBmp24ToYuy2(const uint8_t* srcBmp, int srcW, int srcH,
                           uint8_t* dstFrame, int dstW, int dstH, int strideBytes,
                           int offsetX, int offsetY, double scale) {
    if (!srcBmp || !dstFrame || srcW <= 0 || srcH <= 0 || dstW <= 0 || dstH <= 0) return;

    const double effScale = (scale > 0.05 && scale <= 20.0) ? scale : 1.0;
    const int evenW = dstW - (dstW % 2);
    for (int y = 0; y < dstH; ++y) {
        uint8_t* rowPtr = dstFrame + static_cast<size_t>(y) * static_cast<size_t>(strideBytes);
        for (int x = 0; x < evenW; x += 2) {
            auto sampleAt = [&](int px, int py, uint8_t& yOut, uint8_t& uOut, uint8_t& vOut) {
                const double sx = ((static_cast<double>(px) - offsetX) / effScale) * (static_cast<double>(srcW) / dstW);
                const double sy = ((static_cast<double>(py) - offsetY) / effScale) * (static_cast<double>(srcH) / dstH);
                const int ix = static_cast<int>(sx);
                const int iy = static_cast<int>(sy);
                if (ix >= 0 && ix < srcW && iy >= 0 && iy < srcH) {
                    const uint8_t* sp = srcBmp + (static_cast<size_t>(iy) * srcW + ix) * 3;
                    BgrToYuv(sp[0], sp[1], sp[2], yOut, uOut, vOut);
                } else {
                    BgrToYuv(0, 0, 0, yOut, uOut, vOut);
                }
            };
            uint8_t y0 = 0, u0 = 128, v0 = 128, y1 = 0, u1 = 128, v1 = 128;
            sampleAt(x, y, y0, u0, v0);
            sampleAt(x + 1, y, y1, u1, v1);
            rowPtr[x * 2 + 0] = y0;
            rowPtr[x * 2 + 1] = static_cast<uint8_t>((static_cast<int>(u0) + static_cast<int>(u1)) / 2);
            rowPtr[x * 2 + 2] = y1;
            rowPtr[x * 2 + 3] = static_cast<uint8_t>((static_cast<int>(v0) + static_cast<int>(v1)) / 2);
        }
    }
}

void BlitScaledBmp24ToNv12(const uint8_t* srcBmp, int srcW, int srcH,
                          uint8_t* dstFrame, int dstW, int dstH, int strideBytes,
                          int offsetX, int offsetY, double scale) {
    if (!srcBmp || !dstFrame || srcW <= 0 || srcH <= 0 || dstW <= 0 || dstH <= 0) return;

    const double effScale = (scale > 0.05 && scale <= 20.0) ? scale : 1.0;
    const int evenW = dstW - (dstW % 2);
    const int evenH = dstH - (dstH % 2);
    uint8_t* yPlane = dstFrame;
    uint8_t* uvPlane = dstFrame + static_cast<size_t>(strideBytes) * static_cast<size_t>(dstH);

    for (int y = 0; y < evenH; y += 2) {
        uint8_t* yRow0 = yPlane + static_cast<size_t>(y) * static_cast<size_t>(strideBytes);
        uint8_t* yRow1 = yPlane + static_cast<size_t>(y + 1) * static_cast<size_t>(strideBytes);
        uint8_t* uvRow = uvPlane + static_cast<size_t>(y / 2) * static_cast<size_t>(strideBytes);

        for (int x = 0; x < evenW; x += 2) {
            auto sampleAt = [&](int px, int py, uint8_t& yOut, uint8_t& uOut, uint8_t& vOut) {
                const double sx = ((static_cast<double>(px) - offsetX) / effScale) * (static_cast<double>(srcW) / dstW);
                const double sy = ((static_cast<double>(py) - offsetY) / effScale) * (static_cast<double>(srcH) / dstH);
                const int ix = static_cast<int>(sx);
                const int iy = static_cast<int>(sy);
                if (ix >= 0 && ix < srcW && iy >= 0 && iy < srcH) {
                    const uint8_t* sp = srcBmp + (static_cast<size_t>(iy) * srcW + ix) * 3;
                    BgrToYuv(sp[0], sp[1], sp[2], yOut, uOut, vOut);
                } else {
                    BgrToYuv(0, 0, 0, yOut, uOut, vOut);
                }
            };

            uint8_t y00 = 0, u00 = 128, v00 = 128;
            uint8_t y01 = 0, u01 = 128, v01 = 128;
            uint8_t y10 = 0, u10 = 128, v10 = 128;
            uint8_t y11 = 0, u11 = 128, v11 = 128;
            sampleAt(x, y, y00, u00, v00);
            sampleAt(x + 1, y, y01, u01, v01);
            sampleAt(x, y + 1, y10, u10, v10);
            sampleAt(x + 1, y + 1, y11, u11, v11);

            yRow0[x] = y00;
            yRow0[x + 1] = y01;
            yRow1[x] = y10;
            yRow1[x + 1] = y11;

            uvRow[x + 0] = static_cast<uint8_t>((static_cast<int>(u00) + u01 + u10 + u11) / 4);
            uvRow[x + 1] = static_cast<uint8_t>((static_cast<int>(v00) + v01 + v10 + v11) / 4);
        }
    }
}

// ===================================================================
// Local test-only hook for CameraTestTarget
// ===================================================================
FrameReadFn g_origFrameSourceRead = nullptr;

int __stdcall HookedFrameSourceRead(std::uint8_t* pixels, int width, int height,
                                    int stride, int pixelFormat) {
    const int ret = g_origFrameSourceRead
        ? g_origFrameSourceRead(pixels, width, height, stride, pixelFormat)
        : 0;
    const uint64_t hit = ++g_frameReadHits;
    if (hit <= 3 || (hit % 120 == 0)) {
        char buf[128]{};
        std::snprintf(buf, sizeof(buf), "HookedFrameSourceRead hit=%llu ret=%d w=%d h=%d fmt=%d",
                      static_cast<unsigned long long>(hit), ret, width, height, pixelFormat);
        LogMsg(buf);
    }
    if (ret != 0 && pixels && width > 0 && height > 0 && stride >= width * 3 &&
        pixelFormat == PIXEL_FORMAT_RGB24) {
        ReplaceConfig cfg = ReadConfig();
        if (cfg.enabled && cfg.replaceEnabled) {
            int bmpW = 0, bmpH = 0;
            std::vector<uint8_t> bmpData;
            if (LoadBmp24(cfg.replaceImage, bmpW, bmpH, bmpData)) {
                BlitScaledBmp24ToRgb24(bmpData.data(), bmpW, bmpH, pixels, width, height,
                                       stride, cfg.offsetX, cfg.offsetY, cfg.scale);
            }
        }
    }
    return ret;
}

// ===================================================================
// Media Foundation type definitions
// ===================================================================
using ReadSampleFn = HRESULT(STDMETHODCALLTYPE*)(
    IMFSourceReader* This,
    DWORD dwStreamIndex,
    DWORD dwControlFlags,
    DWORD* pdwActualStreamIndex,
    DWORD* pdwStreamFlags,
    LONGLONG* pllTimestamp,
    IMFSample** ppSample);

using CreateSourceReaderFromMediaSourceFn = HRESULT(WINAPI*)(
    IMFMediaSource* pMediaSource,
    IMFAttributes* pAttributes,
    IMFSourceReader** ppSourceReader);

using CreateSourceReaderFromUrlFn = HRESULT(WINAPI*)(
    LPCWSTR pwszURL,
    IMFAttributes* pAttributes,
    IMFSourceReader** ppSourceReader);

using CreateSourceReaderFromByteStreamFn = HRESULT(WINAPI*)(
    IMFByteStream* pByteStream,
    IMFAttributes* pAttributes,
    IMFSourceReader** ppSourceReader);

using CreateDeviceSourceFn = HRESULT(WINAPI*)(
    IMFAttributes* pAttributes,
    IMFMediaSource** ppSource);

using OnReadSampleFn = HRESULT(STDMETHODCALLTYPE*)(
    IMFSourceReaderCallback* This,
    HRESULT hrStatus,
    DWORD dwStreamIndex,
    DWORD dwStreamFlags,
    LONGLONG llTimestamp,
    IMFSample* pSample);

using MediaSourceStartFn = HRESULT(STDMETHODCALLTYPE*)(
    IMFMediaSource* This,
    IMFPresentationDescriptor* pPresentationDescriptor,
    const GUID* pguidTimeFormat,
    const PROPVARIANT* pvarStartPosition);

using MediaSourceShutdownFn = HRESULT(STDMETHODCALLTYPE*)(IMFMediaSource* This);

using GraphAddFilterFn = HRESULT(STDMETHODCALLTYPE*)(IGraphBuilder* This, IBaseFilter* pFilter, LPCWSTR pName);
using GraphRenderFileFn = HRESULT(STDMETHODCALLTYPE*)(IGraphBuilder* This, LPCWSTR lpcwstrFile, LPCWSTR lpcwstrPlayList);
using GraphAddSourceFilterFn = HRESULT(STDMETHODCALLTYPE*)(IGraphBuilder* This, LPCWSTR lpcwstrFileName, LPCWSTR lpcwstrFilterName, IBaseFilter** ppFilter);
using CaptureRenderStreamFn = HRESULT(STDMETHODCALLTYPE*)(ICaptureGraphBuilder2* This, const GUID* pCategory, const GUID* pType, IUnknown* pSource, IBaseFilter* pCompressor, IBaseFilter* pRenderer);
using CoCreateInstanceFn = HRESULT(WINAPI*)(REFCLSID rclsid, LPUNKNOWN pUnkOuter, DWORD dwClsContext, REFIID riid, LPVOID* ppv);

// ===================================================================
// Globals for hooks
// ===================================================================
CreateSourceReaderFromMediaSourceFn g_origCreateSourceReader = nullptr;
CreateSourceReaderFromUrlFn g_origCreateSourceReaderFromUrl = nullptr;
CreateSourceReaderFromByteStreamFn g_origCreateSourceReaderFromByteStream = nullptr;
CreateDeviceSourceFn g_origCreateDeviceSource = nullptr;
CoCreateInstanceFn g_origCoCreateInstance = nullptr;
std::mutex g_readSampleHookMutex;
std::unordered_map<void*, ReadSampleFn> g_readSampleOriginals;
std::unordered_map<void*, OnReadSampleFn> g_asyncReadSampleOriginals;
std::unordered_map<void*, MediaSourceStartFn> g_mediaSourceStartOriginals;
std::unordered_map<void*, MediaSourceShutdownFn> g_mediaSourceShutdownOriginals;
std::unordered_map<void*, GraphAddFilterFn> g_graphAddFilterOriginals;
std::unordered_map<void*, GraphRenderFileFn> g_graphRenderFileOriginals;
std::unordered_map<void*, GraphAddSourceFilterFn> g_graphAddSourceFilterOriginals;
std::unordered_map<void*, CaptureRenderStreamFn> g_captureRenderStreamOriginals;

// ===================================================================
// TryReplaceMfSample
// ===================================================================
void TryReplaceMfSample(IMFSourceReader* reader, DWORD dwStreamIndex, IMFSample* pSample) {
    if (!reader || !pSample) return;
    if (dwStreamIndex != MF_SOURCE_READER_FIRST_VIDEO_STREAM && dwStreamIndex != 0) return;
    if (g_iniPath.empty()) return;

    static ReplaceConfig cachedCfg;
    static std::vector<uint8_t> cachedBmp;
    static int cachedBmpW = 0, cachedBmpH = 0;
    static std::wstring cachedBmpPath;
    static FILETIME cachedIniTime{};
    static bool cacheInitialized = false;
    static std::mutex cacheMutex;

    {
        std::lock_guard<std::mutex> lock(cacheMutex);

        bool iniChanged = false;
        HANDLE h = CreateFileW(g_iniPath.c_str(), GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            FILETIME wt{};
            if (GetFileTime(h, nullptr, nullptr, &wt)) {
                if (!cacheInitialized || CompareFileTime(&wt, &cachedIniTime) != 0) {
                    cachedIniTime = wt;
                    iniChanged = true;
                }
            }
            CloseHandle(h);
        }

        if (!cacheInitialized || iniChanged) {
            cachedCfg = ReadConfig();
            if (cachedCfg.replaceImage != cachedBmpPath) {
                cachedBmp.clear(); cachedBmpW = 0; cachedBmpH = 0;
                if (!cachedCfg.replaceImage.empty()) {
                    if (LoadBmp24(cachedCfg.replaceImage, cachedBmpW, cachedBmpH, cachedBmp)) {
                        cachedBmpPath = cachedCfg.replaceImage;
                        LogMsg("Hook: BMP cached successfully");
                    } else {
                        LogMsg("Hook: BMP load FAILED (check file is 24-bit uncompressed BMP)");
                    }
                }
            }
            cacheInitialized = true;
        }
    }

    if (!cachedCfg.enabled || !cachedCfg.replaceEnabled) return;
    if (cachedBmp.empty() || cachedBmpW <= 0 || cachedBmpH <= 0) return;

    IMFMediaType* pType = nullptr;
    if (FAILED(reader->GetCurrentMediaType(dwStreamIndex, &pType)) || !pType) return;
    GUID subtype{};
    pType->GetGUID(MF_MT_SUBTYPE, &subtype);
    UINT32 w = 0, h = 0;
    MFGetAttributeSize(pType, MF_MT_FRAME_SIZE, &w, &h);
    UINT32 rawStride = 0;
    pType->GetUINT32(MF_MT_DEFAULT_STRIDE, &rawStride);
    pType->Release();
    if (w == 0 || h == 0) return;

    int stride = static_cast<int>(rawStride);
    if (stride == 0) {
        if (IsEqualGUID(subtype, MFVideoFormat_RGB24)) stride = static_cast<int>(w) * 3;
        else if (IsEqualGUID(subtype, MFVideoFormat_YUY2)) stride = static_cast<int>(w) * 2;
        else if (IsEqualGUID(subtype, MFVideoFormat_NV12)) stride = static_cast<int>(w);
    }
    if (stride < 0) {
        LogMsg("Hook: negative stride detected, skipping replace");
        return;
    }

    auto applyToBuffer = [&](uint8_t* p, int st) {
        if (!p || st <= 0) return;
        if (IsEqualGUID(subtype, MFVideoFormat_RGB24)) {
            int s = (st >= static_cast<int>(w * 3)) ? st : static_cast<int>(w * 3);
            BlitScaledBmp24ToRgb24(cachedBmp.data(), cachedBmpW, cachedBmpH, p,
                                   static_cast<int>(w), static_cast<int>(h),
                                   s, cachedCfg.offsetX, cachedCfg.offsetY, cachedCfg.scale);
        } else if (IsEqualGUID(subtype, MFVideoFormat_YUY2)) {
            int s = (st >= static_cast<int>(w * 2)) ? st : static_cast<int>(w * 2);
            BlitScaledBmp24ToYuy2(cachedBmp.data(), cachedBmpW, cachedBmpH, p,
                                  static_cast<int>(w), static_cast<int>(h),
                                  s, cachedCfg.offsetX, cachedCfg.offsetY, cachedCfg.scale);
        } else if (IsEqualGUID(subtype, MFVideoFormat_NV12)) {
            int s = (st >= static_cast<int>(w)) ? st : static_cast<int>(w);
            BlitScaledBmp24ToNv12(cachedBmp.data(), cachedBmpW, cachedBmpH, p,
                                  static_cast<int>(w), static_cast<int>(h),
                                  s, cachedCfg.offsetX, cachedCfg.offsetY, cachedCfg.scale);
        }
    };

    IMFMediaBuffer* pBuffer = nullptr;
    if (SUCCEEDED(pSample->ConvertToContiguousBuffer(&pBuffer)) && pBuffer) {
        BYTE* pData = nullptr;
        DWORD maxLen = 0, curLen = 0;
        if (SUCCEEDED(pBuffer->Lock(&pData, &maxLen, &curLen)) && pData && curLen > 0) {
            applyToBuffer(pData, stride);
        }
        pBuffer->Unlock();
        pBuffer->Release();
        return;
    }

    IMFMediaBuffer* pRaw = nullptr;
    if (SUCCEEDED(pSample->GetBufferByIndex(0, &pRaw)) && pRaw) {
        IMF2DBuffer* p2D = nullptr;
        if (SUCCEEDED(pRaw->QueryInterface(IID_PPV_ARGS(&p2D))) && p2D) {
            BYTE* pScanline0 = nullptr;
            LONG lPitch = 0;
            if (SUCCEEDED(p2D->Lock2D(&pScanline0, &lPitch)) && pScanline0) {
                if (lPitch < 0) {
                    LogMsg("Hook: 2D buffer negative pitch, skipping");
                } else {
                    applyToBuffer(pScanline0, static_cast<int>(lPitch));
                }
                p2D->Unlock2D();
            }
            p2D->Release();
        }
        pRaw->Release();
    }
}

// ===================================================================
// HookedReadSample
// ===================================================================
HRESULT STDMETHODCALLTYPE HookedReadSample(
    IMFSourceReader* This,
    DWORD dwStreamIndex,
    DWORD dwControlFlags,
    DWORD* pdwActualStreamIndex,
    DWORD* pdwStreamFlags,
    LONGLONG* pllTimestamp,
    IMFSample** ppSample) {
    
    if (This) g_activeSourceReader.store(This); // ←←← زيدت هادي

    ReadSampleFn original = nullptr;
    if (This) {
        void** vtbl = *reinterpret_cast<void***>(This);
        if (vtbl) {
            std::lock_guard<std::mutex> lock(g_readSampleHookMutex);
            const auto it = g_readSampleOriginals.find(vtbl[9]);
            if (it != g_readSampleOriginals.end()) original = it->second;
        }
    }

    if (!original) {
        const uint64_t miss = ++g_readSampleOriginalMissingHits;
        if (miss <= 3 || (miss % 120 == 0)) {
            char msg[160]{};
            std::snprintf(msg, sizeof(msg),
                "HookedReadSample: original NOT FOUND for current vtbl[9] (miss=%llu)",
                static_cast<unsigned long long>(miss));
            LogMsg(msg);
        }
        return E_FAIL;
    }

    const HRESULT hr = original(This, dwStreamIndex, dwControlFlags,
                                pdwActualStreamIndex, pdwStreamFlags, pllTimestamp, ppSample);

    const uint64_t hit = ++g_readSampleHits;
    if (hit <= 5 || (hit % 120 == 0)) {
        char buf[140]{};
        std::snprintf(buf, sizeof(buf), "HookedReadSample hit=%llu hr=0x%08lX stream=%lu hasSample=%d",
                      static_cast<unsigned long long>(hit),
                      static_cast<unsigned long>(hr),
                      static_cast<unsigned long>(dwStreamIndex),
                      (ppSample && *ppSample) ? 1 : 0);
        LogMsg(buf);
    }

    if (SUCCEEDED(hr) && ppSample && *ppSample) {
        TryReplaceMfSample(This, dwStreamIndex, *ppSample);
    }
    return hr;
}

// ===================================================================
// HookedAsyncOnReadSample - UPDATED
// ===================================================================
HRESULT STDMETHODCALLTYPE HookedAsyncOnReadSample(
    IMFSourceReaderCallback* This, HRESULT hrStatus, DWORD dwStreamIndex,
    DWORD dwStreamFlags, LONGLONG llTimestamp, IMFSample* pSample) {
    OnReadSampleFn original = nullptr;
    if (This) {
        void** vtbl = *reinterpret_cast<void***>(This);
        std::lock_guard<std::mutex> lock(g_readSampleHookMutex);
        if (vtbl) {
            const auto it = g_asyncReadSampleOriginals.find(vtbl[3]);
            if (it != g_asyncReadSampleOriginals.end()) original = it->second;
        }
    }
    const uint64_t hit = ++g_asyncReadSampleHits;
    if (hit <= 5 || (hit % 120 == 0)) {
        char msg[200]{};
        std::snprintf(msg, sizeof(msg),
            "IMFSourceReaderCallback::OnReadSample hit=%llu status=0x%08lX stream=%lu flags=0x%08lX sample=%p",
            static_cast<unsigned long long>(hit), static_cast<unsigned long>(hrStatus),
            static_cast<unsigned long>(dwStreamIndex), static_cast<unsigned long>(dwStreamFlags), pSample);
        LogMsg(msg);
    }
    
    // ←←← هنا كديرو التبديل قبل ما نعطيو الفريم لـ Chrome
    if (SUCCEEDED(hrStatus) && pSample) {
        IMFSourceReader* reader = g_activeSourceReader.load();
        if (reader) {
            TryReplaceMfSample(reader, dwStreamIndex, pSample);
        }
    }
    // ←←←

    return original ? original(This, hrStatus, dwStreamIndex, dwStreamFlags, llTimestamp, pSample) : E_FAIL;
}

HRESULT STDMETHODCALLTYPE HookedMediaSourceStart(
    IMFMediaSource* This, IMFPresentationDescriptor* pPresentationDescriptor,
    const GUID* pguidTimeFormat, const PROPVARIANT* pvarStartPosition) {
    MediaSourceStartFn original = nullptr;
    if (This) {
        void** vtbl = *reinterpret_cast<void***>(This);
        std::lock_guard<std::mutex> lock(g_readSampleHookMutex);
        if (vtbl) {
            const auto it = g_mediaSourceStartOriginals.find(vtbl[9]);
            if (it != g_mediaSourceStartOriginals.end()) original = it->second;
        }
    }
    const HRESULT hr = original ? original(This, pPresentationDescriptor, pguidTimeFormat, pvarStartPosition) : E_FAIL;
    const uint64_t hit = ++g_mediaSourceStartHits;
    char msg[180]{};
    std::snprintf(msg, sizeof(msg), "IMFMediaSource::Start hit=%llu source=%p hr=0x%08lX",
                  static_cast<unsigned long long>(hit), This, static_cast<unsigned long>(hr));
    LogMsg(msg);
    return hr;
}

HRESULT STDMETHODCALLTYPE HookedMediaSourceShutdown(IMFMediaSource* This) {
    MediaSourceShutdownFn original = nullptr;
    if (This) {
        void** vtbl = *reinterpret_cast<void***>(This);
        std::lock_guard<std::mutex> lock(g_readSampleHookMutex);
        if (vtbl) {
            const auto it = g_mediaSourceShutdownOriginals.find(vtbl[12]);
            if (it != g_mediaSourceShutdownOriginals.end()) original = it->second;
        }
    }
    const HRESULT hr = original ? original(This) : E_FAIL;
    char msg[128]{};
    std::snprintf(msg, sizeof(msg), "IMFMediaSource::Shutdown source=%p hr=0x%08lX", This, static_cast<unsigned long>(hr));
    LogMsg(msg);
    return hr;
}

void HookAsyncCallbackFromAttributes(IMFAttributes* pAttributes) {
    if (!pAttributes || !g_mhInitialized.load()) return;
    IMFSourceReaderCallback* callback = nullptr;
    if (FAILED(pAttributes->GetUnknown(MF_SOURCE_READER_ASYNC_CALLBACK, IID_PPV_ARGS(&callback))) || !callback) return;
    void** vtbl = *reinterpret_cast<void***>(callback);
    if (vtbl && vtbl[3]) {
        std::lock_guard<std::mutex> lock(g_readSampleHookMutex);
        if (g_asyncReadSampleOriginals.find(vtbl[3]) == g_asyncReadSampleOriginals.end()) {
            OnReadSampleFn original = nullptr;
            const MH_STATUS st = MH_CreateHook(vtbl[3], &HookedAsyncOnReadSample, reinterpret_cast<void**>(&original));
            if (st == MH_OK && MH_EnableHook(vtbl[3]) == MH_OK) {
                g_asyncReadSampleOriginals.emplace(vtbl[3], original);
                LogMsg("Hook enabled on IMFSourceReaderCallback::OnReadSample (async SourceReader path)");
            } else {
                char msg[140]{};
                std::snprintf(msg, sizeof(msg), "Async SourceReader callback hook unavailable (status=%d)", static_cast<int>(st));
                LogMsg(msg);
            }
        }
    }
    callback->Release();
}

void HookMediaSourceVtable(IMFMediaSource* pSource) {
    if (!pSource || !g_mhInitialized.load()) return;
    void** vtbl = *reinterpret_cast<void***>(pSource);
    if (!vtbl) return;
    std::lock_guard<std::mutex> lock(g_readSampleHookMutex);
    if (vtbl[9] && g_mediaSourceStartOriginals.find(vtbl[9]) == g_mediaSourceStartOriginals.end()) {
        MediaSourceStartFn original = nullptr;
        const MH_STATUS st = MH_CreateHook(vtbl[9], &HookedMediaSourceStart, reinterpret_cast<void**>(&original));
        if (st == MH_OK && MH_EnableHook(vtbl[9]) == MH_OK) {
            g_mediaSourceStartOriginals.emplace(vtbl[9], original);
            LogMsg("Hook enabled on IMFMediaSource::Start");
        }
    }
    if (vtbl[12] && g_mediaSourceShutdownOriginals.find(vtbl[12]) == g_mediaSourceShutdownOriginals.end()) {
        MediaSourceShutdownFn original = nullptr;
        const MH_STATUS st = MH_CreateHook(vtbl[12], &HookedMediaSourceShutdown, reinterpret_cast<void**>(&original));
        if (st == MH_OK && MH_EnableHook(vtbl[12]) == MH_OK) {
            g_mediaSourceShutdownOriginals.emplace(vtbl[12], original);
            LogMsg("Hook enabled on IMFMediaSource::Shutdown");
        }
    }
}

void HookSourceReaderVtable(IMFSourceReader* pReader) {
    if (!pReader || !g_mhInitialized.load()) return;
    void** vtbl = *reinterpret_cast<void***>(pReader);
    if (!vtbl) return;

    void* target = vtbl[9];
    if (!target) return;

    std::lock_guard<std::mutex> lock(g_readSampleHookMutex);
    if (g_readSampleOriginals.find(target) != g_readSampleOriginals.end()) return;

    ReadSampleFn original = nullptr;
    const MH_STATUS createStatus = MH_CreateHook(target, &HookedReadSample, reinterpret_cast<void**>(&original));
    {
        char msg[180]{};
        std::snprintf(msg, sizeof(msg), "MH_CreateHook IMFSourceReader::ReadSample target=%p vtbl=9 status=%d",
                      target, static_cast<int>(createStatus));
        LogMsg(msg);
    }
    if (createStatus != MH_OK) return;

    const MH_STATUS enableStatus = MH_EnableHook(target);
    {
        char msg[180]{};
        std::snprintf(msg, sizeof(msg), "MH_EnableHook IMFSourceReader::ReadSample target=%p vtbl=9 status=%d",
                      target, static_cast<int>(enableStatus));
        LogMsg(msg);
    }
    if (enableStatus == MH_OK) {
        g_readSampleOriginals.emplace(target, original);
        char msg[180]{};
        std::snprintf(msg, sizeof(msg), "Hook enabled on IMFSourceReader::ReadSample target=%p vtbl=9", target);
        LogMsg(msg);
    }
}

HRESULT WINAPI HookedCreateSourceReaderFromMediaSource(
    IMFMediaSource* pMediaSource,
    IMFAttributes* pAttributes,
    IMFSourceReader** ppSourceReader) {
    const HRESULT hr = g_origCreateSourceReader
        ? g_origCreateSourceReader(pMediaSource, pAttributes, ppSourceReader)
        : E_FAIL;
    if (SUCCEEDED(hr) && ppSourceReader && *ppSourceReader) {
        LogMsg("MFCreateSourceReaderFromMediaSource succeeded; observing source lifecycle and ReadSample");
        HookMediaSourceVtable(pMediaSource);
        HookAsyncCallbackFromAttributes(pAttributes);
        HookSourceReaderVtable(*ppSourceReader);
    }
    return hr;
}

HRESULT WINAPI HookedCreateSourceReaderFromUrl(
    LPCWSTR pwszURL, IMFAttributes* pAttributes, IMFSourceReader** ppSourceReader) {
    const HRESULT hr = g_origCreateSourceReaderFromUrl
        ? g_origCreateSourceReaderFromUrl(pwszURL, pAttributes, ppSourceReader) : E_FAIL;
    char msg[180]{};
    std::snprintf(msg, sizeof(msg), "MFCreateSourceReaderFromURL url=<redacted> hr=0x%08lX reader=%p",
                  static_cast<unsigned long>(hr), (ppSourceReader && *ppSourceReader) ? *ppSourceReader : nullptr);
    LogMsg(msg);
    if (SUCCEEDED(hr) && ppSourceReader && *ppSourceReader) {
        HookAsyncCallbackFromAttributes(pAttributes);
        HookSourceReaderVtable(*ppSourceReader);
    }
    return hr;
}

HRESULT WINAPI HookedCreateSourceReaderFromByteStream(
    IMFByteStream* pByteStream, IMFAttributes* pAttributes, IMFSourceReader** ppSourceReader) {
    const HRESULT hr = g_origCreateSourceReaderFromByteStream
        ? g_origCreateSourceReaderFromByteStream(pByteStream, pAttributes, ppSourceReader) : E_FAIL;
    char msg[180]{};
    std::snprintf(msg, sizeof(msg), "MFCreateSourceReaderFromByteStream stream=%p hr=0x%08lX reader=%p",
                  pByteStream, static_cast<unsigned long>(hr), (ppSourceReader && *ppSourceReader) ? *ppSourceReader : nullptr);
    LogMsg(msg);
    if (SUCCEEDED(hr) && ppSourceReader && *ppSourceReader) {
        HookAsyncCallbackFromAttributes(pAttributes);
        HookSourceReaderVtable(*ppSourceReader);
    }
    return hr;
}

HRESULT WINAPI HookedCreateDeviceSource(IMFAttributes* pAttributes, IMFMediaSource** ppSource) {
    const HRESULT hr = g_origCreateDeviceSource ? g_origCreateDeviceSource(pAttributes, ppSource) : E_FAIL;
    char msg[160]{};
    std::snprintf(msg, sizeof(msg), "MFCreateDeviceSource hr=0x%08lX source=%p", static_cast<unsigned long>(hr),
                  (ppSource && *ppSource) ? *ppSource : nullptr);
    LogMsg(msg);
    if (SUCCEEDED(hr) && ppSource && *ppSource) HookMediaSourceVtable(*ppSource);
    return hr;
}

HRESULT STDMETHODCALLTYPE HookedGraphAddFilter(IGraphBuilder* This, IBaseFilter* pFilter, LPCWSTR pName) {
    GraphAddFilterFn original = nullptr;
    if (This) { void** v = *reinterpret_cast<void***>(This); std::lock_guard<std::mutex> lock(g_readSampleHookMutex); if (v) { auto it = g_graphAddFilterOriginals.find(v[3]); if (it != g_graphAddFilterOriginals.end()) original = it->second; } }
    const HRESULT hr = original ? original(This, pFilter, pName) : E_FAIL;
    char msg[180]{};
    std::snprintf(msg, sizeof(msg), "DirectShow IGraphBuilder::AddFilter filter=%p name=<redacted> hr=0x%08lX", pFilter, static_cast<unsigned long>(hr));
    LogMsg(msg);
    return hr;
}

HRESULT STDMETHODCALLTYPE HookedGraphRenderFile(IGraphBuilder* This, LPCWSTR file, LPCWSTR playlist) {
    GraphRenderFileFn original = nullptr;
    if (This) { void** v = *reinterpret_cast<void***>(This); std::lock_guard<std::mutex> lock(g_readSampleHookMutex); if (v) { auto it = g_graphRenderFileOriginals.find(v[13]); if (it != g_graphRenderFileOriginals.end()) original = it->second; } }
    const HRESULT hr = original ? original(This, file, playlist) : E_FAIL;
    char msg[140]{};
    std::snprintf(msg, sizeof(msg), "DirectShow IGraphBuilder::RenderFile path=<redacted> hr=0x%08lX", static_cast<unsigned long>(hr));
    LogMsg(msg);
    return hr;
}

HRESULT STDMETHODCALLTYPE HookedGraphAddSourceFilter(IGraphBuilder* This, LPCWSTR file, LPCWSTR name, IBaseFilter** ppFilter) {
    GraphAddSourceFilterFn original = nullptr;
    if (This) { void** v = *reinterpret_cast<void***>(This); std::lock_guard<std::mutex> lock(g_readSampleHookMutex); if (v) { auto it = g_graphAddSourceFilterOriginals.find(v[14]); if (it != g_graphAddSourceFilterOriginals.end()) original = it->second; } }
    const HRESULT hr = original ? original(This, file, name, ppFilter) : E_FAIL;
    char msg[160]{};
    std::snprintf(msg, sizeof(msg), "DirectShow IGraphBuilder::AddSourceFilter path=<redacted> filter=%p hr=0x%08lX",
                  (ppFilter && *ppFilter) ? *ppFilter : nullptr, static_cast<unsigned long>(hr));
    LogMsg(msg);
    return hr;
}

HRESULT STDMETHODCALLTYPE HookedCaptureRenderStream(ICaptureGraphBuilder2* This, const GUID* category, const GUID* type,
                                                     IUnknown* source, IBaseFilter* compressor, IBaseFilter* renderer) {
    CaptureRenderStreamFn original = nullptr;
    if (This) { void** v = *reinterpret_cast<void***>(This); std::lock_guard<std::mutex> lock(g_readSampleHookMutex); if (v) { auto it = g_captureRenderStreamOriginals.find(v[7]); if (it != g_captureRenderStreamOriginals.end()) original = it->second; } }
    const HRESULT hr = original ? original(This, category, type, source, compressor, renderer) : E_FAIL;
    const uint64_t hit = ++g_directShowRenderHits;
    char msg[180]{};
    std::snprintf(msg, sizeof(msg), "DirectShow ICaptureGraphBuilder2::RenderStream hit=%llu source=%p hr=0x%08lX",
                  static_cast<unsigned long long>(hit), source, static_cast<unsigned long>(hr));
    LogMsg(msg);
    return hr;
}

void HookDirectShowObject(IUnknown* unknown) {
    if (!unknown || !g_mhInitialized.load()) return;
    IGraphBuilder* graph = nullptr;
    if (SUCCEEDED(unknown->QueryInterface(IID_PPV_ARGS(&graph))) && graph) {
        void** v = *reinterpret_cast<void***>(graph);
        std::lock_guard<std::mutex> lock(g_readSampleHookMutex);
        if (v && v[3] && g_graphAddFilterOriginals.find(v[3]) == g_graphAddFilterOriginals.end()) {
            GraphAddFilterFn original = nullptr;
            if (MH_CreateHook(v[3], &HookedGraphAddFilter, reinterpret_cast<void**>(&original)) == MH_OK && MH_EnableHook(v[3]) == MH_OK) {
                g_graphAddFilterOriginals.emplace(v[3], original); LogMsg("Hook enabled on DirectShow IGraphBuilder::AddFilter");
            }
        }
        if (v && v[13] && g_graphRenderFileOriginals.find(v[13]) == g_graphRenderFileOriginals.end()) {
            GraphRenderFileFn original = nullptr;
            if (MH_CreateHook(v[13], &HookedGraphRenderFile, reinterpret_cast<void**>(&original)) == MH_OK && MH_EnableHook(v[13]) == MH_OK) {
                g_graphRenderFileOriginals.emplace(v[13], original); LogMsg("Hook enabled on DirectShow IGraphBuilder::RenderFile");
            }
        }
        if (v && v[14] && g_graphAddSourceFilterOriginals.find(v[14]) == g_graphAddSourceFilterOriginals.end()) {
            GraphAddSourceFilterFn original = nullptr;
            if (MH_CreateHook(v[14], &HookedGraphAddSourceFilter, reinterpret_cast<void**>(&original)) == MH_OK && MH_EnableHook(v[14]) == MH_OK) {
                g_graphAddSourceFilterOriginals.emplace(v[14], original); LogMsg("Hook enabled on DirectShow IGraphBuilder::AddSourceFilter");
            }
        }
        graph->Release();
    }
    ICaptureGraphBuilder2* capture = nullptr;
    if (SUCCEEDED(unknown->QueryInterface(IID_PPV_ARGS(&capture))) && capture) {
        void** v = *reinterpret_cast<void***>(capture);
        std::lock_guard<std::mutex> lock(g_readSampleHookMutex);
        if (v && v[7] && g_captureRenderStreamOriginals.find(v[7]) == g_captureRenderStreamOriginals.end()) {
            CaptureRenderStreamFn original = nullptr;
            if (MH_CreateHook(v[7], &HookedCaptureRenderStream, reinterpret_cast<void**>(&original)) == MH_OK && MH_EnableHook(v[7]) == MH_OK) {
                g_captureRenderStreamOriginals.emplace(v[7], original); LogMsg("Hook enabled on DirectShow ICaptureGraphBuilder2::RenderStream");
            }
        }
        capture->Release();
    }
}

HRESULT WINAPI HookedCoCreateInstance(REFCLSID rclsid, LPUNKNOWN outer, DWORD context, REFIID riid, LPVOID* ppv) {
    const HRESULT hr = g_origCoCreateInstance ? g_origCoCreateInstance(rclsid, outer, context, riid, ppv) : E_FAIL;
    if (SUCCEEDED(hr) && ppv && *ppv &&
        (IsEqualCLSID(rclsid, CLSID_FilterGraph) || IsEqualCLSID(rclsid, CLSID_CaptureGraphBuilder2))) {
        LogMsg(IsEqualCLSID(rclsid, CLSID_FilterGraph) ? "DirectShow FilterGraph created" : "DirectShow CaptureGraphBuilder2 created");
        HookDirectShowObject(static_cast<IUnknown*>(*ppv));
    }
    return hr;
}

DWORD WINAPI HookInitThread(LPVOID lpParam) {
    const auto hModule = static_cast<HMODULE>(lpParam);
    g_dllDir = GetDllDir(hModule);
    g_logPath = g_dllDir + L"\\HookCamera.log";
    g_iniPath = g_dllDir + L"\\camera.ini";
    LogMsg("DLL init thread started");

    const MH_STATUS initStatus = MH_Initialize();
    if (initStatus != MH_OK) {
        char msg[96]{};
        std::snprintf(msg, sizeof(msg), "MH_Initialize failed (status=%d)", static_cast<int>(initStatus));
        LogMsg(msg);
        return 1;
    }
    g_mhInitialized.store(true);
    LogMsg("MH_Initialize succeeded");

    HMODULE hMainExe = GetModuleHandleW(nullptr);
    if (hMainExe) {
        void* pFrameSourceRead = GetProcAddress(hMainExe, "FrameSource_Read");
        if (pFrameSourceRead) {
            const MH_STATUS createStatus = MH_CreateHook(
                pFrameSourceRead, &HookedFrameSourceRead,
                reinterpret_cast<void**>(&g_origFrameSourceRead));
            if (createStatus == MH_OK && MH_EnableHook(pFrameSourceRead) == MH_OK) {
                LogMsg("Hook enabled on CameraTestTarget FrameSource_Read");
            } else {
                char msg[112]{};
                std::snprintf(msg, sizeof(msg), "FrameSource_Read hook failed (create=%d)", static_cast<int>(createStatus));
                LogMsg(msg);
            }
        } else {
            LogMsg("CameraTestTarget export not found in main module");
        }
    }

    HMODULE hMfReadWrite = LoadLibraryW(L"mfreadwrite.dll");
    if (hMfReadWrite) {
        void* pCreateReader = GetProcAddress(hMfReadWrite, "MFCreateSourceReaderFromMediaSource");
        if (pCreateReader) {
            const MH_STATUS cSt = MH_CreateHook(
                pCreateReader, &HookedCreateSourceReaderFromMediaSource,
                reinterpret_cast<void**>(&g_origCreateSourceReader));
            if (cSt == MH_OK && MH_EnableHook(pCreateReader) == MH_OK) {
                LogMsg("Hook enabled on MFCreateSourceReaderFromMediaSource");
            } else {
                char msg[112]{};
                std::snprintf(msg, sizeof(msg), "MFCreateSourceReaderFromMediaSource hook failed (status=%d)", static_cast<int>(cSt));
                LogMsg(msg);
            }
        } else {
            LogMsg("MFCreateSourceReaderFromMediaSource export not found");
        }

        void* pCreateFromUrl = GetProcAddress(hMfReadWrite, "MFCreateSourceReaderFromURL");
        if (pCreateFromUrl) {
            const MH_STATUS st = MH_CreateHook(pCreateFromUrl, &HookedCreateSourceReaderFromUrl,
                                                reinterpret_cast<void**>(&g_origCreateSourceReaderFromUrl));
            if (st == MH_OK && MH_EnableHook(pCreateFromUrl) == MH_OK) LogMsg("Hook enabled on MFCreateSourceReaderFromURL");
            else { char msg[120]{}; std::snprintf(msg, sizeof(msg), "MFCreateSourceReaderFromURL hook failed (status=%d)", static_cast<int>(st)); LogMsg(msg); }
        } else LogMsg("MFCreateSourceReaderFromURL export not found");

        void* pCreateFromByteStream = GetProcAddress(hMfReadWrite, "MFCreateSourceReaderFromByteStream");
        if (pCreateFromByteStream) {
            const MH_STATUS st = MH_CreateHook(pCreateFromByteStream, &HookedCreateSourceReaderFromByteStream,
                                                reinterpret_cast<void**>(&g_origCreateSourceReaderFromByteStream));
            if (st == MH_OK && MH_EnableHook(pCreateFromByteStream) == MH_OK) LogMsg("Hook enabled on MFCreateSourceReaderFromByteStream");
            else { char msg[132]{}; std::snprintf(msg, sizeof(msg), "MFCreateSourceReaderFromByteStream hook failed (status=%d)", static_cast<int>(st)); LogMsg(msg); }
        } else LogMsg("MFCreateSourceReaderFromByteStream export not found");
    } else {
        LogMsg("LoadLibraryW(mfreadwrite.dll) returned null");
    }

    HMODULE hMfPlat = LoadLibraryW(L"mfplat.dll");
    if (hMfPlat) {
        void* pCreateDeviceSource = GetProcAddress(hMfPlat, "MFCreateDeviceSource");
        if (pCreateDeviceSource) {
            const MH_STATUS st = MH_CreateHook(pCreateDeviceSource, &HookedCreateDeviceSource,
                                                reinterpret_cast<void**>(&g_origCreateDeviceSource));
            if (st == MH_OK && MH_EnableHook(pCreateDeviceSource) == MH_OK) LogMsg("Hook enabled on MFCreateDeviceSource");
            else { char msg[112]{}; std::snprintf(msg, sizeof(msg), "MFCreateDeviceSource hook failed (status=%d)", static_cast<int>(st)); LogMsg(msg); }
        } else LogMsg("MFCreateDeviceSource export not found");
    } else LogMsg("LoadLibraryW(mfplat.dll) returned null");

    HMODULE hOle32 = GetModuleHandleW(L"ole32.dll");
    void* pCoCreateInstance = hOle32 ? GetProcAddress(hOle32, "CoCreateInstance") : nullptr;
    if (pCoCreateInstance) {
        const MH_STATUS st = MH_CreateHook(pCoCreateInstance, &HookedCoCreateInstance,
                                            reinterpret_cast<void**>(&g_origCoCreateInstance));
        if (st == MH_OK && MH_EnableHook(pCoCreateInstance) == MH_OK) LogMsg("Hook enabled on CoCreateInstance for DirectShow graph diagnostics");
        else { char msg[128]{}; std::snprintf(msg, sizeof(msg), "DirectShow CoCreateInstance hook failed (status=%d)", static_cast<int>(st)); LogMsg(msg); }
    } else LogMsg("CoCreateInstance export not found; DirectShow diagnostics unavailable");

    return 0;
}

} // namespace

BOOL WINAPI DllMain(HMODULE hinstDLL, DWORD fdwReason, LPVOID) {
    if (fdwReason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hinstDLL);
        HANDLE hThread = CreateThread(nullptr, 0, HookInitThread, hinstDLL, 0, nullptr);
        if (hThread) CloseHandle(hThread);
    }
    return TRUE;
}