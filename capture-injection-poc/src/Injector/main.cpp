#include <windows.h>
#include <iostream>
#include <string>

int wmain(int argc, wchar_t** argv) {
    if(argc!=3) { std::wcerr << L"Usage: Injector.exe <PID> <absolute-path-to-HookCamera.dll>\n"; return 2; }
    wchar_t* end=nullptr; const unsigned long pid=wcstoul(argv[1],&end,10);
    if(!pid || !end || *end) { std::wcerr << L"Invalid PID.\n"; return 2; }
    const std::wstring path=argv[2]; if(path.empty() || path.size()>=32767) { std::wcerr << L"Invalid DLL path.\n"; return 2; }
    HANDLE process=OpenProcess(PROCESS_CREATE_THREAD|PROCESS_QUERY_INFORMATION|PROCESS_VM_OPERATION|PROCESS_VM_WRITE|PROCESS_VM_READ,FALSE,pid);
    if(!process) { std::wcerr << L"OpenProcess failed: "<<GetLastError()<<L"\n"; return 1; }
    const size_t bytes=(path.size()+1)*sizeof(wchar_t);
    void* remote=VirtualAllocEx(process,nullptr,bytes,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE);
    if(!remote) { std::wcerr << L"VirtualAllocEx failed: "<<GetLastError()<<L"\n"; CloseHandle(process); return 1; }
    SIZE_T written=0;
    if(!WriteProcessMemory(process,remote,path.c_str(),bytes,&written)||written!=bytes) {
        std::wcerr<<L"WriteProcessMemory failed: "<<GetLastError()<<L"\n"; VirtualFreeEx(process,remote,0,MEM_RELEASE); CloseHandle(process); return 1;
    }
    HMODULE kernel=GetModuleHandleW(L"kernel32.dll"); auto load=reinterpret_cast<LPTHREAD_START_ROUTINE>(GetProcAddress(kernel,"LoadLibraryW"));
    if(!load) { std::wcerr<<L"GetProcAddress(LoadLibraryW) failed: "<<GetLastError()<<L"\n"; VirtualFreeEx(process,remote,0,MEM_RELEASE); CloseHandle(process); return 1; }
    HANDLE thread=CreateRemoteThread(process,nullptr,0,load,remote,0,nullptr);
    if(!thread) { std::wcerr<<L"CreateRemoteThread failed: "<<GetLastError()<<L"\n"; VirtualFreeEx(process,remote,0,MEM_RELEASE); CloseHandle(process); return 1; }
    const DWORD wait=WaitForSingleObject(thread,10000); DWORD result=0; GetExitCodeThread(thread,&result);
    if(wait!=WAIT_OBJECT_0 || result==0) std::wcerr<<L"LoadLibraryW did not report success (wait="<<wait<<L", code="<<result<<L"). Check architecture and path.\n";
    else std::wcout<<L"DLL loaded in PID "<<pid<<L". The hook setup runs asynchronously.\n";
    CloseHandle(thread); VirtualFreeEx(process,remote,0,MEM_RELEASE); CloseHandle(process);
    return (wait==WAIT_OBJECT_0 && result!=0)?0:1;
}
