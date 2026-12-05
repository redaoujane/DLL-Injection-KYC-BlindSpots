#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <wrl/client.h>
#include <iostream>
#include <vector>
#include <string>
#include <algorithm>
#include <cwctype>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <fstream>
#include <climits>

using Microsoft::WRL::ComPtr;
namespace {
constexpr DWORD kFirstVideoStream = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
constexpr DWORD kAllStreams = static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS);

std::atomic<bool> g_stop{false};
BOOL WINAPI OnConsole(DWORD type) { if(type==CTRL_C_EVENT || type==CTRL_BREAK_EVENT || type==CTRL_CLOSE_EVENT) { g_stop=true; return TRUE; } return FALSE; }
std::wstring Lower(std::wstring s) { std::transform(s.begin(),s.end(),s.begin(),[](wchar_t c){return static_cast<wchar_t>(towlower(c));}); return s; }
std::wstring GuidName(REFGUID g) {
    if(g==MFVideoFormat_RGB24) return L"RGB24";
    if(g==MFVideoFormat_YUY2) return L"YUY2";
    if(g==MFVideoFormat_NV12) return L"NV12";
    if(g==MFVideoFormat_MJPG) return L"MJPG";
    wchar_t b[64]{}; StringFromGUID2(g,b,64); return b;
}
HRESULT GetString(IMFAttributes* a, REFGUID key, std::wstring& out) {
    UINT32 n=0; HRESULT hr=a->GetStringLength(key,&n); if(FAILED(hr)) return hr;
    std::vector<wchar_t> b(static_cast<size_t>(n)+1); hr=a->GetString(key,b.data(),static_cast<UINT32>(b.size()),nullptr);
    if(SUCCEEDED(hr)) out=b.data(); return hr;
}
void Log(const std::wstring& s) {
    SYSTEMTIME t{}; GetLocalTime(&t);
    wchar_t line[4096]{};
    _snwprintf_s(line,_countof(line),_TRUNCATE,L"%04u-%02u-%02u %02u:%02u:%02u %s",t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,s.c_str());
    std::wcout<<line<<L"\n";
    FILE* f=nullptr; _wfopen_s(&f,L"CameraCapture.log",L"a, ccs=UTF-8");
    if(f) { fwprintf(f,L"%s\n",line); fclose(f); }
}

struct Device { ComPtr<IMFActivate> activate; std::wstring name, link; };
HRESULT Enumerate(std::vector<Device>& out) {
    ComPtr<IMFAttributes> attrs; HRESULT hr=MFCreateAttributes(&attrs,1); if(FAILED(hr)) return hr;
    hr=attrs->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID); if(FAILED(hr)) return hr;
    IMFActivate** raw=nullptr; UINT32 count=0; hr=MFEnumDeviceSources(attrs.Get(),&raw,&count); if(FAILED(hr)) return hr;
    for(UINT32 i=0;i<count;++i) {
        Device d; d.activate=raw[i]; GetString(raw[i],MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME,d.name);
        GetString(raw[i],MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK,d.link);
        Log(L"Camera["+std::to_wstring(i)+L"] Friendly Name: "+(d.name.empty()?L"(unknown)":d.name));
        if(!d.link.empty()) Log(L"  Symbolic link: "+d.link);
        out.push_back(std::move(d));
        raw[i]->Release();
    }
    CoTaskMemFree(raw); return S_OK;
}
void ListModes(IMFActivate* activate) {
    ComPtr<IMFMediaSource> source; if(FAILED(activate->ActivateObject(IID_PPV_ARGS(&source)))) return;
    ComPtr<IMFSourceReader> reader; if(FAILED(MFCreateSourceReaderFromMediaSource(source.Get(),nullptr,&reader))) { source->Shutdown(); return; }
    for(DWORD i=0;;++i) {
        ComPtr<IMFMediaType> type; HRESULT hr=reader->GetNativeMediaType(kFirstVideoStream,i,&type);
        if(hr==MF_E_NO_MORE_TYPES) break; if(FAILED(hr)) break;
        GUID sub{}; UINT32 w=0,h=0; type->GetGUID(MF_MT_SUBTYPE,&sub); MFGetAttributeSize(type.Get(),MF_MT_FRAME_SIZE,&w,&h);
        Log(L"  Native mode: "+GuidName(sub)+L" "+std::to_wstring(w)+L"x"+std::to_wstring(h));
    }
    reader->Flush(kAllStreams); source->Shutdown(); activate->ShutdownObject();
}
struct Settings { int x=0,y=0; float scale=1.f; bool enabled=true, replace=false; std::wstring imagePath; };
int MapCoord(int dest,int offset,int extent,float scale) {
    const double source=(static_cast<double>(dest)-offset-(extent-static_cast<double>(extent)*scale)/2.0)/scale;
    if(source<0.0 || source>=extent) return -1;
    return static_cast<int>(source);
}
Settings ReadSettings(const wchar_t* path) {
    Settings s; s.x=GetPrivateProfileIntW(L"calibration",L"offset_x",0,path); s.y=GetPrivateProfileIntW(L"calibration",L"offset_y",0,path);
    s.enabled=GetPrivateProfileIntW(L"calibration",L"enabled",1,path)!=0;
    s.replace=GetPrivateProfileIntW(L"calibration",L"replace_enabled",0,path)!=0;
    wchar_t image[1024]{}; GetPrivateProfileStringW(L"calibration",L"replace_image",L"",image,_countof(image),path); s.imagePath=image;
    wchar_t b[64]=L"1.0"; GetPrivateProfileStringW(L"calibration",L"scale",L"1.0",b,64,path); s.scale=static_cast<float>(_wtof(b));
    if(!(s.scale>=0.05f && s.scale<=20.f)) s.scale=1.f; return s;
}
bool LoadBmp24(const std::wstring& path,int w,int h,std::vector<std::uint8_t>& rgb) {
    if(path.empty()) return false;
    const unsigned long long rgbBytes=static_cast<unsigned long long>(w)*static_cast<unsigned long long>(h)*3ull;
    if(w<=0||h<=0||rgbBytes>512ull*1024*1024) return false;
    std::ifstream f(path,std::ios::binary); if(!f) return false;
    BITMAPFILEHEADER fh{}; BITMAPINFOHEADER ih{};
    f.read(reinterpret_cast<char*>(&fh),sizeof(fh)); f.read(reinterpret_cast<char*>(&ih),sizeof(ih));
    if(!f||fh.bfType!=0x4D42||ih.biSize<sizeof(BITMAPINFOHEADER)||ih.biWidth!=w||ih.biHeight==LONG_MIN||std::abs(ih.biHeight)!=h||ih.biPlanes!=1||ih.biBitCount!=24||ih.biCompression!=BI_RGB) return false;
    const int diskStride=(w*3+3)&~3;
    std::vector<std::uint8_t> row(static_cast<size_t>(diskStride)); rgb.resize(static_cast<size_t>(w)*h*3);
    for(int y=0;y<h;++y) {
        const int diskY=ih.biHeight>0?h-1-y:y; f.seekg(static_cast<std::streamoff>(fh.bfOffBits)+static_cast<std::streamoff>(diskY)*diskStride,std::ios::beg);
        f.read(reinterpret_cast<char*>(row.data()),diskStride); if(!f) { rgb.clear(); return false; }
        std::copy_n(row.data(),static_cast<size_t>(w)*3,rgb.data()+static_cast<size_t>(y)*w*3);
    }
    return true;
}
bool SaveBmp24Preview(const std::wstring& path,const std::uint8_t* pixels,int w,int h,int stride) {
    if(path.empty()||!pixels||w<=0||h<=0||stride<w*3) return false;
    const int diskStride=(w*3+3)&~3;
    const unsigned long long imageBytes=static_cast<unsigned long long>(diskStride)*h;
    if(imageBytes>512ull*1024*1024) return false;
    BITMAPFILEHEADER fh{}; BITMAPINFOHEADER ih{};
    fh.bfType=0x4D42; fh.bfOffBits=sizeof(fh)+sizeof(ih);
    fh.bfSize=static_cast<DWORD>(fh.bfOffBits+imageBytes);
    ih.biSize=sizeof(ih); ih.biWidth=w; ih.biHeight=-h; ih.biPlanes=1; ih.biBitCount=24; ih.biCompression=BI_RGB; ih.biSizeImage=static_cast<DWORD>(imageBytes);
    const std::wstring temporary=path+L".tmp";
    std::ofstream f(temporary,std::ios::binary|std::ios::trunc); if(!f) return false;
    f.write(reinterpret_cast<const char*>(&fh),sizeof(fh)); f.write(reinterpret_cast<const char*>(&ih),sizeof(ih));
    std::vector<std::uint8_t> row(static_cast<size_t>(diskStride),0);
    for(int y=0;y<h;++y) { std::memcpy(row.data(),pixels+static_cast<size_t>(y)*stride,static_cast<size_t>(w)*3); f.write(reinterpret_cast<const char*>(row.data()),diskStride); }
    f.close();
    return f.good() && MoveFileExW(temporary.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=FALSE;
}
void ConvertYuy2ToBgr24(const std::uint8_t* yuy2,int w,int h,int stride,std::vector<std::uint8_t>& bgr) {
    bgr.resize(static_cast<size_t>(w)*h*3);
    auto clamp=[](int value)->std::uint8_t { return static_cast<std::uint8_t>((std::max)(0,(std::min)(255,value))); };
    for(int y=0;y<h;++y) for(int x=0;x<w;x+=2) {
        const auto* src=yuy2+static_cast<size_t>(y)*stride+static_cast<size_t>(x)*2;
        const int u=static_cast<int>(src[1])-128, v=static_cast<int>(src[3])-128;
        for(int pair=0;pair<2;++pair) {
            const int c=(std::max)(0,static_cast<int>(src[pair*2])-16), r=(298*c+409*v+128)>>8, g=(298*c-100*u-208*v+128)>>8, b=(298*c+516*u+128)>>8;
            auto* dst=bgr.data()+(static_cast<size_t>(y)*w+x+pair)*3; dst[0]=clamp(b); dst[1]=clamp(g); dst[2]=clamp(r);
        }
    }
}
void ConvertRgb24ToYuy2(const std::vector<std::uint8_t>& rgb,int w,int h,int stride,std::vector<std::uint8_t>& yuy2Out) {
    yuy2Out.resize(static_cast<size_t>(stride)*h);
    auto clampByte=[](double val)->std::uint8_t {
        if(val<0.0) return 0; if(val>255.0) return 255; return static_cast<std::uint8_t>(val+0.5);
    };
    for(int y=0;y<h;++y) {
        for(int x=0;x<w;x+=2) {
            const size_t idx0=(static_cast<size_t>(y)*w+x)*3;
            const size_t idx1=(static_cast<size_t>(y)*w+(x+1))*3;
            const double b0=rgb[idx0],g0=rgb[idx0+1],r0=rgb[idx0+2];
            const double b1=rgb[idx1],g1=rgb[idx1+1],r1=rgb[idx1+2];
            const double y0=0.257*r0+0.504*g0+0.098*b0+16.0;
            const double y1=0.257*r1+0.504*g1+0.098*b1+16.0;
            const double rAvg=0.5*(r0+r1),gAvg=0.5*(g0+g1),bAvg=0.5*(b0+b1);
            const double u=-0.148*rAvg-0.291*gAvg+0.439*bAvg+128.0;
            const double v=0.439*rAvg-0.368*gAvg-0.071*bAvg+128.0;
            auto* dst=yuy2Out.data()+static_cast<size_t>(y)*stride+static_cast<size_t>(x)*2;
            dst[0]=clampByte(y0); dst[1]=clampByte(u); dst[2]=clampByte(y1); dst[3]=clampByte(v);
        }
    }
}
void Transform(std::uint8_t* p,int w,int h,int stride,size_t bytes,REFGUID fmt,const Settings& s,const std::vector<std::uint8_t>* replacement) {
    if(!p||w<=0||h<=0||w>16384||h>16384||stride<=0||bytes>512ull*1024*1024) return;
    int bpp=fmt==MFVideoFormat_RGB24?3:fmt==MFVideoFormat_YUY2?2:0;
    if(fmt==MFVideoFormat_RGB24 || fmt==MFVideoFormat_YUY2) {
        if(fmt==MFVideoFormat_YUY2 && (w&1)) return;
        const size_t rowNeed=static_cast<size_t>(w)*bpp, required=static_cast<size_t>(stride)*h;
        if(stride<static_cast<int>(rowNeed)||bytes<required) return;
        std::vector<std::uint8_t> out(required,0);
        if(fmt==MFVideoFormat_YUY2) for(int y=0;y<h;++y) for(int x=0;x<w;x+=2) {
            auto* q=out.data()+static_cast<size_t>(y)*stride+static_cast<size_t>(x)*2;
            q[0]=16; q[1]=128; q[2]=16; q[3]=128;
        }
        std::vector<std::uint8_t> convertedYuy2;
        const bool hasBmp=replacement&&replacement->size()==static_cast<size_t>(w)*h*3;
        const auto* input=p;
        size_t srcStride=static_cast<size_t>(stride), srcBpp=static_cast<size_t>(bpp);
        if(hasBmp) {
            if(fmt==MFVideoFormat_RGB24) { input=replacement->data(); srcStride=static_cast<size_t>(w)*3; srcBpp=3; }
            else if(fmt==MFVideoFormat_YUY2) { ConvertRgb24ToYuy2(*replacement,w,h,stride,convertedYuy2); input=convertedYuy2.data(); srcStride=static_cast<size_t>(stride); srcBpp=2; }
        }
        for(int y=0;y<h;++y) for(int x=0;x<w; x += fmt==MFVideoFormat_YUY2?2:1) {
            int sx=MapCoord(x,s.x,w,s.scale), sy=MapCoord(y,s.y,h,s.scale);
            if(fmt==MFVideoFormat_YUY2) sx &= ~1;
            if(sx<0||sy<0||sx>=w||sy>=h) continue;
            const size_t n=fmt==MFVideoFormat_YUY2?4:3;
            std::copy_n(input+static_cast<size_t>(sy)*srcStride+static_cast<size_t>(sx)*srcBpp,n,out.data()+static_cast<size_t>(y)*stride+static_cast<size_t>(x)*bpp);
        }
        memcpy(p,out.data(),required); return;
    }
    if(fmt==MFVideoFormat_NV12) {
        if((w&1)||(h&1)||stride<w) return;
        const size_t yBytes=static_cast<size_t>(stride)*h, uvBytes=static_cast<size_t>(stride)*(h/2), required=yBytes+uvBytes;
        if(bytes<required) return;
        std::vector<std::uint8_t> out(required);
        std::fill(out.begin(),out.begin()+yBytes,std::uint8_t{16});
        std::fill(out.begin()+yBytes,out.end(),std::uint8_t{128});
        const auto* uv=p+yBytes; auto* ouv=out.data()+yBytes;
        for(int y=0;y<h;++y) for(int x=0;x<w;++x) {
            int sx=MapCoord(x,s.x,w,s.scale), sy=MapCoord(y,s.y,h,s.scale);
            if(sx>=0&&sy>=0&&sx<w&&sy<h) out[static_cast<size_t>(y)*stride+x]=p[static_cast<size_t>(sy)*stride+sx];
        }
        for(int y=0;y<h;y+=2) for(int x=0;x<w;x+=2) {
            int sx=MapCoord(x,s.x,w,s.scale), sy=MapCoord(y,s.y,h,s.scale); if(sx>=0) sx&=~1; if(sy>=0) sy&=~1;
            if(sx>=0&&sy>=0&&sx<w&&sy<h) { const size_t si=static_cast<size_t>(sy/2)*stride+sx, di=static_cast<size_t>(y/2)*stride+x; ouv[di]=uv[si]; ouv[di+1]=uv[si+1]; }
        }
        memcpy(p,out.data(),required);
    }
}
HRESULT Capture(Device& device,const wchar_t* format,const wchar_t* ini,const wchar_t* previewPath) {
    ComPtr<IMFMediaSource> source; HRESULT hr=device.activate->ActivateObject(IID_PPV_ARGS(&source)); if(FAILED(hr)) return hr;
    ComPtr<IMFSourceReader> reader; hr=MFCreateSourceReaderFromMediaSource(source.Get(),nullptr,&reader); if(FAILED(hr)) { source->Shutdown(); return hr; }
    hr=reader->SetStreamSelection(kAllStreams,FALSE);
    if(SUCCEEDED(hr)) hr=reader->SetStreamSelection(kFirstVideoStream,TRUE);
    if(FAILED(hr)) { reader.Reset(); source->Shutdown(); return hr; }
    GUID subtype=MFVideoFormat_RGB24;
    if(_wcsicmp(format,L"YUY2")==0) subtype=MFVideoFormat_YUY2;
    else if(_wcsicmp(format,L"NV12")==0) subtype=MFVideoFormat_NV12;
    else if(_wcsicmp(format,L"RGB24")!=0) { source->Shutdown(); return E_INVALIDARG; }
    ComPtr<IMFMediaType> requested; hr=MFCreateMediaType(&requested);
    if(SUCCEEDED(hr)) hr=requested->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Video);
    if(SUCCEEDED(hr)) hr=requested->SetGUID(MF_MT_SUBTYPE,subtype);
    if(SUCCEEDED(hr)) hr=reader->SetCurrentMediaType(kFirstVideoStream,nullptr,requested.Get());
    if(FAILED(hr)) { Log(L"Could not negotiate "+GuidName(subtype)+L" output format; HRESULT="+std::to_wstring(static_cast<unsigned long>(hr))); reader.Reset(); source->Shutdown(); return hr; }
    ComPtr<IMFMediaType> actual; hr=reader->GetCurrentMediaType(kFirstVideoStream,&actual);
    GUID actualSub{}; UINT32 w=0,h=0; LONG stride=0;
    if(SUCCEEDED(hr)) hr=actual->GetGUID(MF_MT_SUBTYPE,&actualSub);
    if(SUCCEEDED(hr)) hr=MFGetAttributeSize(actual.Get(),MF_MT_FRAME_SIZE,&w,&h);
    UINT32 rawStride=0; if(SUCCEEDED(hr)&&SUCCEEDED(actual->GetUINT32(MF_MT_DEFAULT_STRIDE,&rawStride))) stride=static_cast<LONG>(rawStride);
    if(SUCCEEDED(hr)&&stride==0) hr=MFGetStrideForBitmapInfoHeader(actualSub.Data1,w,&stride);
    if(FAILED(hr)||stride<=0) { Log(L"Invalid output media type/stride"); reader.Reset(); source->Shutdown(); return FAILED(hr)?hr:E_FAIL; }
    Log(L"Capturing "+device.name+L" as "+GuidName(actualSub)+L" "+std::to_wstring(w)+L"x"+std::to_wstring(h)+L", stride="+std::to_wstring(stride));
    unsigned long long frames=0;
    while(!g_stop) {
        DWORD stream=0, flags=0; LONGLONG ts=0; ComPtr<IMFSample> sample;
        hr=reader->ReadSample(kFirstVideoStream,0,&stream,&flags,&ts,&sample);
        if(FAILED(hr)) { Log(L"ReadSample failed: HRESULT="+std::to_wstring(static_cast<unsigned long>(hr))); break; }
        if(flags&MF_SOURCE_READERF_ENDOFSTREAM) break;
        if(!sample) continue;
        ComPtr<IMFMediaBuffer> buffer; hr=sample->ConvertToContiguousBuffer(&buffer); if(FAILED(hr)) continue;
        BYTE* data=nullptr; DWORD maxLen=0,curLen=0; hr=buffer->Lock(&data,&maxLen,&curLen);
        if(SUCCEEDED(hr)) {
            auto s=ReadSettings(ini);
            static std::wstring cachedPath; static std::vector<std::uint8_t> cachedBmp; static bool cacheAttempted=false,previousReplace=false;
            if(s.imagePath!=cachedPath || !cacheAttempted || (s.replace&&!previousReplace)) {
                cachedPath=s.imagePath; cachedBmp.clear(); cacheAttempted=true;
                if(s.replace && (actualSub==MFVideoFormat_RGB24 || actualSub==MFVideoFormat_YUY2)) {
                    if(LoadBmp24(cachedPath,static_cast<int>(w),static_cast<int>(h),cachedBmp)) Log(L"Instant Replace image loaded: "+cachedPath);
                    else if(!cachedPath.empty()) Log(L"Replacement BMP rejected; use an uncompressed 24-bit BMP matching the active frame dimensions");
                }
            }
            previousReplace=s.replace;
            if(actualSub==MFVideoFormat_YUY2) s.x &= ~1;
            if(actualSub==MFVideoFormat_NV12) { s.x &= ~1; s.y &= ~1; }
            const auto* bmp=(s.replace&&(actualSub==MFVideoFormat_RGB24||actualSub==MFVideoFormat_YUY2)&&!cachedBmp.empty())?&cachedBmp:nullptr;
            if(s.enabled||bmp) {
                auto applied=s;
                if(!s.enabled) { applied.x=0; applied.y=0; applied.scale=1.f; }
                Transform(data,static_cast<int>(w),static_cast<int>(h),stride,curLen,actualSub,applied,bmp);
            }
            if(previewPath && *previewPath && frames%3==0) {
                if(actualSub==MFVideoFormat_RGB24) SaveBmp24Preview(previewPath,data,static_cast<int>(w),static_cast<int>(h),stride);
                else if(actualSub==MFVideoFormat_YUY2) {
                    std::vector<std::uint8_t> previewBgr;
                    ConvertYuy2ToBgr24(data,static_cast<int>(w),static_cast<int>(h),stride,previewBgr);
                    SaveBmp24Preview(previewPath,previewBgr.data(),static_cast<int>(w),static_cast<int>(h),static_cast<int>(w)*3);
                }
            }
            buffer->Unlock(); ++frames;
            if(frames%120==0) Log(L"Processed frames: "+std::to_wstring(frames)+L", bytes="+std::to_wstring(curLen));
        }
    }
    reader->Flush(kAllStreams); reader.Reset(); source->Shutdown(); Log(L"Capture ended; frames processed="+std::to_wstring(frames)); return S_OK;
}
}

int wmain(int argc,wchar_t** argv) {
    const wchar_t* selector=argc>1?argv[1]:L"Logitech";
    const wchar_t* fmt=argc>2?argv[2]:L"RGB24";
    const wchar_t* ini=argc>3?argv[3]:L"camera.ini";
    const wchar_t* preview=argc>4?argv[4]:L"";
    if(FAILED(CoInitializeEx(nullptr,COINIT_MULTITHREADED))) { std::wcerr<<L"COM initialization failed.\n"; return 1; }
    HRESULT hr=MFStartup(MF_VERSION); if(FAILED(hr)) { std::wcerr<<L"MFStartup failed: 0x"<<std::hex<<hr<<L"\n"; CoUninitialize(); return 1; }
    SetConsoleCtrlHandler(OnConsole,TRUE);
    std::vector<Device> devices; hr=Enumerate(devices);
    if(FAILED(hr)||devices.empty()) { Log(L"No video capture devices found"); MFShutdown(); CoUninitialize(); return 1; }
    for(auto& d:devices) ListModes(d.activate.Get());
    Device* chosen=nullptr;
    wchar_t* end=nullptr; const unsigned long idx=wcstoul(selector,&end,10);
    if(end&&*end==0&&end!=selector) { if(idx<devices.size()) chosen=&devices[idx]; }
    else for(auto& d:devices) if(Lower(d.name).find(Lower(selector))!=std::wstring::npos) { chosen=&d; break; }
    if(!chosen) { Log(L"Requested camera was not found; pass a friendly-name substring or index"); MFShutdown(); CoUninitialize(); return 2; }
    Log(L"Selected camera: "+chosen->name+L"; settings file: "+ini);
    hr=Capture(*chosen,fmt,ini,preview);
    for(auto& d:devices) if(d.activate) d.activate->ShutdownObject();
    MFShutdown(); CoUninitialize(); return FAILED(hr)?1:0;
}
