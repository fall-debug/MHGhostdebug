#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>
#include <d3d9.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <string>

#include "imgui.h"
#include "imgui_impl_dx9.h"
#include "imgui_impl_win32.h"
#include "MinHook.h"

#pragma comment(lib, "d3d9.lib")

// ==========================================
// TYPEDEFS & GLOBAL HOOK POINTERS
// ==========================================
typedef HRESULT(__stdcall* EndScene_t)(LPDIRECT3DDEVICE9);
typedef HRESULT(__stdcall* Reset_t)(LPDIRECT3DDEVICE9, D3DPRESENT_PARAMETERS*);
typedef DWORD(WINAPI* GetTickCount_t)(void);
typedef BOOL(WINAPI* QueryPerformanceCounter_t)(LARGE_INTEGER*);

EndScene_t oEndScene = nullptr;
Reset_t oReset = nullptr;
WNDPROC oWndProc = nullptr;
HWND g_hWnd = nullptr;

GetTickCount_t oGetTickCount = nullptr;
QueryPerformanceCounter_t oQueryPerformanceCounter = nullptr;

bool g_Initialized = false;
bool g_ShowMenu = true;
int g_ToggleKey = VK_INSERT;
bool g_DrawCursor = true;
float g_UIScale = 1.0f;

// ==========================================
// VARIABEL FITUR & STATUS MEMORY
// ==========================================
float g_GameSpeed = 1.0f;
bool g_FreezeWorld = false;

// Internal Engine Cheat Flags
bool g_GodMode = false;
bool g_InfiniteAmmo = false;
bool g_OneHitKill = false;
bool g_Invisibility = false;
bool g_SilenceMode = false;
bool g_BananaHammer = false;

// Custom Engine Mods
bool g_DisableAI = false;
bool g_NoClip = false;
float g_FlySpeed = 0.35f;
bool g_60FPS = true;
bool g_DisableStatic = false;

// Pointer Hasil Pattern Scan
uintptr_t g_CheatBaseAddr = 0;
uintptr_t g_AIUpdateAddr = 0;
uintptr_t g_PlayerPtrAddr = 0;
uintptr_t g_FPSCapAddr = 0;
uintptr_t g_StaticNoiseAddr = 0;
int g_HooksFoundCount = 0;

// Backup Byte Asli untuk Restore Aman
BYTE g_OrigAIBytes[6] = { 0 };
bool g_AIHooked = false;

BYTE g_OrigFPSByte = 0x21;
bool g_FPSPatched = false;

BYTE g_OrigStaticBytes[6] = { 0 };
bool g_StaticPatched = false;

// State Speedhack
DWORD g_LastRealTick = 0;
DWORD g_FakeTick = 0;
LARGE_INTEGER g_LastRealQPC = { 0 };
LARGE_INTEGER g_FakeQPC = { 0 };
CRITICAL_SECTION g_TimeCS;

const char* INI_PATH = ".\\MH2Ghostdebug.ini";

extern LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// ==========================================
// AOB PATTERN SCANNER (ANTI-CRASH)
// ==========================================
uintptr_t FindPattern(const char* pattern, const char* mask) {
    HMODULE hMod = GetModuleHandleA(nullptr);
    if (!hMod) return 0;

    PIMAGE_DOS_HEADER dosHeader = reinterpret_cast<PIMAGE_DOS_HEADER>(hMod);
    PIMAGE_NT_HEADERS ntHeaders = reinterpret_cast<PIMAGE_NT_HEADERS>(
        reinterpret_cast<uint8_t*>(hMod) + dosHeader->e_lfanew
    );

    uintptr_t start = reinterpret_cast<uintptr_t>(hMod);
    size_t size = ntHeaders->OptionalHeader.SizeOfImage;
    size_t patLen = std::strlen(mask);

    for (size_t i = 0; i < size - patLen; i++) {
        bool found = true;
        for (size_t j = 0; j < patLen; j++) {
            if (mask[j] != '?' && pattern[j] != *reinterpret_cast<char*>(start + i + j)) {
                found = false;
                break;
            }
        }
        if (found) return start + i;
    }
    return 0;
}

void WriteBytesSafe(uintptr_t addr, const BYTE* bytes, size_t len) {
    if (!addr) return;
    DWORD oldProtect;
    if (VirtualProtect(reinterpret_cast<void*>(addr), len, PAGE_EXECUTE_READWRITE, &oldProtect)) {
        std::memcpy(reinterpret_cast<void*>(addr), bytes, len);
        VirtualProtect(reinterpret_cast<void*>(addr), len, oldProtect, &oldProtect);
    }
}

void ScanEngineSignatures() {
    g_HooksFoundCount = 0;

    // 1. Scan string internal cheat "BANANAHAMMER"
    uintptr_t strAddr = FindPattern("BANANAHAMMER", "xxxxxxxxxxxx");
    if (strAddr) {
        g_CheatBaseAddr = strAddr;
        g_HooksFoundCount++;
    }

    // 2. Scan prolog fungsi AI Update
    g_AIUpdateAddr = FindPattern("\x55\x8B\xEC\x83\xEC\x20\x53\x56\x8B\xF1\x8B\x46", "xxxxx?xxxxxx");
    if (g_AIUpdateAddr) {
        std::memcpy(g_OrigAIBytes, reinterpret_cast<void*>(g_AIUpdateAddr), 6);
        g_HooksFoundCount++;
    }

    // 3. Scan pointer entitas pemain
    uintptr_t movPlayer = FindPattern("\x8B\x0D\x00\x00\x00\x00\x85\xC9\x74\x00\xE8", "xx????xxx?x");
    if (movPlayer) {
        g_PlayerPtrAddr = *reinterpret_cast<uintptr_t*>(movPlayer + 2);
        g_HooksFoundCount++;
    }

    // 4. Scan limiter 30 FPS (0x21 ms)
    uintptr_t fpsScan = FindPattern("\x83\xF8\x21\x7D\x00\x6A\x01", "xxxx?xx");
    if (fpsScan) {
        g_FPSCapAddr = fpsScan + 2;
        g_OrigFPSByte = *reinterpret_cast<BYTE*>(g_FPSCapAddr);
        g_HooksFoundCount++;
    }

    // 5. Scan efek filter static noise
    g_StaticNoiseAddr = FindPattern("\x80\x3D\x00\x00\x00\x00\x00\x74\x00\xE8\x00\x00\x00\x00\x8B", "xx?????x?x????x");
    if (g_StaticNoiseAddr) {
        std::memcpy(g_OrigStaticBytes, reinterpret_cast<void*>(g_StaticNoiseAddr), 6);
        g_HooksFoundCount++;
    }
}

// ==========================================
// EKSEKUSI MODIFIKASI ENGINE TIAP FRAME
// ==========================================
void UpdateEngineMods() {
    // 1. Disable AI (RET patch pada otak Hunter)
    if (g_AIUpdateAddr) {
        if (g_DisableAI && !g_AIHooked) {
            BYTE retPatch[1] = { 0xC3 };
            WriteBytesSafe(g_AIUpdateAddr, retPatch, 1);
            g_AIHooked = true;
        } else if (!g_DisableAI && g_AIHooked) {
            WriteBytesSafe(g_AIUpdateAddr, g_OrigAIBytes, 6);
            g_AIHooked = false;
        }
    }

    // 2. 60 FPS Unlock
    if (g_FPSCapAddr) {
        if (g_60FPS && !g_FPSPatched) {
            BYTE fps60 = 0x10;
            WriteBytesSafe(g_FPSCapAddr, &fps60, 1);
            g_FPSPatched = true;
        } else if (!g_60FPS && g_FPSPatched) {
            WriteBytesSafe(g_FPSCapAddr, &g_OrigFPSByte, 1);
            g_FPSPatched = false;
        }
    }

    // 3. NoClip / Fly Mode
    if (g_NoClip && g_PlayerPtrAddr) {
        uintptr_t playerPed = *reinterpret_cast<uintptr_t*>(g_PlayerPtrAddr);
        if (playerPed > 0x10000) {
            uintptr_t matrixPtr = *reinterpret_cast<uintptr_t*>(playerPed + 0x14);
            if (matrixPtr > 0x10000) {
                float* posX = reinterpret_cast<float*>(matrixPtr + 0x30);
                float* posY = reinterpret_cast<float*>(matrixPtr + 0x34);
                float* posZ = reinterpret_cast<float*>(matrixPtr + 0x38);

                if (GetAsyncKeyState('W') & 0x8000 || GetAsyncKeyState(VK_UP) & 0x8000)    *posY += g_FlySpeed;
                if (GetAsyncKeyState('S') & 0x8000 || GetAsyncKeyState(VK_DOWN) & 0x8000)  *posY -= g_FlySpeed;
                if (GetAsyncKeyState('A') & 0x8000 || GetAsyncKeyState(VK_LEFT) & 0x8000)  *posX -= g_FlySpeed;
                if (GetAsyncKeyState('D') & 0x8000 || GetAsyncKeyState(VK_RIGHT) & 0x8000) *posX += g_FlySpeed;
                if (GetAsyncKeyState(VK_SPACE) & 0x8000 || GetAsyncKeyState('E') & 0x8000) *posZ += g_FlySpeed;
                if (GetAsyncKeyState(VK_SHIFT) & 0x8000 || GetAsyncKeyState('Q') & 0x8000) *posZ -= g_FlySpeed;
            }
        }
    }
}

// ==========================================
// SPEEDHACK & FREEZE WORLD HOOKS
// ==========================================
DWORD WINAPI hkGetTickCount(void) {
    EnterCriticalSection(&g_TimeCS);
    DWORD realTick = oGetTickCount();
    if (g_LastRealTick == 0) {
        g_LastRealTick = realTick;
        g_FakeTick = realTick;
    }
    DWORD delta = realTick - g_LastRealTick;
    g_LastRealTick = realTick;
    float mult = g_FreezeWorld ? 0.0f : g_GameSpeed;
    g_FakeTick += static_cast<DWORD>(delta * mult);
    DWORD res = g_FakeTick;
    LeaveCriticalSection(&g_TimeCS);
    return res;
}

BOOL WINAPI hkQueryPerformanceCounter(LARGE_INTEGER* lpPerformanceCount) {
    if (!lpPerformanceCount) return FALSE;
    EnterCriticalSection(&g_TimeCS);
    LARGE_INTEGER realQPC;
    BOOL ok = oQueryPerformanceCounter(&realQPC);
    if (g_LastRealQPC.QuadPart == 0) {
        g_LastRealQPC = realQPC;
        g_FakeQPC = realQPC;
    }
    LONGLONG delta = realQPC.QuadPart - g_LastRealQPC.QuadPart;
    g_LastRealQPC = realQPC;
    double mult = g_FreezeWorld ? 0.0 : static_cast<double>(g_GameSpeed);
    g_FakeQPC.QuadPart += static_cast<LONGLONG>(delta * mult);
    *lpPerformanceCount = g_FakeQPC;
    LeaveCriticalSection(&g_TimeCS);
    return ok;
}

// ==========================================
// KONFIGURASI MH2Ghostdebug.ini
// ==========================================
float ReadIniFloat(const char* section, const char* key, float defaultVal) {
    char buf[32], defStr[32];
    snprintf(defStr, sizeof(defStr), "%.2f", defaultVal);
    GetPrivateProfileStringA(section, key, defStr, buf, sizeof(buf), INI_PATH);
    return static_cast<float>(std::atof(buf));
}

void WriteIniInt(const char* section, const char* key, int val) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%d", val);
    WritePrivateProfileStringA(section, key, buf, INI_PATH);
}

void WriteIniFloat(const char* section, const char* key, float val) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%.2f", val);
    WritePrivateProfileStringA(section, key, buf, INI_PATH);
}

void LoadConfig() {
    g_ToggleKey     = GetPrivateProfileIntA("Settings", "iMenuToggleKey", VK_INSERT, INI_PATH);
    g_ShowMenu      = GetPrivateProfileIntA("Settings", "bOpenOnStartup", 1, INI_PATH) != 0;
    g_DrawCursor    = GetPrivateProfileIntA("Settings", "bDrawCursor", 1, INI_PATH) != 0;
    g_UIScale       = ReadIniFloat("Settings", "fUIScale", 1.0f);

    g_GodMode       = GetPrivateProfileIntA("Cheats", "bGodMode", 0, INI_PATH) != 0;
    g_InfiniteAmmo  = GetPrivateProfileIntA("Cheats", "bInfiniteAmmo", 0, INI_PATH) != 0;
    g_OneHitKill    = GetPrivateProfileIntA("Cheats", "bOneHitExecution", 0, INI_PATH) != 0;
    g_Invisibility  = GetPrivateProfileIntA("Cheats", "bInvisible", 0, INI_PATH) != 0;
    g_SilenceMode   = GetPrivateProfileIntA("Cheats", "bSilenceMode", 0, INI_PATH) != 0;
    g_BananaHammer  = GetPrivateProfileIntA("Cheats", "bBananaHammer", 0, INI_PATH) != 0;
    g_GameSpeed     = ReadIniFloat("Cheats", "fGameSpeed", 1.0f);

    g_DisableAI     = GetPrivateProfileIntA("EngineMods", "bDisableAI", 0, INI_PATH) != 0;
    g_NoClip        = GetPrivateProfileIntA("EngineMods", "bNoClip", 0, INI_PATH) != 0;
    g_FlySpeed      = ReadIniFloat("EngineMods", "fFlySpeed", 0.35f);
    g_FreezeWorld   = GetPrivateProfileIntA("EngineMods", "bFreezeWorld", 0, INI_PATH) != 0;
    g_60FPS         = GetPrivateProfileIntA("EngineMods", "b60FPS", 1, INI_PATH) != 0;
    g_DisableStatic = GetPrivateProfileIntA("EngineMods", "bDisableStaticNoise", 0, INI_PATH) != 0;
}

void SaveConfig() {
    WriteIniInt("Settings", "iMenuToggleKey", g_ToggleKey);
    WriteIniInt("Settings", "bOpenOnStartup", g_ShowMenu ? 1 : 0);
    WriteIniInt("Settings", "bDrawCursor", g_DrawCursor ? 1 : 0);
    WriteIniFloat("Settings", "fUIScale", g_UIScale);

    WriteIniInt("Cheats", "bGodMode", g_GodMode ? 1 : 0);
    WriteIniInt("Cheats", "bInfiniteAmmo", g_InfiniteAmmo ? 1 : 0);
    WriteIniInt("Cheats", "bOneHitExecution", g_OneHitKill ? 1 : 0);
    WriteIniInt("Cheats", "bInvisible", g_Invisibility ? 1 : 0);
    WriteIniInt("Cheats", "bSilenceMode", g_SilenceMode ? 1 : 0);
    WriteIniInt("Cheats", "bBananaHammer", g_BananaHammer ? 1 : 0);
    WriteIniFloat("Cheats", "fGameSpeed", g_GameSpeed);

    WriteIniInt("EngineMods", "bDisableAI", g_DisableAI ? 1 : 0);
    WriteIniInt("EngineMods", "bNoClip", g_NoClip ? 1 : 0);
    WriteIniFloat("EngineMods", "fFlySpeed", g_FlySpeed);
    WriteIniInt("EngineMods", "bFreezeWorld", g_FreezeWorld ? 1 : 0);
    WriteIniInt("EngineMods", "b60FPS", g_60FPS ? 1 : 0);
    WriteIniInt("EngineMods", "bDisableStaticNoise", g_DisableStatic ? 1 : 0);
}

// ==========================================
// WNDPROC & THEME HITAM-PUTIH GHOSTDEBUG
// ==========================================
LRESULT __stdcall hkWndProc(const HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    if (uMsg == WM_KEYDOWN && (wParam == static_cast<WPARAM>(g_ToggleKey) || wParam == VK_F4)) {
        g_ShowMenu = !g_ShowMenu;
        return 0;
    }
    if (g_ShowMenu && ImGui_ImplWin32_WndProcHandler(hWnd, uMsg, wParam, lParam)) {
        return true;
    }
    return CallWindowProc(oWndProc, hWnd, uMsg, wParam, lParam);
}

void ApplyTacticalStyle() {
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 0.0f;
    style.FrameRounding = 0.0f;
    style.GrabRounding = 0.0f;
    style.WindowBorderSize = 1.5f;
    style.FrameBorderSize = 1.0f;
    style.ItemSpacing = ImVec2(10.0f, 8.0f);
    style.FramePadding = ImVec2(6.0f, 4.0f);
    style.ScaleAllSizes(g_UIScale);

    ImVec4* colors = style.Colors;
    colors[ImGuiCol_WindowBg]         = ImVec4(0.04f, 0.04f, 0.04f, 0.96f);
    colors[ImGuiCol_Border]           = ImVec4(0.85f, 0.85f, 0.85f, 1.00f);
    colors[ImGuiCol_Separator]        = ImVec4(0.45f, 0.45f, 0.45f, 1.00f);
    colors[ImGuiCol_Text]             = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
    colors[ImGuiCol_FrameBg]          = ImVec4(0.10f, 0.10f, 0.10f, 1.00f);
    colors[ImGuiCol_FrameBgHovered]   = ImVec4(0.22f, 0.22f, 0.22f, 1.00f);
    colors[ImGuiCol_FrameBgActive]    = ImVec4(0.35f, 0.35f, 0.35f, 1.00f);
    colors[ImGuiCol_CheckMark]        = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
    colors[ImGuiCol_SliderGrab]       = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
    colors[ImGuiCol_SliderGrabActive] = ImVec4(0.75f, 0.75f, 0.75f, 1.00f);
    colors[ImGuiCol_Button]           = ImVec4(0.12f, 0.12f, 0.12f, 1.00f);
    colors[ImGuiCol_ButtonHovered]    = ImVec4(0.28f, 0.28f, 0.28f, 1.00f);
    colors[ImGuiCol_ButtonActive]     = ImVec4(0.90f, 0.90f, 0.90f, 1.00f);
}

void RenderGhostdebugMenu() {
    if (!g_ShowMenu) return;

    ImGui::SetNextWindowSize(ImVec2(660 * g_UIScale, 470 * g_UIScale), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(40, 40), ImGuiCond_FirstUseEver);

    ImGui::Begin("##GhostdebugMain", &g_ShowMenu, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoScrollbar);

    ImDrawList* drawList = ImGui::GetWindowDrawList();
    ImVec2 winPos = ImGui::GetWindowPos();
    ImVec2 winSize = ImGui::GetWindowSize();

    // Header trapesium miring putih solid ("Ghostdebug")
    float headerHeight = 42.0f * g_UIScale;
    float topWidth = 210.0f * g_UIScale;
    float slantOffset = 28.0f * g_UIScale;

    ImVec2 p1 = winPos;
    ImVec2 p2 = ImVec2(winPos.x + topWidth, winPos.y);
    ImVec2 p3 = ImVec2(winPos.x + topWidth + slantOffset, winPos.y + headerHeight);
    ImVec2 p4 = ImVec2(winPos.x, winPos.y + headerHeight);

    drawList->AddQuadFilled(p1, p2, p3, p4, IM_COL32(245, 245, 245, 255));
    drawList->AddLine(p4, ImVec2(winPos.x + winSize.x, winPos.y + headerHeight), IM_COL32(220, 220, 220, 255), 1.5f);

    ImGui::SetCursorPos(ImVec2(16 * g_UIScale, 11 * g_UIScale));
    ImGui::SetWindowFontScale(1.35f * g_UIScale);
    ImGui::TextColored(ImVec4(0.04f, 0.04f, 0.04f, 1.0f), "Ghostdebug");
    ImGui::SetWindowFontScale(g_UIScale);

    // Status Signatures di pojok kanan atas header
    ImGui::SetCursorPos(ImVec2(topWidth + slantOffset + 12.0f * g_UIScale, 14 * g_UIScale));
    ImGui::TextColored(ImVec4(0.80f, 0.80f, 0.80f, 1.0f), "Engine Hooks: %d/5 Ready", g_HooksFoundCount);

    ImGui::SetCursorPosY(headerHeight + 10.0f);
    float halfWidth = (winSize.x - 32.0f) * 0.5f;

    // KOLOM KIRI: CHEATS (INTERNAL FLAGS)
    ImGui::BeginChild("LeftCol_Cheats", ImVec2(halfWidth, winSize.y - headerHeight - 22.0f), false);
    ImGui::TextColored(ImVec4(0.80f, 0.80f, 0.80f, 1.0f), "Cheats");
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::Checkbox("Invincibility (God Mode)", &g_GodMode);
    ImGui::Checkbox("Infinite Ammunition", &g_InfiniteAmmo);
    ImGui::Checkbox("One Hit Kill (Super Punch)", &g_OneHitKill);
    ImGui::Checkbox("Invisibility (Hunters Blind)", &g_Invisibility);
    ImGui::Checkbox("Silence Mode (Hunters Deaf)", &g_SilenceMode);
    ImGui::Checkbox("BANANAHAMMER (Fun Mode)", &g_BananaHammer);

    ImGui::Spacing();
    if (ImGui::Button("Disable All Cheats", ImVec2(-1, 28 * g_UIScale))) {
        g_GodMode = g_InfiniteAmmo = g_OneHitKill = g_Invisibility = g_SilenceMode = g_BananaHammer = false;
    }
    if (ImGui::Button("Save to MH2Ghostdebug.ini", ImVec2(-1, 28 * g_UIScale))) {
        SaveConfig();
    }
    ImGui::EndChild();

    ImGui::SameLine();

    ImVec2 lineStart = ImGui::GetCursorScreenPos();
    drawList->AddLine(
        ImVec2(lineStart.x - 5.0f, winPos.y + headerHeight),
        ImVec2(lineStart.x - 5.0f, winPos.y + winSize.y),
        IM_COL32(220, 220, 220, 255), 1.5f
    );

    // KOLOM KANAN: WORLD & CUSTOM ENGINE MODS
    ImGui::BeginChild("RightCol_World", ImVec2(halfWidth, winSize.y - headerHeight - 22.0f), false);
    ImGui::TextColored(ImVec4(0.80f, 0.80f, 0.80f, 1.0f), "World & Engine");
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::Checkbox("Disable AI (Hunter Patung)", &g_DisableAI);
    ImGui::Checkbox("Freeze World (Time Stop)", &g_FreezeWorld);
    ImGui::Checkbox("NoClip / Fly Mode", &g_NoClip);
    if (g_NoClip) {
        ImGui::SetNextItemWidth(-1);
        ImGui::SliderFloat("##FlySpeed", &g_FlySpeed, 0.05f, 2.0f, "Fly Speed: %.2f");
    }

    ImGui::Spacing();
    ImGui::Text("Game Speed (Universal)");
    ImGui::SetNextItemWidth(-1);
    ImGui::SliderFloat("##GameSpeed", &g_GameSpeed, 0.10f, 3.0f, "%.2fx");
    if (ImGui::Button("Reset Speed (1.0x)", ImVec2(-1, 24 * g_UIScale))) {
        g_GameSpeed = 1.0f;
        g_FreezeWorld = false;
    }

    ImGui::Spacing();
    ImGui::Checkbox("60 FPS Unlock", &g_60FPS);
    ImGui::Checkbox("Disable Static Noise Filter", &g_DisableStatic);
    ImGui::EndChild();

    ImGui::End();
}

// ==========================================
// DIRECTX 9 HOOKS & MAIN THREAD
// ==========================================
HRESULT __stdcall hkEndScene(LPDIRECT3DDEVICE9 pDevice) {
    if (!g_Initialized) {
        D3DDEVICE_CREATION_PARAMETERS params;
        pDevice->GetCreationParameters(&params);
        g_hWnd = params.hFocusWindow;

        oWndProc = reinterpret_cast<WNDPROC>(SetWindowLongPtr(g_hWnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(hkWndProc)));

        ImGui::CreateContext();
        ImGuiIO& io = ImGui::GetIO();
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.MouseDrawCursor = g_DrawCursor;

        ApplyTacticalStyle();

        ImGui_ImplWin32_Init(g_hWnd);
        ImGui_ImplDX9_Init(pDevice);
        g_Initialized = true;
    }

    UpdateEngineMods();
    ImGui::GetIO().MouseDrawCursor = g_ShowMenu && g_DrawCursor;

    ImGui_ImplDX9_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();

    RenderGhostdebugMenu();

    ImGui::EndFrame();
    ImGui::Render();
    ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());

    return oEndScene(pDevice);
}

HRESULT __stdcall hkReset(LPDIRECT3DDEVICE9 pDevice, D3DPRESENT_PARAMETERS* pPresentationParameters) {
    ImGui_ImplDX9_InvalidateDeviceObjects();
    HRESULT hr = oReset(pDevice, pPresentationParameters);
    ImGui_ImplDX9_CreateDeviceObjects();
    return hr;
}

DWORD WINAPI MainThread(LPVOID lpReserved) {
    InitializeCriticalSection(&g_TimeCS);
    LoadConfig();

    while (!GetModuleHandleA("d3d9.dll")) {
        Sleep(100);
    }

    ScanEngineSignatures();

    IDirect3D9* pD3D = Direct3DCreate9(D3D_SDK_VERSION);
    if (!pD3D) return 0;

    D3DPRESENT_PARAMETERS d3dpp = {};
    d3dpp.Windowed = TRUE;
    d3dpp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    d3dpp.hDeviceWindow = GetForegroundWindow();

    IDirect3DDevice9* pDummyDevice = nullptr;
    if (SUCCEEDED(pD3D->CreateDevice(D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, d3dpp.hDeviceWindow,
        D3DCREATE_SOFTWARE_VERTEXPROCESSING, &d3dpp, &pDummyDevice)))
