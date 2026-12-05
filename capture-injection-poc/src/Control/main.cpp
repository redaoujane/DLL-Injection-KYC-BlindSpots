#include <windows.h>
#include <iostream>
#include <string>
#include <filesystem>

int wmain(int argc, wchar_t** argv) {
    if(argc<2) { std::wcerr << L"Usage: CalibrationControl.exe <full-path-to-camera.ini> [offset_x] [offset_y] [scale] [enabled]\n"; return 2; }
    std::filesystem::path p(argv[1]);
    if(!p.is_absolute()) { std::wcerr << L"Config path must be absolute.\n"; return 2; }
    auto put=[&](const wchar_t* key, const wchar_t* value) { if(!WritePrivateProfileStringW(L"calibration",key,value,p.c_str())) return false; return true; };
    const wchar_t* x=argc>2?argv[2]:L"0"; const wchar_t* y=argc>3?argv[3]:L"0";
    const wchar_t* scale=argc>4?argv[4]:L"1.0"; const wchar_t* enabled=argc>5?argv[5]:L"1";
    if(!put(L"offset_x",x)||!put(L"offset_y",y)||!put(L"scale",scale)||!put(L"enabled",enabled)) { std::wcerr << L"Could not update config file.\n"; return 1; }
    std::wcout << L"Updated live settings: x="<<x<<L" y="<<y<<L" scale="<<scale<<L" enabled="<<enabled<<L"\n";
}
