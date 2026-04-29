#include <windows.h>
#include <string.h>

#include "common.h"

using Enum_Display_Monitors_Proc = BOOL (WINAPI*)(HDC, LPCRECT, MONITORENUMPROC, LPARAM);
using Get_Monitor_Info_A_Proc = BOOL (WINAPI*)(HMONITOR, LPMONITORINFO);
using Get_System_Metrics_Proc = int (WINAPI*)(int);
using Monitor_From_Point_Proc = HMONITOR (WINAPI*)(POINT, DWORD);
using Monitor_From_Window_Proc = HMONITOR (WINAPI*)(HWND, DWORD);

static HMODULE sRealDxgi;
static Enum_Display_Monitors_Proc sEnumDisplayMonitors;
static Get_Monitor_Info_A_Proc sGetMonitorInfoA;
static Get_System_Metrics_Proc sGetSystemMetrics;
static Monitor_From_Point_Proc sMonitorFromPoint;
static Monitor_From_Window_Proc sMonitorFromWindow;

static void Load_User32_Imports()
{
    HMODULE user32 = GetModuleHandleA("user32.dll");
    if (!user32) {
        return;
    }

    if (!sEnumDisplayMonitors) {
        sEnumDisplayMonitors = reinterpret_cast<Enum_Display_Monitors_Proc>(GetProcAddress(user32, "EnumDisplayMonitors"));
    }

    if (!sGetMonitorInfoA) {
        sGetMonitorInfoA = reinterpret_cast<Get_Monitor_Info_A_Proc>(GetProcAddress(user32, "GetMonitorInfoA"));
    }

    if (!sGetSystemMetrics) {
        sGetSystemMetrics = reinterpret_cast<Get_System_Metrics_Proc>(GetProcAddress(user32, "GetSystemMetrics"));
    }

    if (!sMonitorFromPoint) {
        sMonitorFromPoint = reinterpret_cast<Monitor_From_Point_Proc>(GetProcAddress(user32, "MonitorFromPoint"));
    }

    if (!sMonitorFromWindow) {
        sMonitorFromWindow = reinterpret_cast<Monitor_From_Window_Proc>(GetProcAddress(user32, "MonitorFromWindow"));
    }
}

static HMONITOR Get_Primary_Monitor()
{
    Load_User32_Imports();

    if (!sMonitorFromPoint) {
        return nullptr;
    }

    POINT point = {};
    return sMonitorFromPoint(point, MONITOR_DEFAULTTOPRIMARY);
}

static BOOL Get_Primary_Monitor_Info(LPMONITORINFO info)
{
    if (!info) {
        return FALSE;
    }

    Load_User32_Imports();

    HMONITOR monitor = Get_Primary_Monitor();
    if (!monitor || !sGetMonitorInfoA) {
        return FALSE;
    }

    return sGetMonitorInfoA(monitor, info);
}

static BOOL WINAPI Hook_EnumDisplayMonitors(HDC device_context, LPCRECT clip_rect, MONITORENUMPROC callback, LPARAM data)
{
    if (!callback) {
        return FALSE;
    }

    MONITORINFO info = {};
    info.cbSize = sizeof(info);
    if (!Get_Primary_Monitor_Info(&info)) {
        return FALSE;
    }

    RECT monitor_rect = info.rcMonitor;
    if (clip_rect) {
        RECT clipped_rect = {};
        if (!IntersectRect(&clipped_rect, &monitor_rect, clip_rect)) {
            return TRUE;
        }

        monitor_rect = clipped_rect;
    }

    return callback(Get_Primary_Monitor(), device_context, &monitor_rect, data);
}

static BOOL WINAPI Hook_GetMonitorInfoA(HMONITOR monitor, LPMONITORINFO info)
{
    HMONITOR primary_monitor = Get_Primary_Monitor();
    if (!primary_monitor || monitor == primary_monitor) {
        Load_User32_Imports();
        if (!sGetMonitorInfoA) {
            return FALSE;
        }

        return sGetMonitorInfoA(monitor, info);
    }

    return Get_Primary_Monitor_Info(info);
}

static HMONITOR WINAPI Hook_MonitorFromWindow(HWND window, DWORD flags)
{
    (void)window;
    (void)flags;

    HMONITOR primary_monitor = Get_Primary_Monitor();
    if (primary_monitor) {
        return primary_monitor;
    }

    Load_User32_Imports();
    if (!sMonitorFromWindow) {
        return nullptr;
    }

    return sMonitorFromWindow(window, flags);
}

static int WINAPI Hook_GetSystemMetrics(int index)
{
    MONITORINFO info = {};
    info.cbSize = sizeof(info);

    switch (index) {
        case SM_CMONITORS:
            return 1;

        case SM_XVIRTUALSCREEN:
            if (Get_Primary_Monitor_Info(&info)) {
                return info.rcMonitor.left;
            }
            break;

        case SM_YVIRTUALSCREEN:
            if (Get_Primary_Monitor_Info(&info)) {
                return info.rcMonitor.top;
            }
            break;

        case SM_CXVIRTUALSCREEN:
            if (Get_Primary_Monitor_Info(&info)) {
                return info.rcMonitor.right - info.rcMonitor.left;
            }
            break;

        case SM_CYVIRTUALSCREEN:
            if (Get_Primary_Monitor_Info(&info)) {
                return info.rcMonitor.bottom - info.rcMonitor.top;
            }
            break;

        default:
            break;
    }

    Load_User32_Imports();
    if (!sGetSystemMetrics) {
        return 0;
    }

    return sGetSystemMetrics(index);
}

struct Import_Patch {
    const char* dllName;
    const char* functionName;
    void* replacement;
    void** original;
};

static s32 Patch_Import(const Import_Patch* patch)
{
    HMODULE module_handle = GetModuleHandleW(nullptr);
    if (!module_handle) {
        return -1;
    }

    u8* image_base = reinterpret_cast<u8*>(module_handle);
    IMAGE_DOS_HEADER* dos_header = reinterpret_cast<IMAGE_DOS_HEADER*>(image_base);
    if (dos_header->e_magic != IMAGE_DOS_SIGNATURE) {
        return -1;
    }

    IMAGE_NT_HEADERS* nt_headers = reinterpret_cast<IMAGE_NT_HEADERS*>(image_base + dos_header->e_lfanew);
    if (nt_headers->Signature != IMAGE_NT_SIGNATURE) {
        return -1;
    }

    IMAGE_DATA_DIRECTORY import_directory = nt_headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!import_directory.VirtualAddress) {
        return 0;
    }

    IMAGE_IMPORT_DESCRIPTOR* descriptor = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(image_base + import_directory.VirtualAddress);
    for (; descriptor->Name; descriptor++) {
        const char* dll_name = reinterpret_cast<const char*>(image_base + descriptor->Name);
        if (_stricmp(dll_name, patch->dllName) != 0 || !descriptor->OriginalFirstThunk) {
            continue;
        }

        IMAGE_THUNK_DATA* name_thunk = reinterpret_cast<IMAGE_THUNK_DATA*>(image_base + descriptor->OriginalFirstThunk);
        IMAGE_THUNK_DATA* import_thunk = reinterpret_cast<IMAGE_THUNK_DATA*>(image_base + descriptor->FirstThunk);

        for (; name_thunk->u1.AddressOfData; name_thunk++, import_thunk++) {
            if (IMAGE_SNAP_BY_ORDINAL(name_thunk->u1.Ordinal)) {
                continue;
            }

            IMAGE_IMPORT_BY_NAME* import_name = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(image_base + name_thunk->u1.AddressOfData);
            if (strcmp(reinterpret_cast<const char*>(import_name->Name), patch->functionName) != 0) {
                continue;
            }

            if (patch->original && !*patch->original) {
                *patch->original = reinterpret_cast<void*>(import_thunk->u1.Function);
            }

            DWORD old_protect = 0;
            if (!VirtualProtect(&import_thunk->u1.Function, sizeof(import_thunk->u1.Function), PAGE_READWRITE, &old_protect)) {
                return -1;
            }

            import_thunk->u1.Function = reinterpret_cast<ULONG_PTR>(patch->replacement);

            DWORD unused_protect = 0;
            VirtualProtect(&import_thunk->u1.Function, sizeof(import_thunk->u1.Function), old_protect, &unused_protect);
            FlushInstructionCache(GetCurrentProcess(), &import_thunk->u1.Function, sizeof(import_thunk->u1.Function));
            return 1;
        }
    }

    return 0;
}

static void Patch_Monitor_Imports()
{
    Load_User32_Imports();

    Import_Patch patches[] = {
        { "USER32.dll", "EnumDisplayMonitors", reinterpret_cast<void*>(Hook_EnumDisplayMonitors), reinterpret_cast<void**>(&sEnumDisplayMonitors) },
        { "USER32.dll", "GetMonitorInfoA", reinterpret_cast<void*>(Hook_GetMonitorInfoA), reinterpret_cast<void**>(&sGetMonitorInfoA) },
        { "USER32.dll", "MonitorFromWindow", reinterpret_cast<void*>(Hook_MonitorFromWindow), reinterpret_cast<void**>(&sMonitorFromWindow) },
        { "USER32.dll", "GetSystemMetrics", reinterpret_cast<void*>(Hook_GetSystemMetrics), reinterpret_cast<void**>(&sGetSystemMetrics) },
    };

    for (u32 patch_index = 0; patch_index < sizeof(patches) / sizeof(patches[0]); patch_index++) {
        Patch_Import(&patches[patch_index]);
    }
}

static HMODULE Load_Real_Dxgi()
{
    if (sRealDxgi) {
        return sRealDxgi;
    }

    wchar_t path[MAX_PATH];
    UINT size = GetSystemDirectoryW(path, MAX_PATH);
    if (size == 0 || size >= MAX_PATH) {
        return nullptr;
    }

    if (wcslen(path) + wcslen(L"\\dxgi.dll") + 1 > MAX_PATH) {
        return nullptr;
    }

    wcscat_s(path, MAX_PATH, L"\\dxgi.dll");
    sRealDxgi = LoadLibraryW(path);
    return sRealDxgi;
}

static FARPROC Get_Dxgi_Export(const char* name)
{
    HMODULE dxgi = Load_Real_Dxgi();
    if (!dxgi) {
        return nullptr;
    }

    return GetProcAddress(dxgi, name);
}

extern "C" __declspec(dllexport) HRESULT WINAPI CreateDXGIFactory(REFIID riid, void** factory)
{
    using Proc = HRESULT (WINAPI*)(REFIID, void**);
    Proc proc = reinterpret_cast<Proc>(Get_Dxgi_Export("CreateDXGIFactory"));
    if (!proc) {
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }

    return proc(riid, factory);
}

extern "C" __declspec(dllexport) HRESULT WINAPI CreateDXGIFactory1(REFIID riid, void** factory)
{
    using Proc = HRESULT (WINAPI*)(REFIID, void**);
    Proc proc = reinterpret_cast<Proc>(Get_Dxgi_Export("CreateDXGIFactory1"));
    if (!proc) {
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }

    return proc(riid, factory);
}

extern "C" __declspec(dllexport) HRESULT WINAPI CreateDXGIFactory2(UINT flags, REFIID riid, void** factory)
{
    using Proc = HRESULT (WINAPI*)(UINT, REFIID, void**);
    Proc proc = reinterpret_cast<Proc>(Get_Dxgi_Export("CreateDXGIFactory2"));
    if (!proc) {
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }

    return proc(flags, riid, factory);
}

extern "C" __declspec(dllexport) HRESULT WINAPI DXGIDeclareAdapterRemovalSupport()
{
    using Proc = HRESULT (WINAPI*)();
    Proc proc = reinterpret_cast<Proc>(Get_Dxgi_Export("DXGIDeclareAdapterRemovalSupport"));
    if (!proc) {
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }

    return proc();
}

extern "C" __declspec(dllexport) HRESULT WINAPI DXGIGetDebugInterface1(UINT flags, REFIID riid, void** debug)
{
    using Proc = HRESULT (WINAPI*)(UINT, REFIID, void**);
    Proc proc = reinterpret_cast<Proc>(Get_Dxgi_Export("DXGIGetDebugInterface1"));
    if (!proc) {
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }

    return proc(flags, riid, debug);
}

extern "C" __declspec(dllexport) HRESULT WINAPI DXGIReportAdapterConfiguration(DWORD flags)
{
    using Proc = HRESULT (WINAPI*)(DWORD);
    Proc proc = reinterpret_cast<Proc>(Get_Dxgi_Export("DXGIReportAdapterConfiguration"));
    if (!proc) {
        return HRESULT_FROM_WIN32(ERROR_PROC_NOT_FOUND);
    }

    return proc(flags);
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved)
{
    (void)reserved;

    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        Patch_Monitor_Imports();
    }

    return TRUE;
}
