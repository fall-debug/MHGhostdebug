#include <windows.h>
#include <d3d9.h>
#include <string>
#include <cstdio>
#include <cmath>

#include "imgui.h"
#include "imgui_impl_dx9.h"
#include "imgui_impl_win32.h"
#include "MinHook.h"

#pragma comment(lib, "d3d9.lib")

typedef HRESULT(__stdcall* EndScene_t)(LPDIRECT3DDEVICE9);
typedef HRESULT(__stdcall* Reset_t)(LPDIRECT3DDEVICE9, D3DPRESENT_PARAMETERS*);
typedef DWORD(WINAPI* GetTickCount_t)(void);
typedef BOOL(WINAPI* QueryPerformanceCounter_t)(LARGE_INTEGER*);

EndScene_t oEndScene = nullptr;
Reset_t oReset = nullptr;
GetTickCount_t oGetTickCount = nullptr;
QueryPerformanceCounter_t oQueryPerformanceCounter = nullptr;
WNDPROC oWndProc = nullptr;
HWND g_hWnd = nullptr;

bool g_Initialized = false;
bool g_ShowMenu = true;
int g_ToggleKey = VK_INSERT;
bool g_DrawCursor = true;
float g_UIScale = 1.0f;

// ==========================================
// 1. CHEAT INTERNAL BAWAAN MANHUNT 2
// ==========================================
bool g_GodMode = false;
bool g_InfiniteAmmo = false;
bool g_OneHitKill = false;
bool g_Invisible = false;
bool g_Silence = false;
bool g_BananaHammer = false;

// ==========================================
// 2. MODIFIKASI KUSTOM ENGINE (DI LUAR BAWAAN GAME)
// ==========================================
bool g_DisableAI = false;       // Hook fungsi otak Hunter jadi patung
bool g_NoClipFly = false;       // Manipulasi koordinat pemain (Fly/NoClip)
bool g_FreezeWorld = false;     // Time Stop / Freeze World
bool g_60FPS = true;            // 60 FPS Unlock
bool g_NoStaticFilter = false;  // Hapus efek semut layar / sensor noise
float g_GameSpeed = 1.0f;
float g_FlySpeed = 0.25f;

// State tracking untuk aman saat toggle
bool g_LastDisableAI = false;
bool g_Last60FPS = false;
bool g_LastNoStatic = false;

// Alamat & Backup Byte asli dari Pattern Scan
BYTE* pCheatBase = nullptr;
uintptr_t addrAIUpdate = 0;
BYTE origAIBytes[6] = { 0 };

uintptr_t addrFPSCap = 0;
BYTE origFPSBytes[6] = { 0 };

uintptr_t addrStaticNoise = 0;
BYTE origStaticBytes[6] = { 0 };

uintptr_t addrPlayerPtr = 0;
float g_SavedPos[3] = { 0.0f, 0.0f, 0.0f };
bool g_HasFlyPos = false;

std::string g_StatusText = "Scanning Manhunt2.exe...";
const char* INI_PATH = ".\\MH2Ghostdebug.ini";

extern LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

// ==========================================
// SAFE MEMORY & AOB PATTERN SCANNER
// ==========================================
bool SafeWrite(uintptr_t addr, const void* data, size_t size) {
    if (!addr) return false;
    DWORD oldProt;
    if (VirtualProtect((void*)addr, size, PAGE_EXECUTE_READWRITE, &oldProt)) {
        memcpy((void*)addr, data, size);
        VirtualProtect((void*)addr, size, oldProt, &oldProt);
        return true;
    }
    return false;
}

uintptr_t FindPattern(const char* pattern, const char* mask) {
    HMODULE hMod = GetModuleHandleA("Manhunt2.exe");
    if (!hMod) hMod = GetModuleHandleA(NULL);
    if (!hMod) return 0;

    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)hMod;
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)((uintptr_t)hMod + dos->e_lfanew);
    uintptr_t start = (uintptr_t)hMod;
    size_t size = nt->OptionalHeader.SizeOfImage;
    size_t len = strlen(mask);

    for (size_t i = 0; i < size - len; i++) {
        bool ok = true;
        for (size_t j = 0; j < len; j++) {
            if (mask[j] != '?' && pattern[j] != *(char*)(start + i + j)) {
                ok = false;
                break;
            }
        }
        if (ok) return start + i;
    }
    return 0;
}

void InitEngineSignatures() {
    int foundCount = 0;

    // A. Scan Flag Cheat Internal ("BANANAHAMMER" di CCheatHandler)
    uintptr_t strBanana = FindPattern("BANANAHAMMER", "xxxxxxxxxxxx");
    if (strBanana) {
        char pushStr[5] = { 0x68, 0, 0, 0, 0 };
        *(uintptr_t*)(&pushStr[1]) = strBanana;
        uintptr_t ref = FindPattern(pushStr, "xxxxx");
        if (ref) {
            for (int i = 0; i < 64; i++) {
                BYTE* p = (BYTE*)(ref + i);
                if (p[0] == 0xC6 && p[1] == 0x05 && p[6] == 0x01) {
                    uintptr_t flagAddr = *(uintptr_t*)(&p[2]);
                    if (flagAddr > 0x00400000 && flagAddr < 0x01000000) {
                        pCheatBase = (BYTE*)flagAddr;
                        foundCount++;
                        break;
                    }
                }
            }
        }
    }

    // B. Scan Fungsi AI Update (CAI::Update / CPedAI) lewat string debug bawaan MH2
    uintptr_t strAI = FindPattern("AI_Update", "xxxxxxxxx");
    if (!strAI) strAI = FindPattern("CPed::ProcessAI", "xxxxxxxxxxxxxxx");
    if (strAI) {
        char pushAI[5] = { 0x68, 0, 0, 0, 0 };
        *(uintptr_t*)(&pushAI[1]) = strAI;
        uintptr_t refAI = FindPattern(pushAI, "xxxxx");
        if (refAI) {
            // Mundur mencari prolog fungsi (push ebp; mov ebp, esp -> 55 8B EC)
            for (int back = 1; back < 120; back++) {
                BYTE* p = (BYTE*)(refAI - back);
                if (p[0] == 0x55 && p[1] == 0x8B && p[2] == 0xEC) {
                    addrAIUpdate = (uintptr_t)p;
                    memcpy(origAIBytes, p, 6);
                    foundCount++;
                    break;
                }
            }
        }
    }

    // C. Scan 60 FPS Limiter Pattern (33ms / 0x21 frame cap di Manhunt2.exe Retail)
    uintptr_t fpsPat = FindPattern("\x83\xF8\x21\x73\x05\xB8\x21\x00\x00\x00", "xxxxxxxxxx");
    if (fpsPat) {
        addrFPSCap = fpsPat;
        memcpy(origFPSBytes, (void*)fpsPat, 6);
        foundCount++;
    }

    // D. Scan Static Noise / Execution Filter Pattern
    uintptr_t strStatic = FindPattern("StaticNoise", "xxxxxxxxxxx");
    if (strStatic) {
        char pushSt[5] = { 0x68, 0, 0, 0, 0 };
        *(uintptr_t*)(&pushSt[1]) = strStatic;
        uintptr_t refSt = FindPattern(pushSt, "xxxxx");
        if (refSt) {
            for (int back = 1; back < 100; back++) {
                BYTE* p = (BYTE*)(refSt - back);
                if (p[0] == 0x55 && p[1] == 0x8B && p[2] == 0xEC) {
                    addrStaticNoise = (uintptr_t)p;
                    memcpy(origStaticBytes, p, 6);
                    foundCount++;
                    break;
                }
            }
        }
    }

    // E. Scan Pointer Player Entity (CEntityManager::FindPlayerPed)
    uintptr_t pedPat = FindPattern("\x8B\x0D\x00\x00\x00\x00\x85\xC9\x74\x00\x8B\x81\x00\x00\x00\x00\xC3", "xx????xxx?xx????x");
    if (pedPat) {
        addrPlayerPtr = *(uintptr_t*)(pedPat + 2);
        foundCount++;
    }

    char statusBuf[64];
    snprintf(statusBuf, sizeof(statusBuf), "OldGamesDownload EXE | Hooks Ready (%d/5)", foundCount);
    g_StatusText = statusBuf;
}

// ==========================================
// SPEEDHACK & FREEZE WORLD HOOK (UNIVERSAL)
// ==========================================
DWORD g_BaseTick = 0;
DWORD g_LastRealTick = 0;
double g_AccumulatedTick = 0.0;

DWORD WINAPI hkGetTickCount(void) {
    DWORD now = oGetTickCount();
    if (g_BaseTick == 0) {
        g_BaseTick = now;
        g_LastRealTick = now;
        g_AccumulatedTick = (double)now;
        return now;
    }
    DWORD delta = now - g_LastRealTick;
    g_LastRealTick = now;

    // Jika Freeze World aktif, waktu dunia berhenti total (multiplier 0.0)
    double mult = g_FreezeWorld ? 0.0 : (double)g_GameSpeed;
    g_AccumulatedTick += (double)delta * mult;
    return (DWORD)g_AccumulatedTick;
}

LARGE_INTEGER g_BaseQPC = { 0 };
LARGE_INTEGER g_LastRealQPC = { 0 };
double g_AccumulatedQPC = 0.0;

BOOL WINAPI hkQueryPerformanceCounter(LARGE_INTEGER* lpPerformanceCount) {
    LARGE_INTEGER now;
    BOOL res = oQueryPerformanceCounter(&now);
    if (!res || !lpPerformanceCount) return res;

    if (g_BaseQPC.QuadPart == 0) {
        g_BaseQPC = now;
        g_LastRealQPC = now;
        g_AccumulatedQPC = (double)now.QuadPart;
        *lpPerformanceCount = now;
        return res;
    }

    LONGLONG delta = now.QuadPart - g_LastRealQPC.QuadPart;
    g_LastRealQPC = now;

    double mult = g_FreezeWorld ? 0.0 : (double)g_GameSpeed;
    g_AccumulatedQPC += (double)delta * mult;
    lpPerformanceCount->QuadPart = (LONGLONG)g_AccumulatedQPC;
    return res;
}

// ==========================================
// EKSEKUSI MODIFIKASI ENGINE & NOCLIP TIAP FRAME
// ==========================================
void ProcessEngineMods() {
    // 1. Update Flag Cheat Internal Game
    if (pCheatBase) {
        __try {
            pCheatBase[0] = g_BananaHammer ? 1 : 0;
            pCheatBase[1] = g_GodMode ? 1 : 0;
            pCheatBase[2] = g_InfiniteAmmo ? 1 : 0;
            pCheatBase[3] = g_Invisible ? 1 : 0;
            pCheatBase[4] = g_Silence ? 1 : 0;
            pCheatBase[5] = g_OneHitKill ? 1 : 0;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            pCheatBase = nullptr;
        }
    }

    // 2. Disable AI (Patch RET 0xC3 pada fungsi otak Hunter)
    if (addrAIUpdate && g_DisableAI != g_LastDisableAI) {
        if (g_DisableAI) {
            BYTE retOp = 0xC3;
            SafeWrite(addrAIUpdate, &retOp, 1);
        } else {
            SafeWrite(addrAIUpdate, origAIBytes, 6);
        }
        g_LastDisableAI = g_DisableAI;
    }

    // 3. 60 FPS Unlock Patch
    if (addrFPSCap && g_60FPS != g_Last60FPS) {
        if (g_60FPS) {
            BYTE fps60[] = { 0x83, 0xF8, 0x10, 0x73, 0x05, 0xB8 };
            SafeWrite(addrFPSCap, fps60, 6);
        } else {
            SafeWrite(addrFPSCap, origFPSBytes, 6);
        }
        g_Last60FPS = g_60FPS;
    }

    // 4. Disable Static Noise Filter
    if (addrStaticNoise && g_NoStaticFilter != g_LastNoStatic) {
        if (g_NoStaticFilter) {
            BYTE retZero[] = { 0x31, 0xC0, 0xC3 };
            SafeWrite(addrStaticNoise, retZero, 3);
        } else {
            SafeWrite(addrStaticNoise, origStaticBytes, 6);
        }
        g_LastNoStatic = g_NoStaticFilter;
    }

    // 5. NoClip / Fly Mode (Manipulasi Koordinat X, Y, Z Pemain)
    if (g_NoClipFly && addrPlayerPtr) {
        __try {
            uintptr_t mgr = *(uintptr_t*)addrPlayerPtr;
            if (mgr) {
                uintptr_t playerPed = *(uintptr_t*)(mgr + 0x10);
                if (playerPed) {
                    // Pointer Matrix / Koordinat RenderWare RwV3d (pos.x, pos.y, pos.z)
                    uintptr_t mat = *(uintptr_t*)(playerPed + 0x14);
                    if (mat) {
                        float* pos = (float*)(mat + 0x30);
                        if (!g_HasFlyPos) {
                            g_SavedPos[0] = pos[0];
                            g_SavedPos[1] = pos[1];
                            g_SavedPos[2] = pos[2];
                            g_HasFlyPos = true;
                        }

                        // Kontrol Keyboard / Virtual Button GameHub
                        if (GetAsyncKeyState('W') & 0x8000 || GetAsyncKeyState(VK_UP) & 0x8000)    g_SavedPos[2] += g_FlySpeed;
                        if (GetAsyncKeyState('S') & 0x8000 || GetAsyncKeyState(VK_DOWN) & 0x8000)  g_SavedPos[2] -= g_FlySpeed;
                        if (GetAsyncKeyState('A') & 0x8000 || GetAsyncKeyState(VK_LEFT) & 0x8000)  g_SavedPos[0] -= g_FlySpeed;
                        if (GetAsyncKeyState('D') & 0x8000 || GetAsyncKeyState(VK_RIGHT) & 0x8000) g_SavedPos[0] += g_FlySpeed;
                        if (GetAsyncKeyState(VK_SPACE) & 0x8000 || GetAsyncKeyState('E') & 0x8000) g_SavedPos[1] += g_FlySpeed;
                        if (GetAsyncKeyState(VK_SHIFT) & 0x8000 || GetAsyncKeyState('Q') & 0x8000) g_SavedPos[1] -= g_FlySpeed;

                        pos[0] = g_SavedPos[0];
                        pos[1] = g_SavedPos[1];
                        pos[2] = g_SavedPos[2];
                    }
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            g_NoClipFly = false;
            g_HasFlyPos = false;
        }
    } else {
        g_HasFlyPos = false;
    }
}

// ==========================================
// BACA & SIMPAN FILE MH2Ghostdebug.ini
// ==========================================
float ReadIniFloat(const char* section, const char* key, float defaultVal) {
    char buf[32], defStr[32];
    snprintf(defStr, sizeof(defStr), "%.2f", defaultVal);
    GetPrivateProfileStringA(section, key, defStr, buf, sizeof(buf), INI_PATH);
    return (float)atof(buf);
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
    g_ToggleKey      = GetPrivateProfileIntA("Settings", "iMenuToggleKey", VK_INSERT, INI_PATH);
    g_ShowMenu       = GetPrivateProfileIntA("Settings", "bOpenOnStartup", 1, INI_PATH) != 0;
    g_DrawCursor     = GetPrivateProfileIntA("Settings", "bDrawCursor", 1, INI_PATH) != 0;
    g_UIScale        = ReadIniFloat("Settings", "fUIScale", 1.0f);

    g_GodMode        = GetPrivateProfileIntA("Cheats", "bGodMode", 0, INI_PATH) != 0;
    g_InfiniteAmmo   = GetPrivateProfileIntA("Cheats", "bInfiniteAmmo", 0, INI_PATH) != 0;
    g_OneHitKill     = GetPrivateProfileIntA("Cheats", "bOneHitExecution", 0, INI_PATH) != 0;
    g_Invisible      = GetPrivateProfileIntA("Cheats", "bInvisible", 0, INI_PATH) != 0;
    g_Silence        = GetPrivateProfileIntA("Cheats", "bSilenceMode", 0, INI_PATH) != 0;
    g_BananaHammer   = GetPrivateProfileIntA("Cheats", "bBananaHammer", 0, INI_PATH) != 0;

    g_DisableAI      = GetPrivateProfileIntA("EngineMods", "bDisableAI", 0, INI_PATH) != 0;
    g_NoClipFly      = GetPrivateProfileIntA("EngineMods", "bNoClipFly", 0, INI_PATH) != 0;
    g_FreezeWorld    = GetPrivateProfileIntA("EngineMods", "bFreezeWorld", 0, INI_PATH) != 0;
    g_60FPS          = GetPrivateProfileIntA("EngineMods", "b60FPS", 1, INI_PATH) != 0;
    g_NoStaticFilter = GetPrivateProfileIntA("EngineMods", "bNoStaticFilter", 0, INI_PATH) != 0;
    g_GameSpeed      = ReadIniFloat("EngineMods", "fGameSpeed", 1.0f);
    g_FlySpeed       = ReadIniFloat("EngineMods", "fFlySpeed", 0.25f);
}

void SaveConfig() {
    WriteIniInt("Settings", "iMenuToggleKey", g_ToggleKey);
    WriteIniInt("Settings", "bOpenOnStartup", g_ShowMenu ? 1 : 0);
    WriteIniInt("Settings", "bDrawCursor", g_DrawCursor ? 1 : 0);
    WriteIniFloat("Settings", "fUIScale", g_UIScale);

    WriteIniInt("Cheats", "bGodMode", g_GodMode ? 1 : 0);
    WriteIniInt("Cheats", "bInfiniteAmmo", g_InfiniteAmmo ? 1 : 0);
    WriteIniInt("Cheats", "bOneHitExecution", g_OneHitKill ? 1 : 0);
    WriteIniInt("Cheats", "bInvisible", g_Invisible ? 1 : 0);
    WriteIniInt("Cheats", "bSilenceMode", g_Silence ? 1 : 0);
    WriteIniInt("Cheats", "bBananaHammer", g_BananaHammer ? 1 : 0);

    WriteIniInt("EngineMods", "bDisableAI", g_DisableAI ? 1 : 0);
    WriteIniInt("EngineMods", "bNoClipFly", g_NoClipFly ? 1 : 0);
    WriteIniInt("EngineMods", "bFreezeWorld", g_FreezeWorld ? 1 : 0);
    WriteIniInt("EngineMods", "b60FPS", g_60FPS ? 1 : 0);
    WriteIniInt("EngineMods", "bNoStaticFilter", g_NoStaticFilter ? 1 : 0);
    WriteIniFloat("EngineMods", "fGameSpeed", g_GameSpeed);
    WriteIniFloat("EngineMods", "fFlySpeed", g_FlySpeed);
}

// ==========================================
// WNDPROC HOOK
// ==========================================
LRESULT __stdcall hkWndProc(const HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    if (uMsg == WM_KEYDOWN && (wParam == (WPARAM)g_ToggleKey || wParam == VK_F4)) {
        g_ShowMenu = !g_ShowMenu;
        return 0;
    }

    if (g_ShowMenu && ImGui_ImplWin32_WndProcHandler(hWnd, uMsg, wParam, lParam)) {
        return true;
    }

    return CallWindowProc(oWndProc, hWnd, uMsg, wParam, lParam);
}

// ==========================================
// THEME: MONOCHROME HITAM PUTIH
// ==========================================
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

// ==========================================
// RENDER MENU GHOSTDEBUG
// ==========================================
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

    ImGui::SetCursorPos(ImVec2(topWidth + slantOffset + 12.0f, 14 * g_UIScale));
    ImGui::TextColored(ImVec4(0.80f, 0.80f, 0.80f, 1.0f), "%s", g_StatusText.c_str());

    ImGui::SetCursorPosY(headerHeight + 10.0f);

    float halfWidth = (winSize.x - 32.0f) * 0.5f;

    // KOLOM KIRI: CHEATS (INTERNAL ENGINE FLAGS)
    ImGui::BeginChild("LeftCol_Cheats", ImVec2(halfWidth, winSize.y - headerHeight - 22.0f), false);
    ImGui::TextColored(ImVec4(0.80f, 0.80f, 0.80f, 1.0f), "Cheats (Internal Flags)");
    ImGui::Separator();
    ImGui::Spacing();

    ImGui::Checkbox("Invincibility (God Mode)", &g_GodMode);
    ImGui::Checkbox("Infinite Ammunition", &g_InfiniteAmmo);
    ImGui::Checkbox("One Hit Kill (Super Punch)", &g_OneHitKill);
    ImGui::Checkbox("Invisibility (Hunters Blind)", &g_Invisible);
    ImGui::Checkbox("Silence Mode (Hunters Deaf)", &g_Silence);
    ImGui::Checkbox("BANANAHAMMER (Fun Mode)", &g_BananaHammer);

    ImGui::Spacing();
    if (ImGui::Button("Disable All Cheats", ImVec2(-1, 28 * g_UIScale))) {
        g_GodMode = g_InfiniteAmmo = g_OneHitKill = g_Invi
