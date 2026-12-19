// Claude's Performance Implants: a RED4ext plugin that shortens Cyberpunk 2077 save loads (F9 quickload and Load Game).
//
// Seven independent tweaks, each switchable in game (Mod Settings) or in config.ini:
//  1. Texture cutoff  - while a save is being restored, ordinary textures up to 1,048,576 texels may share heaps
//                       instead of each getting a dedicated allocation (stock cutoff 65,536). Stock returns at loading
//                       stage 14, or after 40 s.
//  2. Keep resources  - resource tokens the quickload exit would destroy get one extra reference, so the next load
//                       reuses them instead of reading and decoding them again. A load's pins are released at the end
//                       of the following load (at most two loads' worth alive): uses extra RAM.
//  3. Keep quest data - the same for quest phase resources (about 1,300 per load).
//  4. Skip load delay - the quickload script waits 0.3 s (a DelayEvent) before it starts the exit; that wait is set
//                       to 0. The plugin learns which script site it is at each quickload exit; nothing else changes.
//  5. Skip GI wait    - loading stage 10 no longer waits for global illumination to finish relighting; relighting
//                       completes behind the remaining loading screen.
//  6. Loader reserve  - optional, off by default: sets the engine's [ResourceLoaderThrottler]
//                       FloodMinNonLoadingThreads (threads kept free of flood loading) and makes the loader
//                       recompute its cached worker limits, so a change applies without a restart.
//  7. Short update    - sets the engine's [Session/Loading] UpdateBehindLoadingScreenDuration to 0.25 s (stock 2 s),
//                       the world update the session runs behind the loading screen before it lifts. Done in the
//                       plugin instead of an engine .ini so the mod is a single plugin folder.
//
// Every hook and patch site is located by a byte signature taken from the Steam 2.51 executable and checked before
// use; a site that does not match exactly once disables only the tweaks that need it. Hooks run before the original
// function with all argument registers preserved; code patches change at most two bytes and are re-read after each
// write. Engine state is written in two places only: the loader reserve (one config value and one cache flag) and
// the update window (one config value).

#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>

#include <RED4ext/Api/ApiVersion.hpp>
#include <RED4ext/Api/v1/EMainReason.hpp>
#include <RED4ext/Api/v1/PluginInfo.hpp>
#include <RED4ext/Api/v1/Runtime.hpp>
#include <RED4ext/Api/v1/Sdk.hpp>
#include <RED4ext/Api/v1/Version.hpp>
#include <RED4ext/Api/v1/FileVer-inl.hpp>
#include <RED4ext/Api/v1/SemVer-inl.hpp>
#include <RED4ext/CName.hpp>

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <unordered_set>
#include <vector>

#define CPI_VERSION_MAJOR 1
#define CPI_VERSION_MINOR 0
#define CPI_VERSION_PATCH 1

namespace
{
RED4ext::v1::PluginHandle g_handle = nullptr;
const RED4ext::v1::Sdk* g_sdk = nullptr;

template<typename... A> void Info(const char* fmt, A... a)
{
    if (g_sdk) g_sdk->logger->InfoF(g_handle, fmt, a...);
}
template<typename... A> void Warn(const char* fmt, A... a)
{
    if (g_sdk) g_sdk->logger->WarnF(g_handle, fmt, a...);
}

// ---------------------------------------------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------------------------------------------
struct Setting
{
    const char* key;
    const char* label;
    const char* description;
    std::atomic<bool> value;
};

Setting g_settings[] = {
    {"textureCutoff", "Shared texture heaps while loading",
     "While a save loads, ordinary textures may share memory heaps instead of each getting its own allocation. "
     "Texture quality is unchanged. Normal behaviour returns as soon as the load finishes.",
     true},
    {"keepResources", "Reuse resources between quickloads",
     "Keeps the game's loaded resources alive across a quickload so the next load does not read and decode them "
     "again. Uses extra RAM (about one load's worth of assets). Biggest single gain.",
     true},
    {"keepQuestData", "Reuse quest data between quickloads",
     "Keeps quest phase data alive across a quickload instead of destroying and rebuilding it.", true},
    {"skipLoadDelay", "Skip the 0.3 s quickload delay",
     "Removes the fixed 0.3 second wait the quickload script makes before it starts unloading the world.", true},
    {"skipGiWait", "Don't wait for lighting to settle",
     "The loading screen no longer waits for global illumination to finish relighting; it finishes behind the "
     "fade-in instead. Lighting may settle during the first moment after a load.",
     true},
    {"shortLoadingUpdate", "Shorter update behind the loading screen",
     "Sets the game's own UpdateBehindLoadingScreenDuration option to 0.25 s (stock 2 s): the world update that "
     "runs behind the loading screen at the end of a load finishes sooner. Never lengthens a shorter value set by "
     "another mod.",
     true},
};
// Loader reserve: 0 = leave FloodMinNonLoadingThreads as the game (or another mod's .ini) set it.
constexpr const char* kReserveKey = "loaderReserve";
constexpr int kReserveMax = 16;
std::atomic<int> g_reserve{0};

enum
{
    kTexture,
    kTokens,
    kQuest,
    kDelay,
    kGi,
    kUpdate,
    kSettingCount
};

bool On(int i)
{
    return g_settings[i].value.load(std::memory_order_relaxed);
}
void ApplyUpdateWindow();

std::wstring PluginDir()
{
    wchar_t path[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(g_handle, path, (DWORD)std::size(path));
    std::wstring s(path, n);
    auto p = s.find_last_of(L"\\/");
    return p == std::wstring::npos ? L"." : s.substr(0, p);
}

void ReadConfig()
{
    auto file = PluginDir() + L"\\config.ini";
    FILE* f = _wfopen(file.c_str(), L"r");
    if (!f)
    {
        Info("config.ini not found, all tweaks on");
        return;
    }
    char line[512];
    while (fgets(line, sizeof line, f))
    {
        char* hash = strpbrk(line, "#;");
        if (hash) *hash = 0;
        char* eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        auto trim = [](char* s) {
            while (*s == ' ' || *s == '\t') s++;
            char* e = s + strlen(s);
            while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
            return s;
        };
        char* k = trim(line);
        char* v = trim(eq + 1);
        if (!_stricmp(k, kReserveKey))
        {
            int n = atoi(v);
            g_reserve = n < 0 ? 0 : n > kReserveMax ? kReserveMax : n;
            continue;
        }
        bool val = !_stricmp(v, "true") || !_stricmp(v, "1") || !_stricmp(v, "on") || !_stricmp(v, "yes");
        for (auto& s : g_settings)
            if (!_stricmp(k, s.key)) s.value = val;
    }
    fclose(f);
}

// ---------------------------------------------------------------------------------------------------------------
// Mod Settings (optional, https://github.com/jackhumbert/mod_settings). Mirrors include/ModSettings/ModSettings.hpp
// (MIT, Copyright 2021 Jack Humbert); the dependency's CString is kept as zeroed bytes so no game string is owned.
// ---------------------------------------------------------------------------------------------------------------
namespace MS
{
union VariableType
{
    VariableType() : raw(0) {}
    uint64_t raw;
    bool b;
    uint32_t u32;
    int32_t i32;
    float f32;
    RED4ext::CName cname;
    const char* str;
};
using Callback = std::function<void(RED4ext::CName, RED4ext::CName, VariableType)>;
struct Dependency
{
    RED4ext::CName className;
    RED4ext::CName propertyName;
    alignas(8) uint8_t value[0x20]; // RED4ext::CString, empty
    void* variable;
};
struct Variable
{
    const char* modName;
    const char* className;
    const char* categoryName;
    const char* propertyName;
    RED4ext::CName type;
    const char* displayName;
    const char* description;
    uint32_t order;
    VariableType defaultValue;
    VariableType stepValue;
    VariableType minValue;
    VariableType maxValue;
    std::shared_ptr<Callback> callback;
    Dependency dependency;
};
Variable g_vars[kSettingCount + 1]; // Mod Settings keeps the pointers
} // namespace MS

void RegisterModSettings()
{
    auto file = PluginDir() + L"\\..\\mod_settings\\mod_settings.dll";
    HMODULE ms = GetModuleHandleW(L"mod_settings.dll");
    if (!ms && GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES) ms = LoadLibraryW(file.c_str());
    if (!ms)
    {
        Info("Mod Settings not installed: using config.ini only");
        return;
    }
    auto add = reinterpret_cast<void (*)(MS::Variable*)>(GetProcAddress(ms, "AddVariable"));
    if (!add)
    {
        Warn("Mod Settings has no AddVariable export: using config.ini only");
        return;
    }
    for (int i = 0; i < kSettingCount; i++)
    {
        auto& v = MS::g_vars[i];
        std::memset(&v.dependency, 0, sizeof v.dependency);
        v.modName = "Claude's Performance Implants";
        v.className = "ClaudesPerformanceImplants";
        v.categoryName = "";
        v.propertyName = g_settings[i].key;
        v.type = RED4ext::CName("Bool");
        v.displayName = g_settings[i].label;
        v.description = g_settings[i].description;
        v.order = (uint32_t)i;
        v.defaultValue.b = On(i);
        v.callback = std::make_shared<MS::Callback>([i](RED4ext::CName, RED4ext::CName, MS::VariableType value) {
            if (g_settings[i].value.exchange(value.b) != value.b)
                Info("%s %s", g_settings[i].key, value.b ? "on" : "off");
            if (i == kUpdate) ApplyUpdateWindow();
        });
        add(&v);
    }
    auto& v = MS::g_vars[kSettingCount];
    std::memset(&v.dependency, 0, sizeof v.dependency);
    v.modName = "Claude's Performance Implants";
    v.className = "ClaudesPerformanceImplants";
    v.categoryName = "";
    v.propertyName = kReserveKey;
    v.type = RED4ext::CName("Int32");
    v.displayName = "Loader reserve (0 = game default)";
    v.description = "How many CPU threads the game keeps free of background loading while a save loads "
                    "(FloodMinNonLoadingThreads). 0 leaves the game's value alone. The best value depends on your CPU: "
                    "experimental: it showed no reliable gain on the 4-core / 8-thread test CPU. Applies from the next load.";
    v.order = (uint32_t)kSettingCount;
    v.defaultValue.i32 = g_reserve.load();
    v.stepValue.i32 = 1;
    v.minValue.i32 = 0;
    v.maxValue.i32 = kReserveMax;
    v.callback = std::make_shared<MS::Callback>([](RED4ext::CName, RED4ext::CName, MS::VariableType value) {
        int n = value.i32 < 0 ? 0 : value.i32 > kReserveMax ? kReserveMax : value.i32;
        if (g_reserve.exchange(n) != n) Info("%s %d", kReserveKey, n);
    });
    add(&v);
    Info("Registered %d settings with Mod Settings", (int)kSettingCount + 1);
}

// ---------------------------------------------------------------------------------------------------------------
// Signatures
// ---------------------------------------------------------------------------------------------------------------
uint8_t* g_base = nullptr;
uint8_t* g_text = nullptr;
size_t g_textSize = 0;

struct Signature
{
    const char* name;
    uint32_t rva; // where it is in the tested Steam 2.51 build (fast path)
    const char* pattern;
};

// Taken from Cyberpunk2077.exe SHA-256 D9E56707...D299B2 (Steam 2.51), relative operands wildcarded.
const Signature kSigs[] = {
    {"SessionRestoreStartCall", 0x36E2CB0, "E8 ?? ?? ?? ?? 48 8D 4D E7 E8 ?? ?? ?? ?? 48 8D 4D 9F E8 ??"},
    {"QuestPhasePostLoadLea", 0x2D50E83, "48 8D 05 ?? ?? ?? ?? 89 5D 10 BA 30 00 00 00 48"},
    {"LoadingStageUpdate", 0x36EAF70, "48 89 54 24 10 55 53 56 57 41 55 48 8D AC 24 C0"},
    {"TokenRelease", 0x2C7470,
     "40 53 48 83 EC 30 48 8B D9 E8 ?? ?? ?? ?? 84 C0 0F 84 ?? ?? ?? ?? 48 8B 1B 48 85 DB 0F 84 ?? ?? ?? ?? 8B 43"},
    {"SessionExit", 0x36F2CD0,
     "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 30 48 8D 05 ?? ?? ?? ?? 48 8B F9 48 89 01 48 8B 89 A8"},
    {"SessionInitJob", 0x36E71A0, "48 89 5C 24 08 57 48 83 EC 50 4C 8B 4A 20 4C 8B"},
    {"FrameTick", 0xE2F330, "48 89 5C 24 10 4C 89 44 24 18 55 56 57 41 54 41 55 41 56 41 57 48 8D AC 24 20 F6 FF"},
    {"QuestPhaseDtor", 0x2C58540,
     "48 89 5C 24 08 57 48 83 EC 20 48 8D 05 ?? ?? ?? ?? 48 8B F9 48 89 01 8B DA 48 83 C1 60 E8 ?? ?? ?? ?? 48 8D 4F "
     "50 E8 ?? ?? ?? ?? 48 8D 05 ?? ?? ?? ?? 48 8D"},
    {"TextureCutoff", 0x38F3175, "81 F9 00 00 01 00 89 5C 24 58 7E ?? 44 89 74 24"},
    {"GiRelitCheck", 0x3494BE7, "83 BA 18 01 00 00 05 72 ?? 48 83 C0 08 48 3B C1"},
    {"DelayEventCompare", 0x1FA8AE5, "F3 0F 10 45 77 0F 2F C6 0F 87 ?? ?? ?? ?? 48 8B"},
    {"LoaderLimits", 0x392C70, "48 83 EC 08 80 79 18 00 4C 8B D1 44 8B DA 0F 85"},
    {"LoadingUpdateCompare", 0x36ECE1D, "F2 0F 5C 83 00 03 00 00 F2 0F 5A C0 0F 2F 05 ??"},
};
enum
{
    sRestoreCall,
    sQuestLea,
    sStage,
    sTokenRelease,
    sExit,
    sInitJob,
    sFrame,
    sQuestDtor,
    sTexture,
    sGi,
    sDelay,
    sLimits,
    sUpdate,
    kSigCount
};
uint8_t* g_site[kSigCount] = {};

std::vector<int> Parse(const char* p)
{
    std::vector<int> out;
    while (*p)
    {
        if (*p == ' ')
        {
            p++;
            continue;
        }
        if (p[0] == '?')
        {
            out.push_back(-1);
            p += 2;
            continue;
        }
        out.push_back((int)strtoul(std::string(p, 2).c_str(), nullptr, 16));
        p += 2;
    }
    return out;
}

bool MatchAt(const uint8_t* at, const std::vector<int>& pat)
{
    for (size_t i = 0; i < pat.size(); i++)
        if (pat[i] >= 0 && at[i] != (uint8_t)pat[i]) return false;
    return true;
}

uint8_t* Find(const Signature& s)
{
    auto pat = Parse(s.pattern);
    uint8_t* fast = g_base + s.rva;
    if (fast >= g_text && fast + pat.size() <= g_text + g_textSize && MatchAt(fast, pat)) return fast;
    // Not where the tested build has it: scan .text and accept only a unique match.
    uint8_t* found = nullptr;
    int count = 0;
    const uint8_t first = (uint8_t)pat[0];
    for (uint8_t* p = g_text; p + pat.size() <= g_text + g_textSize; p++)
    {
        p = (uint8_t*)memchr(p, first, (g_text + g_textSize) - p);
        if (!p || p + pat.size() > g_text + g_textSize) break;
        if (MatchAt(p, pat))
        {
            found = p;
            if (++count > 1) break;
        }
    }
    if (count == 1)
    {
        Info("%s found by scan at +0x%llX", s.name, (unsigned long long)(found - g_base));
        return found;
    }
    Warn("%s not found (%d matches): tweaks that need it are disabled", s.name, count);
    return nullptr;
}

uint8_t* Rel32(uint8_t* insn, int dispOffset, int length)
{
    return insn + length + *reinterpret_cast<int32_t*>(insn + dispOffset);
}

bool LocateText()
{
    g_base = reinterpret_cast<uint8_t*>(GetModuleHandleW(nullptr));
    auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(g_base);
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(g_base + dos->e_lfanew);
    auto sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++)
        if (!memcmp(sec->Name, ".text", 6))
        {
            g_text = g_base + sec->VirtualAddress;
            g_textSize = sec->Misc.VirtualSize;
            return true;
        }
    return false;
}

// Resolved targets
uint8_t* g_restoreStart = nullptr;
uint8_t* g_questPostLoad = nullptr;
void* g_questVtable = nullptr;
uint8_t* g_delayJaTarget = nullptr;

void WriteCode(uint8_t* dst, const uint8_t* src, size_t n)
{
    DWORD old;
    VirtualProtect(dst, n, PAGE_EXECUTE_READWRITE, &old);
    memcpy(dst, src, n);
    VirtualProtect(dst, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), dst, n);
}

// ---------------------------------------------------------------------------------------------------------------
// Hook thunks: run a handler(rcx, rdx, r8, r9) before the original function, preserving every argument register
// (including xmm0-3) and the stack, then jump to RED4ext's trampoline. Handlers cannot change arguments.
// ---------------------------------------------------------------------------------------------------------------
using Handler = void (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t);
uint8_t* g_code = nullptr;
size_t g_codeUsed = 0;

struct Emitter
{
    std::vector<uint8_t> b;
    void bytes(std::initializer_list<uint8_t> x) { b.insert(b.end(), x); }
    void u64(uint64_t v)
    {
        for (int i = 0; i < 8; i++) b.push_back((uint8_t)(v >> (8 * i)));
    }
};

uint8_t* Commit(const Emitter& e)
{
    if (!g_code) return nullptr;
    size_t at = (g_codeUsed + 15) & ~size_t(15);
    if (at + e.b.size() > 4096) return nullptr;
    memcpy(g_code + at, e.b.data(), e.b.size());
    g_codeUsed = at + e.b.size();
    return g_code + at;
}

uint8_t* EntryThunk(Handler h, void** original)
{
    Emitter e;
    e.bytes({0x51, 0x52, 0x41, 0x50, 0x41, 0x51});       // push rcx, rdx, r8, r9
    e.bytes({0x48, 0x83, 0xEC, 0x68});                   // sub rsp, 0x68 (16-byte aligned at the call)
    e.bytes({0xF3, 0x0F, 0x7F, 0x44, 0x24, 0x20});       // movdqu [rsp+0x20], xmm0
    e.bytes({0xF3, 0x0F, 0x7F, 0x4C, 0x24, 0x30});       // movdqu [rsp+0x30], xmm1
    e.bytes({0xF3, 0x0F, 0x7F, 0x54, 0x24, 0x40});       // movdqu [rsp+0x40], xmm2
    e.bytes({0xF3, 0x0F, 0x7F, 0x5C, 0x24, 0x50});       // movdqu [rsp+0x50], xmm3
    e.bytes({0x48, 0xB8});                               // mov rax, handler
    e.u64((uint64_t)h);
    e.bytes({0xFF, 0xD0});                               // call rax
    e.bytes({0xF3, 0x0F, 0x6F, 0x44, 0x24, 0x20});       // movdqu xmm0, [rsp+0x20]
    e.bytes({0xF3, 0x0F, 0x6F, 0x4C, 0x24, 0x30});       // movdqu xmm1, [rsp+0x30]
    e.bytes({0xF3, 0x0F, 0x6F, 0x54, 0x24, 0x40});       // movdqu xmm2, [rsp+0x40]
    e.bytes({0xF3, 0x0F, 0x6F, 0x5C, 0x24, 0x50});       // movdqu xmm3, [rsp+0x50]
    e.bytes({0x48, 0x83, 0xC4, 0x68});                   // add rsp, 0x68
    e.bytes({0x41, 0x59, 0x41, 0x58, 0x5A, 0x59});       // pop r9, r8, rdx, rcx
    e.bytes({0x48, 0xB8});                               // mov rax, &original
    e.u64((uint64_t)original);
    e.bytes({0xFF, 0x20});                               // jmp [rax]
    return Commit(e);
}

bool Hook(uint8_t* target, Handler h, void** original, const char* name)
{
    if (!target) return false;
    auto thunk = EntryThunk(h, original);
    if (!thunk || !g_sdk->hooking->Attach(g_handle, target, thunk, original) || !*original)
    {
        Warn("Could not hook %s", name);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
// Shared state
// ---------------------------------------------------------------------------------------------------------------
using ReleaseFn = void (*)(void* handle);
void* g_origRestore = nullptr;
void* g_origStage = nullptr;
void* g_origRelease = nullptr;
void* g_origExit = nullptr;
void* g_origInit = nullptr;
void* g_origFrame = nullptr;
void* g_origQuest = nullptr;
void* g_origLimits = nullptr;

thread_local bool t_ownRelease = false;
void EngineRelease(void* handle)
{
    reinterpret_cast<ReleaseFn>(g_origRelease)(handle);
}

bool g_has[kSettingCount] = {};
SRWLOCK g_patchLock = SRWLOCK_INIT;

// ---- 1. texture cutoff -------------------------------------------------------------------------------------------
std::atomic<bool> g_texActive{false};
ULONGLONG g_texSince = 0;
bool TexSet(bool on)
{
    uint8_t* site = g_site[sTexture];
    const uint8_t want = on ? 16 : 1, other = on ? 1 : 16;
    AcquireSRWLockExclusive(&g_patchLock);
    bool ok = site[4] == want;
    if (!ok && site[4] == other)
    {
        WriteCode(site + 4, &want, 1);
        ok = site[4] == want && *reinterpret_cast<uint32_t*>(site + 2) == (uint32_t(want) << 16);
    }
    ReleaseSRWLockExclusive(&g_patchLock);
    if (!ok)
    {
        Warn("Texture cutoff bytes changed unexpectedly: tweak disabled");
        g_has[kTexture] = false;
    }
    return ok;
}

// ---- 5. GI wait ----------------------------------------------------------------------------------------------------
uint8_t g_giOrig[2] = {};
std::atomic<bool> g_giOpen{false};
void GiSet(bool open)
{
    uint8_t* at = g_site[sGi] + 7;
    const uint8_t nops[2] = {0x90, 0x90};
    AcquireSRWLockExclusive(&g_patchLock);
    if (g_giOpen != open)
    {
        const uint8_t* expect = open ? g_giOrig : nops;
        if (!memcmp(at, expect, 2))
        {
            WriteCode(at, open ? nops : g_giOrig, 2);
            g_giOpen = open;
        }
        else
        {
            Warn("GI check bytes changed unexpectedly: tweak disabled");
            g_has[kGi] = false;
        }
    }
    ReleaseSRWLockExclusive(&g_patchLock);
}

// ---- 2. resource tokens (the release filter runs on every thread) ---------------------------------------------------
constexpr int kTokenMax = 400000, kTokenBatch = 256;
void** g_tokens = nullptr;           // pairs {token, refcount*}
std::atomic<int> g_tokOpen{0};       // exit window: session exit until the next load's init job
std::atomic<int> g_tokUsed{0};
std::atomic<int> g_tokKeep{0};
std::atomic<long long> g_tokPinned{0}, g_tokFull{0};
int g_tokNext = 0, g_tokOldEnd = 0;  // main thread only
bool g_tokDraining = false, g_tokHold = true;

void OnTokenRelease(uintptr_t rcx, uintptr_t, uintptr_t, uintptr_t)
{
    if (!g_tokOpen.load(std::memory_order_relaxed) || t_ownRelease || !g_tokKeep.load(std::memory_order_relaxed))
        return;
    auto h = reinterpret_cast<void**>(rcx);
    void* token = h[0];
    auto rb = reinterpret_cast<volatile LONG*>(h[1]);
    if (!token || !rb || *rb != 1) return; // only the last strong reference
    int i = g_tokUsed.fetch_add(1);
    if (i >= kTokenMax)
    {
        g_tokUsed.fetch_sub(1);
        g_tokFull++;
        return;
    }
    InterlockedIncrement(rb);
    g_tokens[2 * i] = token;
    g_tokens[2 * i + 1] = (void*)rb;
    g_tokPinned++;
}

int TokReleaseSlots(int limit)
{
    int n = 0;
    t_ownRelease = true;
    while (g_tokNext < g_tokOldEnd && n < limit)
    {
        EngineRelease(&g_tokens[2 * g_tokNext]);
        g_tokNext++;
        n++;
    }
    t_ownRelease = false;
    if (g_tokNext >= g_tokOldEnd)
    {
        int used = g_tokUsed.load(), keep = used - g_tokOldEnd;
        if (keep > 0 && g_tokOldEnd > 0)
            memmove(g_tokens, g_tokens + 2 * g_tokOldEnd, sizeof(void*) * 2 * keep);
        g_tokUsed = keep;
        g_tokNext = g_tokOldEnd = 0;
        g_tokDraining = false;
    }
    return n;
}

// ---- 3. quest phase data -----------------------------------------------------------------------------------------
constexpr int kQuestMax = 30000;
SRWLOCK g_questLock = SRWLOCK_INIT;
std::unordered_set<void*> g_questIndex;
std::vector<void*> g_questHandles; // pairs {token, refcount*}
std::atomic<long long> g_questPinned{0}, g_questHits{0};

void OnQuestPostLoad(uintptr_t rcx, uintptr_t, uintptr_t, uintptr_t)
{
    if (!g_has[kQuest] || !On(kQuest)) return;
    auto job = reinterpret_cast<uint8_t*>(rcx);
    void* token = *reinterpret_cast<void**>(job + 0x18);
    auto rb = *reinterpret_cast<volatile LONG**>(job + 0x20);
    if (!token || !rb) return;
    AcquireSRWLockExclusive(&g_questLock);
    if (g_questIndex.count(token))
        g_questHits++;
    else
    {
        void* res = *reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(token) + 0x28);
        if (res && *reinterpret_cast<void**>(res) == g_questVtable && *rb != 0 &&
            (int)g_questIndex.size() < kQuestMax)
        {
            InterlockedIncrement(rb);
            g_questIndex.insert(token);
            g_questHandles.push_back(token);
            g_questHandles.push_back((void*)rb);
            g_questPinned++;
        }
    }
    ReleaseSRWLockExclusive(&g_questLock);
}

void QuestReleaseAll()
{
    AcquireSRWLockExclusive(&g_questLock);
    std::vector<void*> handles;
    handles.swap(g_questHandles);
    g_questIndex.clear();
    ReleaseSRWLockExclusive(&g_questLock);
    t_ownRelease = true;
    for (size_t i = 0; i + 1 < handles.size(); i += 2) EngineRelease(&handles[i]);
    t_ownRelease = false;
    if (!handles.empty()) Info("Released %d quest pins", (int)(handles.size() / 2));
}

// ---- 4. quickload delay ------------------------------------------------------------------------------------------
SRWLOCK g_delayLock = SRWLOCK_INIT;
struct DelaySeen
{
    ULONGLONG at;
    void* site;
};
DelaySeen g_delayRing[64];
int g_delayCount = 0;
std::unordered_set<void*> g_delaySites;
std::atomic<long long> g_delayZeroed{0};

void __fastcall OnDelayCompare(uint8_t* rbp, void** rdi)
{
    float* slot = reinterpret_cast<float*>(rbp + 0x77);
    if (std::fabs(*slot - 0.3f) > 1e-6f) return;
    void* site = *rdi; // the calling script's code pointer
    AcquireSRWLockExclusive(&g_delayLock);
    g_delayRing[g_delayCount++ % 64] = {GetTickCount64(), site};
    bool zero = On(kDelay) && g_delaySites.count(site);
    ReleaseSRWLockExclusive(&g_delayLock);
    if (zero)
    {
        *slot = 0.0f;
        g_delayZeroed++;
    }
}

void DelayLearnAtExit()
{
    // Learn a site only when exactly one script site made 0.3 s calls in the 0.7 s before the exit (true for every
    // tested quickload), so an unrelated gameplay delay is never shortened.
    AcquireSRWLockExclusive(&g_delayLock);
    ULONGLONG now = GetTickCount64();
    void* only = nullptr;
    int distinct = 0;
    for (int i = 0; i < std::min(g_delayCount, 64); i++)
        if (now - g_delayRing[i].at <= 700 && g_delayRing[i].site != only)
        {
            if (!only)
            {
                only = g_delayRing[i].site;
                distinct = 1;
            }
            else
                distinct = 2;
        }
    if (distinct == 1 && g_delaySites.insert(only).second) Info("Learned the quickload delay site");
    g_delayCount = 0;
    ReleaseSRWLockExclusive(&g_delayLock);
}

uint8_t* DelayStub(uint8_t* site, uint8_t* jaTarget)
{
    Emitter e;
    e.bytes({0x50, 0x51, 0x52, 0x41, 0x50, 0x41, 0x51, 0x41, 0x52, 0x41, 0x53}); // push rax rcx rdx r8 r9 r10 r11
    e.bytes({0x53, 0x48, 0x89, 0xE3});                                          // push rbx; mov rbx, rsp
    e.bytes({0x48, 0x83, 0xE4, 0xF0});                                          // and rsp, -16
    e.bytes({0x48, 0x81, 0xEC, 0x80, 0x00, 0x00, 0x00});                        // sub rsp, 0x80
    for (uint8_t m : {uint8_t(0x44), uint8_t(0x4C), uint8_t(0x54), uint8_t(0x5C), uint8_t(0x64), uint8_t(0x6C)}) // movdqu [rsp+0x20..0x70], xmm0-5
        e.bytes({0xF3, 0x0F, 0x7F, m, 0x24, uint8_t(0x20 + ((m - 0x44) / 8) * 0x10)});
    e.bytes({0x48, 0x89, 0xE9});                                                // mov rcx, rbp
    e.bytes({0x48, 0x89, 0xFA});                                                // mov rdx, rdi
    e.bytes({0x48, 0xB8});
    e.u64((uint64_t)&OnDelayCompare);                                           // mov rax, handler
    e.bytes({0xFF, 0xD0});                                                      // call rax
    for (uint8_t m : {uint8_t(0x44), uint8_t(0x4C), uint8_t(0x54), uint8_t(0x5C), uint8_t(0x64), uint8_t(0x6C)}) // movdqu xmm0-5, [rsp+..]
        e.bytes({0xF3, 0x0F, 0x6F, m, 0x24, uint8_t(0x20 + ((m - 0x44) / 8) * 0x10)});
    e.bytes({0x48, 0x89, 0xDC, 0x5B});                                          // mov rsp, rbx; pop rbx
    e.bytes({0x41, 0x5B, 0x41, 0x5A, 0x41, 0x59, 0x41, 0x58, 0x5A, 0x59, 0x58}); // pop r11 r10 r9 r8 rdx rcx rax
    e.bytes({0xF3, 0x0F, 0x10, 0x45, 0x77});                                    // movss xmm0, [rbp+0x77]  (original)
    e.bytes({0x0F, 0x2F, 0xC6});                                                // comiss xmm0, xmm6       (original)
    e.bytes({0x0F, 0x86, 0x0E, 0x00, 0x00, 0x00});                              // jbe +14
    e.bytes({0xFF, 0x25, 0, 0, 0, 0});
    e.u64((uint64_t)jaTarget);                                                  // ja target (original)
    e.bytes({0xFF, 0x25, 0, 0, 0, 0});
    e.u64((uint64_t)(site + 14));                                               // back after the 14 replaced bytes
    return Commit(e);
}

bool InstallDelay()
{
    uint8_t* site = g_site[sDelay];
    auto stub = DelayStub(site, g_delayJaTarget);
    if (!stub) return false;
    uint8_t jmp[14] = {0xFF, 0x25, 0, 0, 0, 0};
    uint64_t to = (uint64_t)stub;
    memcpy(jmp + 6, &to, 8);
    WriteCode(site, jmp, sizeof jmp);
    return !memcmp(site, jmp, sizeof jmp);
}

// ---- 6. loader reserve -------------------------------------------------------------------------------------------
// The resource loader works out its per-mode worker limits once (scheduler threads minus the reserve) and caches
// them behind a flag at +0x18 of the limits block passed in rcx. The handler sets the reserve and clears the flag, so
// the original function recomputes the limits on this call. Until the setting is first used, nothing is touched.
int32_t* g_floodReserve = nullptr; // the engine's FloodMinNonLoadingThreads value
int32_t g_floodGame = 0;           // its value before the plugin changed it
std::atomic<bool> g_floodTouched{false};
std::atomic<int> g_floodLogged{-1};
SRWLOCK g_floodLock = SRWLOCK_INIT;

bool ResolveFloodReserve(uint8_t* fn)
{
    // fn+0x9C: mov eax, [rip+disp32] reads the value; the config variable keeps its name pointer 0x28 bytes before it.
    uint8_t* insn = fn + 0x9C;
    if (insn[0] != 0x8B || insn[1] != 0x05) return false;
    auto value = reinterpret_cast<int32_t*>(Rel32(insn, 2, 6));
    auto name = *reinterpret_cast<const char**>(reinterpret_cast<uint8_t*>(value) - 0x28);
    if (IsBadReadPtr(name, 26) || strcmp(name, "FloodMinNonLoadingThreads") != 0) return false;
    g_floodReserve = value;
    return true;
}

void OnLoaderLimits(uintptr_t rcx, uintptr_t, uintptr_t, uintptr_t)
{
    int want = g_reserve.load(std::memory_order_relaxed);
    if (!g_floodTouched.load(std::memory_order_acquire))
    {
        if (want <= 0) return;
        AcquireSRWLockExclusive(&g_floodLock);
        if (!g_floodTouched.load())
        {
            g_floodGame = *g_floodReserve;
            g_floodTouched.store(true, std::memory_order_release);
        }
        ReleaseSRWLockExclusive(&g_floodLock);
    }
    int32_t value = want > 0 ? want : g_floodGame;
    if (*g_floodReserve != value) *g_floodReserve = value;
    reinterpret_cast<uint8_t*>(rcx)[0x18] = 0;
    if (g_floodLogged.exchange(value) != value)
        Info("Loader reserve %d (%s; the game's own value is %d)", value, want > 0 ? "setting" : "game value",
             g_floodGame);
}

// ---- 7. update window behind the loading screen -----------------------------------------------------------------
// The session compares the time it has spent updating behind the loading screen with the float config value
// [Session/Loading] UpdateBehindLoadingScreenDuration at every check, so a write takes effect at once. A value the
// plugin did not write came from the game or an .ini: it becomes the "off" value, and the plugin never lengthens it.
constexpr float kUpdateWindow = 0.25f;
float* g_updateWindow = nullptr;
float g_updateGame = 0;                  // the game's (or an .ini's) value
std::atomic<float> g_updateWritten{-1}; // what the plugin last wrote; -1 = nothing yet
SRWLOCK g_updateLock = SRWLOCK_INIT;

bool ResolveUpdateWindow(uint8_t* site)
{
    // site+0xC: comiss xmm0, [rip+disp32]; the config variable keeps its name pointer 0x28 bytes before the value.
    uint8_t* insn = site + 0xC;
    if (insn[0] != 0x0F || insn[1] != 0x2F || insn[2] != 0x05) return false;
    auto value = reinterpret_cast<float*>(Rel32(insn, 3, 7));
    auto name = *reinterpret_cast<const char**>(reinterpret_cast<uint8_t*>(value) - 0x28);
    if (IsBadReadPtr(name, 34) || strcmp(name, "UpdateBehindLoadingScreenDuration") != 0) return false;
    g_updateWindow = value;
    return true;
}

void ApplyUpdateWindow()
{
    if (!g_updateWindow) return;
    AcquireSRWLockExclusive(&g_updateLock);
    float cur = *g_updateWindow;
    if (cur != g_updateWritten.load()) g_updateGame = cur;
    float want = On(kUpdate) && kUpdateWindow < g_updateGame ? kUpdateWindow : g_updateGame;
    if (cur != want) *g_updateWindow = want;
    if (g_updateWritten.exchange(want) != want)
        Info("Loading-screen update window %.2f s (the game's own value is %.2f s)", want, g_updateGame);
    ReleaseSRWLockExclusive(&g_updateLock);
}

// ---------------------------------------------------------------------------------------------------------------
// Hook handlers
// ---------------------------------------------------------------------------------------------------------------
std::atomic<int> g_loads{0};

void OnRestoreStart(uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
    if (g_has[kTexture] && On(kTexture) && !g_texActive && TexSet(true))
    {
        g_texActive = true;
        g_texSince = GetTickCount64();
    }
}

void OnStage(uintptr_t rcx, uintptr_t, uintptr_t, uintptr_t)
{
    int state = *reinterpret_cast<int32_t*>(rcx + 0x124);
    // re-applied if an .ini (read after the plugin loads) or anything else changed the value
    if (g_has[kUpdate] && *g_updateWindow != g_updateWritten.load(std::memory_order_relaxed)) ApplyUpdateWindow();
    if (g_texActive && (state == 14 || GetTickCount64() - g_texSince > 40000))
    {
        TexSet(false);
        g_texActive = false;
    }
    if (g_giOpen && state > 10 && state <= 24) GiSet(false);
    if (g_has[kTokens] && !g_tokDraining && state == 15 && !g_tokOpen)
    {
        if (!g_tokHold) g_tokOldEnd = g_tokUsed.load();
        if (g_tokOldEnd > g_tokNext) g_tokDraining = true;
    }
}

void OnExit(uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
    g_loads++;
    // quest pins first, while the token window is still closed
    if (g_has[kQuest] && !On(kQuest)) QuestReleaseAll();
    if (g_has[kDelay]) DelayLearnAtExit();
    if (g_has[kTokens])
    {
        if (g_tokOldEnd > g_tokNext) TokReleaseSlots(kTokenMax);
        g_tokHold = On(kTokens);
        if (!g_tokHold && g_tokUsed.load() > 0)
        {
            g_tokOldEnd = g_tokUsed.load();
            TokReleaseSlots(kTokenMax);
        }
        if (g_tokHold) g_tokOldEnd = g_tokUsed.load();
        g_tokDraining = false;
        g_tokKeep = On(kTokens) ? 1 : 0;
        g_tokOpen = 1;
    }
    if (g_has[kGi] && On(kGi)) GiSet(true);
}

void OnInitJob(uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
    g_tokOpen = 0;
}

void OnFrame(uintptr_t, uintptr_t, uintptr_t, uintptr_t)
{
    if (g_tokDraining) TokReleaseSlots(kTokenBatch);
    if (g_texActive && GetTickCount64() - g_texSince > 40000)
    {
        TexSet(false);
        g_texActive = false;
    }
}

void OnTokenReleaseEntry(uintptr_t a, uintptr_t b, uintptr_t c, uintptr_t d)
{
    OnTokenRelease(a, b, c, d);
}

// ---------------------------------------------------------------------------------------------------------------
// Setup
// ---------------------------------------------------------------------------------------------------------------
void Install()
{
    if (!LocateText())
    {
        Warn("No .text section: nothing installed");
        return;
    }
    for (int i = 0; i < kSigCount; i++) g_site[i] = Find(kSigs[i]);

    if (g_site[sRestoreCall]) g_restoreStart = Rel32(g_site[sRestoreCall], 1, 5);
    if (g_site[sQuestLea]) g_questPostLoad = Rel32(g_site[sQuestLea], 3, 7);
    if (g_site[sQuestDtor])
    {
        auto vt = reinterpret_cast<void**>(Rel32(g_site[sQuestDtor] + 10, 3, 7));
        if (vt[3] == g_site[sQuestDtor]) g_questVtable = vt;
        else Warn("Quest phase vtable check failed");
    }
    if (g_site[sDelay]) g_delayJaTarget = Rel32(g_site[sDelay] + 8, 2, 6);
    if (g_site[sGi]) memcpy(g_giOrig, g_site[sGi] + 7, 2);
    bool reserve = g_site[sLimits] && ResolveFloodReserve(g_site[sLimits]);
    if (g_site[sLimits] && !reserve) Warn("FloodMinNonLoadingThreads check failed: loader reserve disabled");
    g_has[kUpdate] = g_site[sUpdate] && ResolveUpdateWindow(g_site[sUpdate]);
    if (g_site[sUpdate] && !g_has[kUpdate]) Warn("UpdateBehindLoadingScreenDuration check failed: update window disabled");

    g_code = reinterpret_cast<uint8_t*>(VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));

    // Which tweaks have every site they need
    g_has[kTexture] = g_restoreStart && g_site[sStage] && g_site[sTexture] &&
                      (g_site[sTexture][4] == 1 || g_site[sTexture][4] == 16);
    g_has[kTokens] = g_site[sTokenRelease] && g_site[sExit] && g_site[sInitJob] && g_site[sStage] && g_site[sFrame];
    g_has[kQuest] = g_questPostLoad && g_questVtable && g_site[sExit] && g_site[sTokenRelease];
    g_has[kDelay] = g_site[sDelay] && g_site[sExit];
    g_has[kGi] = g_site[sGi] && g_site[sExit] && g_site[sStage];

    if (g_has[kTokens])
    {
        g_tokens = reinterpret_cast<void**>(
            VirtualAlloc(nullptr, sizeof(void*) * 2 * kTokenMax, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (!g_tokens) g_has[kTokens] = false;
    }

    // Shared hooks first; a tweak whose hook fails is switched off
    bool stage = Hook(g_site[sStage], OnStage, &g_origStage, "LoadingStageUpdate");
    bool exitHook = Hook(g_site[sExit], OnExit, &g_origExit, "SessionExit");
    bool release = (g_has[kTokens] || g_has[kQuest]) &&
                   Hook(g_site[sTokenRelease], OnTokenReleaseEntry, &g_origRelease, "TokenRelease");
    if (!stage) g_has[kTexture] = g_has[kTokens] = g_has[kGi] = false;
    if (!exitHook) g_has[kTokens] = g_has[kQuest] = g_has[kDelay] = g_has[kGi] = false;
    if (!release) g_has[kTokens] = g_has[kQuest] = false;
    if (g_has[kTexture] && !Hook(g_restoreStart, OnRestoreStart, &g_origRestore, "SessionRestoreStart"))
        g_has[kTexture] = false;
    bool frame = (g_has[kTokens] || g_has[kTexture]) && Hook(g_site[sFrame], OnFrame, &g_origFrame, "FrameTick");
    if (g_has[kTokens] && !(frame && Hook(g_site[sInitJob], OnInitJob, &g_origInit, "SessionInitJob")))
        g_has[kTokens] = false;
    if (g_has[kQuest] && !Hook(g_questPostLoad, OnQuestPostLoad, &g_origQuest, "QuestPhasePostLoad"))
        g_has[kQuest] = false;
    if (reserve && !Hook(g_site[sLimits], OnLoaderLimits, &g_origLimits, "LoaderLimits")) reserve = false;

    // The delay stub lives in the same page as the thunks: build it before the page becomes read-only.
    if (g_has[kDelay] && !InstallDelay())
    {
        Warn("Could not patch the delay compare");
        g_has[kDelay] = false;
    }
    DWORD old;
    if (g_code) VirtualProtect(g_code, 4096, PAGE_EXECUTE_READ, &old);

    if (g_has[kTexture] && g_site[sTexture][4] != 1) TexSet(false);
    ApplyUpdateWindow();
    Info("Tweaks available: texture %d, resources %d, quest %d, delay %d, GI %d, update window %d, loader reserve %d",
         g_has[kTexture], g_has[kTokens], g_has[kQuest], g_has[kDelay], g_has[kGi], g_has[kUpdate], reserve);
}
} // namespace

RED4EXT_C_EXPORT bool RED4EXT_CALL Main(RED4ext::v1::PluginHandle aHandle, RED4ext::v1::EMainReason aReason,
                                        const RED4ext::v1::Sdk* aSdk)
{
    if (aReason == RED4ext::v1::EMainReason::Load)
    {
        g_handle = aHandle;
        g_sdk = aSdk;
        Info("Claude's Performance Implants %d.%d.%d", CPI_VERSION_MAJOR, CPI_VERSION_MINOR, CPI_VERSION_PATCH);
        ReadConfig();
        Install();
        RegisterModSettings();
        for (auto& s : g_settings) Info("  %s = %s", s.key, s.value.load() ? "on" : "off");
        Info("  %s = %d", kReserveKey, g_reserve.load());
    }
    else if (aReason == RED4ext::v1::EMainReason::Unload)
    {
        if (g_texActive) TexSet(false);
        if (g_giOpen) GiSet(false);
        Info("Unloaded after %d session exits; resource pins %lld, quest pins %lld, delays skipped %lld",
             g_loads.load(), g_tokPinned.load(), g_questPinned.load(), g_delayZeroed.load());
    }
    return true;
}

RED4EXT_C_EXPORT void RED4EXT_CALL Query(RED4ext::v1::PluginInfo* aInfo)
{
    aInfo->name = L"Claudes Performance Implants";
    aInfo->author = L"Cakeofdestiny";
    aInfo->version = RED4EXT_V1_SEMVER(CPI_VERSION_MAJOR, CPI_VERSION_MINOR, CPI_VERSION_PATCH);
    // Version independent on purpose: every site is checked by signature at load, and anything that does not match
    // is left alone, so an unknown game build degrades to "no tweaks" instead of being refused.
    aInfo->runtime = RED4EXT_V1_RUNTIME_VERSION_INDEPENDENT;
    aInfo->sdk = RED4EXT_V1_SDK_VERSION_CURRENT;
}

RED4EXT_C_EXPORT uint32_t RED4EXT_CALL Supports()
{
    return RED4EXT_API_VERSION_1;
}
