#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <commdlg.h>
#include <shellapi.h>
#include <objidl.h>
#include <gdiplus.h>
#include <algorithm>
#include <cstdint>
#include <string>
#include <cwchar>
#include <memory>

#pragma comment(lib, "gdiplus.lib")

namespace {
constexpr int ID_EDIT_X = 101;
constexpr int ID_EDIT_Y = 102;
constexpr int ID_EDIT_SCALE = 103;
constexpr int ID_EDIT_IMG = 104;
constexpr int ID_BTN_BROWSE = 105;
constexpr int ID_CHK_ENABLED = 106;
constexpr int ID_CHK_REPLACE = 107;
constexpr int ID_BTN_APPLY = 108;
constexpr int ID_BTN_RESET = 109;

inline HMENU ToMenuId(int id) {
    return reinterpret_cast<HMENU>(static_cast<intptr_t>(id));
}

ULONG_PTR g_gdiplusToken = 0;
std::wstring g_iniPath;
std::wstring g_baseDir;
HWND g_editX = nullptr, g_editY = nullptr, g_editScale = nullptr, g_editImg = nullptr;
HWND g_chkEnabled = nullptr, g_chkReplace = nullptr, g_status = nullptr;

std::wstring GetExeDirectory() {
    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::wstring s(exePath);
    const auto slash = s.find_last_of(L"\\/");
    return (slash == std::wstring::npos) ? L"." : s.substr(0, slash);
}

std::wstring DefaultIniPath() {
    return GetExeDirectory() + L"\\camera.ini";
}

int GetEncoderClsid(const WCHAR* format, CLSID* pClsid) {
    UINT num = 0, size = 0;
    Gdiplus::GetImageEncodersSize(&num, &size);
    if (size == 0 || num == 0) return -1;

    std::unique_ptr<BYTE[]> buf(new BYTE[size]);
    Gdiplus::ImageCodecInfo* pImageCodecInfo = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buf.get());
    Gdiplus::GetImageEncoders(num, size, pImageCodecInfo);

    for (UINT j = 0; j < num; ++j) {
        if (wcscmp(pImageCodecInfo[j].MimeType, format) == 0) {
            *pClsid = pImageCodecInfo[j].Clsid;
            return static_cast<int>(j);
        }
    }
    return -1;
}

bool PrepareSmartBmp24(const std::wstring& srcPath, int targetW, int targetH, std::wstring& outBmpPath, std::wstring& errMsg) {
    if (srcPath.empty()) {
        errMsg = L"No source image selected";
        return false;
    }
    if (targetW <= 0 || targetW > 7680 || targetH <= 0 || targetH > 4320) {
        errMsg = L"Invalid target dimensions";
        return false;
    }

    Gdiplus::Bitmap srcBmp(srcPath.c_str(), FALSE);
    if (srcBmp.GetLastStatus() != Gdiplus::Ok || srcBmp.GetWidth() == 0 || srcBmp.GetHeight() == 0) {
        errMsg = L"Failed to load source image (unsupported or unreadable file)";
        return false;
    }

    Gdiplus::Bitmap dstBmp(targetW, targetH, PixelFormat24bppRGB);
    if (dstBmp.GetLastStatus() != Gdiplus::Ok) {
        errMsg = L"Failed to allocate 24-bit target bitmap";
        return false;
    }

    Gdiplus::Graphics g(&dstBmp);
    g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    g.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);

    Gdiplus::SolidBrush blackBrush(Gdiplus::Color(255, 0, 0, 0));
    g.FillRectangle(&blackBrush, 0, 0, targetW, targetH);

    const double sw = static_cast<double>(srcBmp.GetWidth());
    const double sh = static_cast<double>(srcBmp.GetHeight());
    const double tw = static_cast<double>(targetW);
    const double th = static_cast<double>(targetH);

    const double scale = (std::min)(tw / sw, th / sh);
    const int drawW = (std::max)(1, static_cast<int>(sw * scale + 0.5));
    const int drawH = (std::max)(1, static_cast<int>(sh * scale + 0.5));
    const int drawX = (targetW - drawW) / 2;
    const int drawY = (targetH - drawH) / 2;

    g.DrawImage(&srcBmp, drawX, drawY, drawW, drawH);

    CLSID bmpClsid{};
    if (GetEncoderClsid(L"image/bmp", &bmpClsid) < 0) {
        errMsg = L"GDI+ BMP encoder unavailable";
        return false;
    }

    wchar_t outFile[MAX_PATH]{};
    _snwprintf_s(outFile, _countof(outFile), _TRUNCATE, L"%s\\smart_replace_%dx%d.bmp",
                 g_baseDir.c_str(), targetW, targetH);

    Gdiplus::Status st = dstBmp.Save(outFile, &bmpClsid, nullptr);
    if (st != Gdiplus::Ok) {
        errMsg = L"Failed saving prepared BMP file";
        return false;
    }

    outBmpPath = outFile;
    return true;
}

void LoadToUi(HWND hwnd) {
    const int x = GetPrivateProfileIntW(L"calibration", L"offset_x", 0, g_iniPath.c_str());
    const int y = GetPrivateProfileIntW(L"calibration", L"offset_y", 0, g_iniPath.c_str());
    const int enabled = GetPrivateProfileIntW(L"calibration", L"enabled", 1, g_iniPath.c_str());
    const int replace = GetPrivateProfileIntW(L"calibration", L"replace_enabled", 0, g_iniPath.c_str());

    wchar_t scaleBuf[64] = L"1.0";
    GetPrivateProfileStringW(L"calibration", L"scale", L"1.0", scaleBuf, _countof(scaleBuf), g_iniPath.c_str());

    wchar_t imgBuf[1024]{};
    GetPrivateProfileStringW(L"calibration", L"replace_image", L"", imgBuf, _countof(imgBuf), g_iniPath.c_str());

    SetDlgItemInt(hwnd, ID_EDIT_X, static_cast<UINT>(x), TRUE);
    SetDlgItemInt(hwnd, ID_EDIT_Y, static_cast<UINT>(y), TRUE);
    SetWindowTextW(g_editScale, scaleBuf);
    SetWindowTextW(g_editImg, imgBuf);
    Button_SetCheck(g_chkEnabled, enabled ? BST_CHECKED : BST_UNCHECKED);
    Button_SetCheck(g_chkReplace, replace ? BST_CHECKED : BST_UNCHECKED);
}

void ApplyFromUi(HWND hwnd) {
    BOOL okX = FALSE, okY = FALSE;
    const int x = static_cast<int>(GetDlgItemInt(hwnd, ID_EDIT_X, &okX, TRUE));
    const int y = static_cast<int>(GetDlgItemInt(hwnd, ID_EDIT_Y, &okY, TRUE));

    wchar_t scaleBuf[64]{};
    GetWindowTextW(g_editScale, scaleBuf, _countof(scaleBuf));
    double sc = _wtof(scaleBuf);
    if (!(sc >= 0.05 && sc <= 20.0)) sc = 1.0;
    wchar_t formattedScale[64]{};
    _snwprintf_s(formattedScale, _countof(formattedScale), _TRUNCATE, L"%.3f", sc);

    wchar_t imgBuf[1024]{};
    GetWindowTextW(g_editImg, imgBuf, _countof(imgBuf));

    const int enabled = (Button_GetCheck(g_chkEnabled) == BST_CHECKED) ? 1 : 0;
    const int replace = (Button_GetCheck(g_chkReplace) == BST_CHECKED) ? 1 : 0;

    std::wstring finalImagePath = imgBuf;
    std::wstring statusText = L"Applied settings immediately to camera.ini";

    if (replace && !finalImagePath.empty()) {
        int targetW = GetPrivateProfileIntW(L"calibration", L"target_w", 640, g_iniPath.c_str());
        int targetH = GetPrivateProfileIntW(L"calibration", L"target_h", 480, g_iniPath.c_str());
        if (targetW <= 0) targetW = 640;
        if (targetH <= 0) targetH = 480;

        std::wstring preparedPath;
        std::wstring err;
        if (PrepareSmartBmp24(finalImagePath, targetW, targetH, preparedPath, err)) {
            finalImagePath = preparedPath;
            SetWindowTextW(g_editImg, finalImagePath.c_str());
            statusText = L"Auto-converted to 24-bit BMP (" + std::to_wstring(targetW) + L"x" + std::to_wstring(targetH) + L") & applied";
        } else {
            statusText = L"Image warning: " + err + L" (saved raw path)";
        }
    }

    wchar_t xStr[32]{}, yStr[32]{}, enStr[8]{}, repStr[8]{};
    _snwprintf_s(xStr, _countof(xStr), _TRUNCATE, L"%d", okX ? x : 0);
    _snwprintf_s(yStr, _countof(yStr), _TRUNCATE, L"%d", okY ? y : 0);
    _snwprintf_s(enStr, _countof(enStr), _TRUNCATE, L"%d", enabled);
    _snwprintf_s(repStr, _countof(repStr), _TRUNCATE, L"%d", replace);

    WritePrivateProfileStringW(L"calibration", L"offset_x", xStr, g_iniPath.c_str());
    WritePrivateProfileStringW(L"calibration", L"offset_y", yStr, g_iniPath.c_str());
    WritePrivateProfileStringW(L"calibration", L"scale", formattedScale, g_iniPath.c_str());
    WritePrivateProfileStringW(L"calibration", L"enabled", enStr, g_iniPath.c_str());
    WritePrivateProfileStringW(L"calibration", L"replace_enabled", repStr, g_iniPath.c_str());
    WritePrivateProfileStringW(L"calibration", L"replace_image", finalImagePath.c_str(), g_iniPath.c_str());

    if (g_status) SetWindowTextW(g_status, statusText.c_str());
}

void BrowseImage(HWND hwnd) {
    wchar_t file[1024]{};
    GetWindowTextW(g_editImg, file, _countof(file));
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = L"All Images (*.png;*.jpg;*.jpeg;*.bmp;*.webp;*.gif)\0*.png;*.jpg;*.jpeg;*.bmp;*.webp;*.gif\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = _countof(file);
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (GetOpenFileNameW(&ofn)) {
        SetWindowTextW(g_editImg, file);
        if (g_status) SetWindowTextW(g_status, L"Image selected; click Apply Now to auto-convert & apply");
    }
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        CreateWindowW(L"STATIC", L"Offset X:", WS_CHILD | WS_VISIBLE, 16, 18, 80, 20, hwnd, nullptr, nullptr, nullptr);
        g_editX = CreateWindowW(L"EDIT", L"0", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, 100, 16, 90, 22, hwnd, ToMenuId(ID_EDIT_X), nullptr, nullptr);

        CreateWindowW(L"STATIC", L"Offset Y:", WS_CHILD | WS_VISIBLE, 210, 18, 80, 20, hwnd, nullptr, nullptr, nullptr);
        g_editY = CreateWindowW(L"EDIT", L"0", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, 294, 16, 90, 22, hwnd, ToMenuId(ID_EDIT_Y), nullptr, nullptr);

        CreateWindowW(L"STATIC", L"Scale:", WS_CHILD | WS_VISIBLE, 16, 52, 80, 20, hwnd, nullptr, nullptr, nullptr);
        g_editScale = CreateWindowW(L"EDIT", L"1.0", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, 100, 50, 90, 22, hwnd, ToMenuId(ID_EDIT_SCALE), nullptr, nullptr);

        g_chkEnabled = CreateWindowW(L"BUTTON", L"Calibration Enabled", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 210, 50, 180, 22, hwnd, ToMenuId(ID_CHK_ENABLED), nullptr, nullptr);
        g_chkReplace = CreateWindowW(L"BUTTON", L"Instant Replace (Smart BMP24)", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 16, 86, 250, 22, hwnd, ToMenuId(ID_CHK_REPLACE), nullptr, nullptr);

        CreateWindowW(L"STATIC", L"Image Path:", WS_CHILD | WS_VISIBLE, 16, 122, 84, 20, hwnd, nullptr, nullptr, nullptr);
        g_editImg = CreateWindowW(L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, 100, 120, 284, 22, hwnd, ToMenuId(ID_EDIT_IMG), nullptr, nullptr);
        CreateWindowW(L"BUTTON", L"Browse...", WS_CHILD | WS_VISIBLE, 392, 119, 80, 24, hwnd, ToMenuId(ID_BTN_BROWSE), nullptr, nullptr);

        CreateWindowW(L"BUTTON", L"Apply Now", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON, 100, 160, 110, 30, hwnd, ToMenuId(ID_BTN_APPLY), nullptr, nullptr);
        CreateWindowW(L"BUTTON", L"Reset", WS_CHILD | WS_VISIBLE, 222, 160, 90, 30, hwnd, ToMenuId(ID_BTN_RESET), nullptr, nullptr);

        g_status = CreateWindowW(L"STATIC", L"Ready (Auto-converts PNG/JPG/BMP to 24-bit BMP)", WS_CHILD | WS_VISIBLE, 16, 202, 464, 22, hwnd, nullptr, nullptr, nullptr);
        LoadToUi(hwnd);
        return 0;
    }
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case ID_BTN_APPLY:
            ApplyFromUi(hwnd);
            return 0;
        case ID_BTN_RESET:
            SetDlgItemInt(hwnd, ID_EDIT_X, 0, TRUE);
            SetDlgItemInt(hwnd, ID_EDIT_Y, 0, TRUE);
            SetWindowTextW(g_editScale, L"1.0");
            Button_SetCheck(g_chkReplace, BST_UNCHECKED);
            ApplyFromUi(hwnd);
            return 0;
        case ID_BTN_BROWSE:
            BrowseImage(hwnd);
            return 0;
        }
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}
}

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    Gdiplus::GdiplusStartupInput gdiplusStartupInput;
    ULONG_PTR token = 0;
    Gdiplus::GdiplusStartup(&token, &gdiplusStartupInput, nullptr);
    g_gdiplusToken = token;

    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    g_baseDir = GetExeDirectory();
    g_iniPath = (argc > 1 && argv && argv[1][0] != L'\0') ? std::wstring(argv[1]) : DefaultIniPath();
    if (argv) LocalFree(argv);

    const auto slash = g_iniPath.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        g_baseDir = g_iniPath.substr(0, slash);
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = L"CalibrationDashboardWnd";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Camera Calibration Dashboard",
                                WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                                CW_USEDEFAULT, CW_USEDEFAULT, 500, 270,
                                nullptr, nullptr, hInstance, nullptr);
    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_gdiplusToken) {
        Gdiplus::GdiplusShutdown(g_gdiplusToken);
    }
    return static_cast<int>(msg.wParam);
}
