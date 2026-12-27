#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstring>
#include "../src/d3d8_types.h"

static int g_failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        printf("[FAIL] %s\n", msg); \
        g_failures++; \
    } else { \
        printf("[PASS] %s\n", msg); \
    } \
} while (0)

static bool ReadFileText(const char* path, char* buf, size_t cap) {
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD rd = 0;
    BOOL ok = ReadFile(h, buf, static_cast<DWORD>(cap - 1), &rd, nullptr);
    CloseHandle(h);
    if (!ok) return false;
    buf[rd] = '\0';
    return true;
}

static bool WriteSimpleFile(const char* path, const char* content) {
    HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    BOOL ok = WriteFile(h, content, static_cast<DWORD>(strlen(content)), &wr, nullptr);
    CloseHandle(h);
    return ok && wr == strlen(content);
}

int main() {
    printf("=== Inquisitor Mod Phase 1 Integration Test (32-bit) ===\n");

    // 1. Load our local d3d8.dll from the build directory (installs IAT hooks on this exe)
    HMODULE hD3D = LoadLibraryA("d3d8.dll");
    CHECK(hD3D != nullptr, "LoadLibraryA(\"d3d8.dll\") succeeded");
    auto fnDirect3DCreate8 = reinterpret_cast<PFN_Direct3DCreate8>(GetProcAddress(hD3D, "Direct3DCreate8"));
    CHECK(fnDirect3DCreate8 != nullptr, "GetProcAddress(\"Direct3DCreate8\") found exact export");
    char modPath[MAX_PATH] = {0};
    GetModuleFileNameA(hD3D, modPath, MAX_PATH);
    printf("Loaded d3d8.dll from: %s\n", modPath);
    CHECK(strstr(modPath, "Inquisitor Mod") != nullptr, "Local proxy d3d8.dll loaded instead of system32");

    // 2. Test GlobalMemoryStatus IAT hook (CacheBudgetRAM_MB = 384 MB)
    MEMORYSTATUS ms = {};
    ms.dwLength = sizeof(ms);
    GlobalMemoryStatus(&ms);
    printf("GlobalMemoryStatus: TotalPhys=%lu MB, AvailPhys=%lu MB, AvailVirt=%lu MB\n",
           static_cast<unsigned long>(ms.dwTotalPhys / (1024 * 1024)),
           static_cast<unsigned long>(ms.dwAvailPhys / (1024 * 1024)),
           static_cast<unsigned long>(ms.dwAvailVirtual / (1024 * 1024)));
    CHECK(ms.dwTotalPhys == 384UL * 1024UL * 1024UL, "GlobalMemoryStatus caps TotalPhys to CacheBudgetRAM_MB (384 MB)");

    // 3. Test HeapAlloc leak tracking (allocate 10 x 64KB blocks, free 7, leak 3)
    HANDLE hHeap = GetProcessHeap();
    void* blocks[10] = {};
    for (int i = 0; i < 10; ++i) {
        blocks[i] = HeapAlloc(hHeap, HEAP_ZERO_MEMORY, 65536);
    }
    for (int i = 0; i < 7; ++i) {
        HeapFree(hHeap, 0, blocks[i]);
    }
    CHECK(blocks[9] != nullptr, "HeapAlloc/HeapFree through IAT hook succeeded");

    // 4. Test Save Guard automatic backup before overwrite
    CreateDirectoryA("Inquisitor_SaveGames", nullptr);
    CreateDirectoryA("Inquisitor_SaveGames\\save_slot_1", nullptr);
    const char* savePath = "Inquisitor_SaveGames\\save_slot_1\\save.dpk";
    CHECK(WriteSimpleFile(savePath, "GOOD_SAVE_VERSION_1"), "Initial save file written");
    Sleep(1100); // Ensure distinct second timestamp
    CHECK(WriteSimpleFile(savePath, "OVERWRITTEN_SAVE_VERSION_2"), "Second save overwrite written");

    WIN32_FIND_DATAA fd = {};
    HANDLE hFind = FindFirstFileA("Inquisitor_SaveGames\\_InquisitorMod_Backups\\save_slot_1\\save.dpk.*.bak", &fd);
    bool backupFound = (hFind != INVALID_HANDLE_VALUE);
    char backupContent[128] = {0};
    if (backupFound) {
        char bakPath[MAX_PATH];
        _snprintf_s(bakPath, sizeof(bakPath), _TRUNCATE,
                    "Inquisitor_SaveGames\\_InquisitorMod_Backups\\save_slot_1\\%s", fd.cFileName);
        FindClose(hFind);
        ReadFileText(bakPath, backupContent, sizeof(backupContent));
        printf("SaveGuard backup found: %s (content='%s')\n", bakPath, backupContent);
    }
    CHECK(backupFound && strcmp(backupContent, "GOOD_SAVE_VERSION_1") == 0,
          "SaveGuard preserved previous good save content before overwrite");

    // 5. Test Direct3DCreate8 + Device + Texture tracking + HUD EndScene + Present
    void* pD3D8 = fnDirect3DCreate8 ? fnDirect3DCreate8(D3D8_SDK_VERSION) : nullptr;
    CHECK(pD3D8 != nullptr, "Direct3DCreate8(220) succeeded through proxy");

    if (pD3D8) {
        WNDCLASSA wc = {};
        wc.lpfnWndProc = DefWindowProcA;
        wc.hInstance = GetModuleHandleA(nullptr);
        wc.lpszClassName = "InqTestWnd";
        RegisterClassA(&wc);
        HWND hwnd = CreateWindowA("InqTestWnd", "InqTest", WS_OVERLAPPEDWINDOW,
                                  0, 0, 640, 480, nullptr, nullptr, wc.hInstance, nullptr);

        D3D8PRESENT_PARAMETERS pp = {};
        pp.Windowed = TRUE;
        pp.SwapEffect = 1; // D3DSWAPEFFECT_DISCARD
        pp.BackBufferFormat = D3D8FMT_X8R8G8B8;
        pp.BackBufferWidth = 640;
        pp.BackBufferHeight = 480;
        pp.hDeviceWindow = hwnd;

        void** d3dVt = *reinterpret_cast<void***>(pD3D8);
        auto fnCreateDev = reinterpret_cast<PFN_IDirect3D8_CreateDevice>(d3dVt[D3D8VTable::IDirect3D8_CreateDevice]);

        void* pDev = nullptr;
        // Try HAL (1) with SW vertex processing (0x20), fallback to REF (2) if headless
        HRESULT hr = fnCreateDev(pD3D8, 0, 1, hwnd, 0x20, &pp, &pDev);
        if (FAILED(hr)) {
            hr = fnCreateDev(pD3D8, 0, 2, hwnd, 0x20, &pp, &pDev);
        }
        printf("IDirect3D8::CreateDevice hr=0x%08X, pDev=%p\n", static_cast<unsigned>(hr), pDev);

        if (SUCCEEDED(hr) && pDev) {
            void** devVt = *reinterpret_cast<void***>(pDev);
            auto fnAvailMem  = reinterpret_cast<PFN_Device_GetAvailableTextureMem>(devVt[D3D8VTable::Device_GetAvailableTextureMem]);
            auto fnCreateTex = reinterpret_cast<PFN_Device_CreateTexture>(devVt[D3D8VTable::Device_CreateTexture]);
            auto fnBegin     = reinterpret_cast<HRESULT (STDMETHODCALLTYPE*)(void*)>(devVt[D3D8VTable::Device_BeginScene]);
            auto fnEnd       = reinterpret_cast<PFN_Device_EndScene>(devVt[D3D8VTable::Device_EndScene]);
            auto fnPresent   = reinterpret_cast<PFN_Device_Present>(devVt[D3D8VTable::Device_Present]);
            auto fnDevRel    = reinterpret_cast<PFN_IUnknown_Release>(devVt[D3D8VTable::Device_Release]);

            UINT availMB = fnAvailMem(pDev) / (1024 * 1024);
            printf("GetAvailableTextureMem returned: %u MB\n", availMB);
            CHECK(availMB > 0 && availMB <= 512, "GetAvailableTextureMem safely clamped to <= 512 MB");

            // Create 8 managed 256x256 textures, release 5, leave 3 live to verify leak tracker
            void* tex[8] = {};
            int created = 0;
            for (int i = 0; i < 8; ++i) {
                HRESULT thr = fnCreateTex(pDev, 256, 256, 1, 0, D3D8FMT_A8R8G8B8, D3D8POOL_MANAGED, &tex[i]);
                if (SUCCEEDED(thr) && tex[i]) created++;
            }
            CHECK(created == 8, "Created 8 D3D8 textures through hooked CreateTexture");
            for (int i = 0; i < 5; ++i) {
                if (tex[i]) {
                    auto fnTexRel = reinterpret_cast<PFN_IUnknown_Release>((*reinterpret_cast<void***>(tex[i]))[2]);
                    fnTexRel(tex[i]);
                }
            }

            // Render 1 frame to exercise EndScene HUD Clear() + Present()
            if (SUCCEEDED(fnBegin(pDev))) {
                fnEnd(pDev);
            }
            fnPresent(pDev, nullptr, nullptr, nullptr, nullptr);
            CHECK(true, "BeginScene / EndScene (HUD Clear) / Present completed without crash");

            // Release device (triggers leak report dump!)
            fnDevRel(pDev);
        } else {
            printf("[INFO] Skipping D3D8 device tests (no active display adapter in headless session).\n");
        }

        auto fnD3DRel = reinterpret_cast<PFN_IUnknown_Release>(d3dVt[2]);
        fnD3DRel(pD3D8);
        if (hwnd) DestroyWindow(hwnd);
    }

    // 6. Verify InquisitorMod.log exists (InquisitorMod_Leaks_Exit.txt is flushed on DLL_PROCESS_DETACH)
    CHECK(GetFileAttributesA("InquisitorMod.log") != INVALID_FILE_ATTRIBUTES, "InquisitorMod.log generated");

    printf("\n=== Result: %d failure(s) ===\n", g_failures);
    return g_failures;
}
