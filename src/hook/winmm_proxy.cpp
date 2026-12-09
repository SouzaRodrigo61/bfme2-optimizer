#define WIN32_LEAN_AND_MEAN
#define _WINSOCK_DEPRECATED_NO_WARNINGS
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <windows.h>
#include <psapi.h>
#include <cstdint>
#include <cstdio>
#include <cstring>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "psapi.lib")

namespace {

struct Config {
    bool enableLfh = true;
    bool enableFastAllocator = false;
    bool enableTimer1ms = true;
    bool highPriority = true;
    bool disablePowerThrottling = true;
    int socketBufferKb = 1024;
    bool logEnabled = false;
    bool telemetryEnabled = false;
};

Config g_cfg{};
HMODULE g_realWinmm = nullptr;
bool g_timerActive = false;

using FnTimeBeginPeriod = UINT(WINAPI*)(UINT uPeriod);
using FnTimeEndPeriod = UINT(WINAPI*)(UINT uPeriod);
using FnTimeGetTime = DWORD(WINAPI*)();

FnTimeBeginPeriod g_pTimeBeginPeriod = nullptr;
FnTimeEndPeriod g_pTimeEndPeriod = nullptr;
FnTimeGetTime g_pTimeGetTime = nullptr;

using FnSocket = SOCKET(WSAAPI*)(int af, int type, int protocol);
using FnWSASocketA = SOCKET(WSAAPI*)(int af, int type, int protocol, LPWSAPROTOCOL_INFOA lpProtocolInfo, GROUP g, DWORD dwFlags);
using FnWSASocketW = SOCKET(WSAAPI*)(int af, int type, int protocol, LPWSAPROTOCOL_INFOW lpProtocolInfo, GROUP g, DWORD dwFlags);
using FnSetSockOpt = int(WSAAPI*)(SOCKET s, int level, int optname, const char* optval, int optlen);
using FnHeapCreate = HANDLE(WINAPI*)(DWORD flOptions, SIZE_T dwInitialSize, SIZE_T dwMaximumSize);
using FnMalloc = void*(__cdecl*)(size_t size);
using FnCalloc = void*(__cdecl*)(size_t count, size_t size);
using FnRealloc = void*(__cdecl*)(void* ptr, size_t newSize);
using FnFree = void(__cdecl*)(void* ptr);
using FnSendTo = int(WSAAPI*)(SOCKET s, const char* buf, int len, int flags, const struct sockaddr* to, int tolen);
using FnRecvFrom = int(WSAAPI*)(SOCKET s, char* buf, int len, int flags, struct sockaddr* from, int* fromlen);

FnSocket g_origSocket = nullptr;
FnWSASocketA g_origWSASocketA = nullptr;
FnWSASocketW g_origWSASocketW = nullptr;
FnSetSockOpt g_origSetSockOpt = nullptr;
FnHeapCreate g_origHeapCreate = nullptr;
FnMalloc g_origMalloc = nullptr;
FnCalloc g_origCalloc = nullptr;
FnRealloc g_origRealloc = nullptr;
FnFree g_origFree = nullptr;
FnSendTo g_origSendTo = nullptr;
FnRecvFrom g_origRecvFrom = nullptr;

wchar_t g_iniPath[MAX_PATH]{};
wchar_t g_logPath[MAX_PATH]{};
wchar_t g_telemetryPath[MAX_PATH]{};
HANDLE g_telemetryStopEvent = nullptr;
HANDLE g_telemetryThread = nullptr;
DWORD g_startTick = 0;

volatile LONG g_socketsTuned = 0;
volatile LONG g_sendToCalls = 0;
volatile LONG g_sendToBytes = 0;
volatile LONG g_recvFromCalls = 0;
volatile LONG g_recvFromBytes = 0;
volatile LONG g_fastFreeCount = 0;
volatile LONG g_fastReallocInPlace = 0;
volatile LONG g_crtFallbackAllocs = 0;

void LogMsg(const char* fmt, ...) {
    if (!g_cfg.logEnabled || !g_logPath[0]) return;
    FILE* f = nullptr;
    if (_wfopen_s(&f, g_logPath, L"a") == 0 && f) {
        va_list args;
        va_start(args, fmt);
        vfprintf(f, fmt, args);
        va_end(args);
        fputc('\n', f);
        fclose(f);
    }
}

void InitPaths(HMODULE self) {
    wchar_t dir[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(self, dir, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return;
    for (int i = static_cast<int>(len) - 1; i >= 0; --i) {
        if (dir[i] == L'\\' || dir[i] == L'/') {
            dir[i + 1] = L'\0';
            break;
        }
    }
    _snwprintf_s(g_iniPath, MAX_PATH, _TRUNCATE, L"%sbfme_opt.ini", dir);
    _snwprintf_s(g_logPath, MAX_PATH, _TRUNCATE, L"%sbfme_opt.log", dir);
    _snwprintf_s(g_telemetryPath, MAX_PATH, _TRUNCATE, L"%sbfme_telemetry.json", dir);
}

void LoadConfig() {
    if (!g_iniPath[0]) return;
    g_cfg.enableLfh = GetPrivateProfileIntW(L"Optimization", L"EnableLFH", 1, g_iniPath) != 0;
    g_cfg.enableFastAllocator = GetPrivateProfileIntW(L"Optimization", L"EnableFastAllocator", 0, g_iniPath) != 0;
    g_cfg.enableTimer1ms = GetPrivateProfileIntW(L"Optimization", L"EnableTimer1ms", 1, g_iniPath) != 0;
    g_cfg.highPriority = GetPrivateProfileIntW(L"Optimization", L"HighPriority", 1, g_iniPath) != 0;
    g_cfg.disablePowerThrottling = GetPrivateProfileIntW(L"Optimization", L"DisablePowerThrottling", 1, g_iniPath) != 0;
    g_cfg.socketBufferKb = static_cast<int>(GetPrivateProfileIntW(L"Optimization", L"SocketBufferKB", 1024, g_iniPath));
    if (g_cfg.socketBufferKb < 64) g_cfg.socketBufferKb = 64;
    if (g_cfg.socketBufferKb > 4096) g_cfg.socketBufferKb = 4096;
    g_cfg.logEnabled = GetPrivateProfileIntW(L"Optimization", L"LogEnabled", 0, g_iniPath) != 0;
    g_cfg.telemetryEnabled = GetPrivateProfileIntW(L"Optimization", L"TelemetryEnabled", 0, g_iniPath) != 0;
}

void TuneSocket(SOCKET s, int type, int protocol) {
    if (s == INVALID_SOCKET) return;
    InterlockedIncrement(&g_socketsTuned);
    int bufBytes = g_cfg.socketBufferKb * 1024;
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&bufBytes), sizeof(bufBytes));
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bufBytes), sizeof(bufBytes));
    if (type == SOCK_DGRAM || protocol == IPPROTO_UDP) {
        BOOL newBehavior = FALSE;
        DWORD bytesReturned = 0;
        WSAIoctl(s, SIO_UDP_CONNRESET, &newBehavior, sizeof(newBehavior), nullptr, 0, &bytesReturned, nullptr, nullptr);
    }
    if (type == SOCK_STREAM || protocol == IPPROTO_TCP) {
        BOOL noDelay = TRUE;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
    }
}

int WSAAPI HookSendTo(SOCKET s, const char* buf, int len, int flags, const struct sockaddr* to, int tolen) {
    int r = g_origSendTo(s, buf, len, flags, to, tolen);
    if (r > 0) {
        InterlockedIncrement(&g_sendToCalls);
        InterlockedExchangeAdd(&g_sendToBytes, r);
    }
    return r;
}

int WSAAPI HookRecvFrom(SOCKET s, char* buf, int len, int flags, struct sockaddr* from, int* fromlen) {
    int r = g_origRecvFrom(s, buf, len, flags, from, fromlen);
    if (r > 0) {
        InterlockedIncrement(&g_recvFromCalls);
        InterlockedExchangeAdd(&g_recvFromBytes, r);
    }
    return r;
}

SOCKET WSAAPI HookSocket(int af, int type, int protocol) {
    SOCKET s = g_origSocket(af, type, protocol);
    TuneSocket(s, type, protocol);
    return s;
}

SOCKET WSAAPI HookWSASocketA(int af, int type, int protocol, LPWSAPROTOCOL_INFOA info, GROUP g, DWORD flags) {
    SOCKET s = g_origWSASocketA(af, type, protocol, info, g, flags);
    TuneSocket(s, type, protocol);
    return s;
}

SOCKET WSAAPI HookWSASocketW(int af, int type, int protocol, LPWSAPROTOCOL_INFOW info, GROUP g, DWORD flags) {
    SOCKET s = g_origWSASocketW(af, type, protocol, info, g, flags);
    TuneSocket(s, type, protocol);
    return s;
}

int WSAAPI HookSetSockOpt(SOCKET s, int level, int optname, const char* optval, int optlen) {
    if (level == SOL_SOCKET && (optname == SO_SNDBUF || optname == SO_RCVBUF) && optval && optlen >= static_cast<int>(sizeof(int))) {
        int requested = *reinterpret_cast<const int*>(optval);
        int minBytes = g_cfg.socketBufferKb * 1024;
        if (requested < minBytes) {
            return g_origSetSockOpt(s, level, optname, reinterpret_cast<const char*>(&minBytes), sizeof(minBytes));
        }
    }
    return g_origSetSockOpt(s, level, optname, optval, optlen);
}

HANDLE WINAPI HookHeapCreate(DWORD flOptions, SIZE_T dwInitialSize, SIZE_T dwMaximumSize) {
    HANDLE h = g_origHeapCreate(flOptions, dwInitialSize, dwMaximumSize);
    if (h && g_cfg.enableLfh && (flOptions & HEAP_NO_SERIALIZE) == 0) {
        ULONG lfh = 2;
        HeapSetInformation(h, HeapCompatibilityInformation, &lfh, sizeof(lfh));
    }
    return h;
}

// --- Fast Contiguous Small-Block Arena Allocator ---
constexpr size_t ARENA_BYTES = 64u * 1024u * 1024u;
constexpr int NUM_BINS = 12;
constexpr size_t BIN_SIZES[NUM_BINS] = {16, 32, 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768};
constexpr uint32_t BLOCK_MAGIC = 0x42464D45u;

struct BlockHeader {
    uint32_t magic;
    uint32_t binIndex;
    uint32_t reqSize;
    uint32_t reserved;
};

struct FreeNode {
    FreeNode* next;
};

std::uintptr_t g_arenaStart = 0;
std::uintptr_t g_arenaEnd = 0;
std::uintptr_t g_arenaBump = 0;
SRWLOCK g_bumpLock = SRWLOCK_INIT;
SRWLOCK g_binLocks[NUM_BINS]{};
FreeNode* g_binFree[NUM_BINS]{};
volatile LONG g_fastAllocCount = 0;

bool InitFastArena() {
    if (g_arenaStart) return true;
    void* mem = VirtualAlloc(nullptr, ARENA_BYTES, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!mem) return false;
    g_arenaStart = reinterpret_cast<std::uintptr_t>(mem);
    g_arenaEnd = g_arenaStart + ARENA_BYTES;
    g_arenaBump = g_arenaStart;
    for (int i = 0; i < NUM_BINS; ++i) {
        InitializeSRWLock(&g_binLocks[i]);
    }
    LogMsg("[bfme_opt] FastArena initialized (64 MB @ 0x%p)", mem);
    return true;
}

int PickBin(size_t size) {
    for (int i = 0; i < NUM_BINS; ++i) {
        if (size <= BIN_SIZES[i]) return i;
    }
    return -1;
}

void* FastAlloc(size_t size) {
    if (!g_arenaStart) return nullptr;
    size_t actual = size == 0 ? 1 : size;
    int bin = PickBin(actual);
    if (bin < 0) return nullptr;

    AcquireSRWLockExclusive(&g_binLocks[bin]);
    FreeNode* node = g_binFree[bin];
    if (node) {
        g_binFree[bin] = node->next;
        ReleaseSRWLockExclusive(&g_binLocks[bin]);
        auto* hdr = reinterpret_cast<BlockHeader*>(reinterpret_cast<std::uintptr_t>(node) - sizeof(BlockHeader));
        hdr->reqSize = static_cast<uint32_t>(actual);
        InterlockedIncrement(&g_fastAllocCount);
        return node;
    }
    ReleaseSRWLockExclusive(&g_binLocks[bin]);

    size_t total = sizeof(BlockHeader) + BIN_SIZES[bin];
    AcquireSRWLockExclusive(&g_bumpLock);
    if (g_arenaBump + total > g_arenaEnd) {
        ReleaseSRWLockExclusive(&g_bumpLock);
        return nullptr;
    }
    auto* hdr = reinterpret_cast<BlockHeader*>(g_arenaBump);
    g_arenaBump += total;
    ReleaseSRWLockExclusive(&g_bumpLock);

    hdr->magic = BLOCK_MAGIC;
    hdr->binIndex = static_cast<uint32_t>(bin);
    hdr->reqSize = static_cast<uint32_t>(actual);
    hdr->reserved = 0;
    InterlockedIncrement(&g_fastAllocCount);
    return reinterpret_cast<void*>(reinterpret_cast<std::uintptr_t>(hdr) + sizeof(BlockHeader));
}

bool FastFree(void* ptr) {
    auto p = reinterpret_cast<std::uintptr_t>(ptr);
    if (p < g_arenaStart || p >= g_arenaEnd) return false;
    auto* hdr = reinterpret_cast<BlockHeader*>(p - sizeof(BlockHeader));
    if (hdr->magic != BLOCK_MAGIC || hdr->binIndex >= NUM_BINS) return true;
    int bin = static_cast<int>(hdr->binIndex);
    auto* node = reinterpret_cast<FreeNode*>(ptr);
    AcquireSRWLockExclusive(&g_binLocks[bin]);
    node->next = g_binFree[bin];
    g_binFree[bin] = node;
    ReleaseSRWLockExclusive(&g_binLocks[bin]);
    InterlockedIncrement(&g_fastFreeCount);
    return true;
}

void* __cdecl HookMalloc(size_t size) {
    if (void* p = FastAlloc(size)) return p;
    InterlockedIncrement(&g_crtFallbackAllocs);
    return g_origMalloc(size);
}

void* __cdecl HookCalloc(size_t count, size_t size) {
    if (count != 0 && size > (SIZE_MAX / count)) return nullptr;
    size_t total = count * size;
    if (void* p = FastAlloc(total)) {
        std::memset(p, 0, total);
        return p;
    }
    InterlockedIncrement(&g_crtFallbackAllocs);
    return g_origCalloc(count, size);
}

void __cdecl HookFree(void* ptr) {
    if (!ptr) return;
    if (FastFree(ptr)) return;
    g_origFree(ptr);
}

void* __cdecl HookRealloc(void* ptr, size_t newSize) {
    if (!ptr) return HookMalloc(newSize);
    if (newSize == 0) {
        HookFree(ptr);
        return nullptr;
    }
    auto p = reinterpret_cast<std::uintptr_t>(ptr);
    if (p >= g_arenaStart && p < g_arenaEnd) {
        auto* hdr = reinterpret_cast<BlockHeader*>(p - sizeof(BlockHeader));
        if (hdr->magic == BLOCK_MAGIC && hdr->binIndex < NUM_BINS) {
            size_t cap = BIN_SIZES[hdr->binIndex];
            if (newSize <= cap) {
                hdr->reqSize = static_cast<uint32_t>(newSize);
                InterlockedIncrement(&g_fastReallocInPlace);
                return ptr;
            }
            void* next = HookMalloc(newSize);
            if (!next) return nullptr;
            size_t copyBytes = hdr->reqSize < newSize ? hdr->reqSize : newSize;
            std::memcpy(next, ptr, copyBytes);
            FastFree(ptr);
            return next;
        }
        return nullptr;
    }
    return g_origRealloc(ptr, newSize);
}

bool PatchIatSlot(void** slot, void* replacement, void** originalOut) {
    if (!slot || !replacement) return false;
    DWORD oldProt = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &oldProt)) return false;
    if (originalOut && !*originalOut) {
        *originalOut = *slot;
    }
    *slot = replacement;
    VirtualProtect(slot, sizeof(void*), oldProt, &oldProt);
    return true;
}

void InstallNetworkHooks() {
    HMODULE exe = GetModuleHandleW(nullptr);
    if (!exe) return;
    auto base = reinterpret_cast<std::uintptr_t>(exe);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS32*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;

    auto& impDir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (impDir.VirtualAddress == 0) return;

    HMODULE hWsock32 = GetModuleHandleA("wsock32.dll");
    HMODULE hWs2_32 = GetModuleHandleA("ws2_32.dll");
    HMODULE hKernel32 = GetModuleHandleA("kernel32.dll");
    HMODULE hMsvcr71 = GetModuleHandleA("msvcr71.dll");
    void* targetSocket1 = hWsock32 ? reinterpret_cast<void*>(GetProcAddress(hWsock32, "socket")) : nullptr;
    void* targetSocket2 = hWs2_32 ? reinterpret_cast<void*>(GetProcAddress(hWs2_32, "socket")) : nullptr;
    void* targetWSASocketA = hWs2_32 ? reinterpret_cast<void*>(GetProcAddress(hWs2_32, "WSASocketA")) : nullptr;
    void* targetWSASocketW = hWs2_32 ? reinterpret_cast<void*>(GetProcAddress(hWs2_32, "WSASocketW")) : nullptr;
    void* targetSetSockOpt1 = hWsock32 ? reinterpret_cast<void*>(GetProcAddress(hWsock32, "setsockopt")) : nullptr;
    void* targetSetSockOpt2 = hWs2_32 ? reinterpret_cast<void*>(GetProcAddress(hWs2_32, "setsockopt")) : nullptr;
    void* targetSendTo1 = (g_cfg.telemetryEnabled && hWsock32) ? reinterpret_cast<void*>(GetProcAddress(hWsock32, "sendto")) : nullptr;
    void* targetRecvFrom1 = (g_cfg.telemetryEnabled && hWsock32) ? reinterpret_cast<void*>(GetProcAddress(hWsock32, "recvfrom")) : nullptr;
    void* targetHeapCreate = hKernel32 ? reinterpret_cast<void*>(GetProcAddress(hKernel32, "HeapCreate")) : nullptr;
    void* targetMalloc = (g_cfg.enableFastAllocator && hMsvcr71) ? reinterpret_cast<void*>(GetProcAddress(hMsvcr71, "malloc")) : nullptr;
    void* targetCalloc = (g_cfg.enableFastAllocator && hMsvcr71) ? reinterpret_cast<void*>(GetProcAddress(hMsvcr71, "calloc")) : nullptr;
    void* targetRealloc = (g_cfg.enableFastAllocator && hMsvcr71) ? reinterpret_cast<void*>(GetProcAddress(hMsvcr71, "realloc")) : nullptr;
    void* targetFree = (g_cfg.enableFastAllocator && hMsvcr71) ? reinterpret_cast<void*>(GetProcAddress(hMsvcr71, "free")) : nullptr;

    auto* imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + impDir.VirtualAddress);
    int hooked = 0;
    for (; imp->Name != 0; ++imp) {
        const char* dllName = reinterpret_cast<const char*>(base + imp->Name);
        if (_stricmp(dllName, "wsock32.dll") != 0 &&
            _stricmp(dllName, "ws2_32.dll") != 0 &&
            _stricmp(dllName, "kernel32.dll") != 0 &&
            _stricmp(dllName, "msvcr71.dll") != 0) {
            continue;
        }
        auto* ft = reinterpret_cast<IMAGE_THUNK_DATA32*>(base + imp->FirstThunk);
        for (; ft->u1.Function != 0; ++ft) {
            void* cur = reinterpret_cast<void*>(ft->u1.Function);
            void** slot = reinterpret_cast<void**>(&ft->u1.Function);
            if ((targetSocket1 && cur == targetSocket1) || (targetSocket2 && cur == targetSocket2)) {
                if (PatchIatSlot(slot, reinterpret_cast<void*>(&HookSocket), reinterpret_cast<void**>(&g_origSocket))) ++hooked;
            } else if (targetWSASocketA && cur == targetWSASocketA) {
                if (PatchIatSlot(slot, reinterpret_cast<void*>(&HookWSASocketA), reinterpret_cast<void**>(&g_origWSASocketA))) ++hooked;
            } else if (targetWSASocketW && cur == targetWSASocketW) {
                if (PatchIatSlot(slot, reinterpret_cast<void*>(&HookWSASocketW), reinterpret_cast<void**>(&g_origWSASocketW))) ++hooked;
            } else if ((targetSetSockOpt1 && cur == targetSetSockOpt1) || (targetSetSockOpt2 && cur == targetSetSockOpt2)) {
                if (PatchIatSlot(slot, reinterpret_cast<void*>(&HookSetSockOpt), reinterpret_cast<void**>(&g_origSetSockOpt))) ++hooked;
            } else if (targetSendTo1 && cur == targetSendTo1) {
                if (PatchIatSlot(slot, reinterpret_cast<void*>(&HookSendTo), reinterpret_cast<void**>(&g_origSendTo))) ++hooked;
            } else if (targetRecvFrom1 && cur == targetRecvFrom1) {
                if (PatchIatSlot(slot, reinterpret_cast<void*>(&HookRecvFrom), reinterpret_cast<void**>(&g_origRecvFrom))) ++hooked;
            } else if (targetHeapCreate && cur == targetHeapCreate) {
                if (PatchIatSlot(slot, reinterpret_cast<void*>(&HookHeapCreate), reinterpret_cast<void**>(&g_origHeapCreate))) ++hooked;
            } else if (targetMalloc && cur == targetMalloc) {
                if (PatchIatSlot(slot, reinterpret_cast<void*>(&HookMalloc), reinterpret_cast<void**>(&g_origMalloc))) ++hooked;
            } else if (targetCalloc && cur == targetCalloc) {
                if (PatchIatSlot(slot, reinterpret_cast<void*>(&HookCalloc), reinterpret_cast<void**>(&g_origCalloc))) ++hooked;
            } else if (targetRealloc && cur == targetRealloc) {
                if (PatchIatSlot(slot, reinterpret_cast<void*>(&HookRealloc), reinterpret_cast<void**>(&g_origRealloc))) ++hooked;
            } else if (targetFree && cur == targetFree) {
                if (PatchIatSlot(slot, reinterpret_cast<void*>(&HookFree), reinterpret_cast<void**>(&g_origFree))) ++hooked;
            }
        }
    }
    LogMsg("[bfme_opt] IAT hooks installed: %d (SocketBufferKB=%d)", hooked, g_cfg.socketBufferKb);
}

void EnableLowFragmentationHeap() {
    DWORD count = GetProcessHeaps(0, nullptr);
    if (count == 0) return;
    HANDLE stackBuf[64]{};
    HANDLE* heaps = stackBuf;
    if (count > 64) {
        heaps = static_cast<HANDLE*>(HeapAlloc(GetProcessHeap(), 0, count * sizeof(HANDLE)));
        if (!heaps) return;
    }
    DWORD got = GetProcessHeaps(count, heaps);
    ULONG lfh = 2;
    DWORD enabled = 0;
    for (DWORD i = 0; i < got; ++i) {
        if (HeapSetInformation(heaps[i], HeapCompatibilityInformation, &lfh, sizeof(lfh))) {
            ++enabled;
        }
    }
    if (heaps != stackBuf) {
        HeapFree(GetProcessHeap(), 0, heaps);
    }
    LogMsg("[bfme_opt] LFH enabled on %lu/%lu heaps", enabled, got);
}

void DisablePowerThrottling() {
    using FnSetProcessInformation = BOOL(WINAPI*)(HANDLE, PROCESS_INFORMATION_CLASS, LPVOID, DWORD);
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    if (!k32) return;
    auto fn = reinterpret_cast<FnSetProcessInformation>(GetProcAddress(k32, "SetProcessInformation"));
    if (!fn) return;
    PROCESS_POWER_THROTTLING_STATE pts{};
    pts.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    pts.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    pts.StateMask = 0;
    if (fn(GetCurrentProcess(), ProcessPowerThrottling, &pts, sizeof(pts))) {
        LogMsg("[bfme_opt] Windows Power Throttling disabled");
    }
}

void EnsureAllCpuCores() {
    DWORD_PTR procMask = 0;
    DWORD_PTR sysMask = 0;
    if (GetProcessAffinityMask(GetCurrentProcess(), &procMask, &sysMask)) {
        if (sysMask != 0 && procMask != sysMask) {
            if (SetProcessAffinityMask(GetCurrentProcess(), sysMask)) {
                LogMsg("[bfme_opt] Restored full CPU affinity mask (0x%Ix)", sysMask);
            }
        }
    }
}

void WriteTelemetrySnapshot() {
    if (!g_telemetryPath[0]) return;
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc));

    DWORD_PTR procMask = 0, sysMask = 0;
    GetProcessAffinityMask(GetCurrentProcess(), &procMask, &sysMask);
    DWORD prio = GetPriorityClass(GetCurrentProcess());
    DWORD uptimeS = (GetTickCount() - g_startTick) / 1000;
    double wsMb = static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
    double privMb = static_cast<double>(pmc.PrivateUsage) / (1024.0 * 1024.0);
    double arenaMb = g_arenaStart ? static_cast<double>(g_arenaBump - g_arenaStart) / (1024.0 * 1024.0) : 0.0;

    FILE* f = nullptr;
    if (_wfopen_s(&f, g_telemetryPath, L"w") == 0 && f) {
        fprintf(f,
            "{\n"
            "  \"pid\": %lu,\n"
            "  \"uptime_s\": %lu,\n"
            "  \"proxy\": \"winmm.dll\",\n"
            "  \"priority_class\": \"0x%lx\",\n"
            "  \"affinity_mask\": \"0x%Ix\",\n"
            "  \"working_set_mb\": %.1f,\n"
            "  \"private_mb\": %.1f,\n"
            "  \"fast_arena_used_mb\": %.2f,\n"
            "  \"fast_alloc_count\": %ld,\n"
            "  \"fast_free_count\": %ld,\n"
            "  \"fast_realloc_inplace\": %ld,\n"
            "  \"crt_fallback_allocs\": %ld,\n"
            "  \"sockets_tuned\": %ld,\n"
            "  \"sendto_calls\": %ld,\n"
            "  \"sendto_bytes\": %ld,\n"
            "  \"recvfrom_calls\": %ld,\n"
            "  \"recvfrom_bytes\": %ld\n"
            "}\n",
            GetCurrentProcessId(), uptimeS, prio, procMask, wsMb, privMb, arenaMb,
            g_fastAllocCount, g_fastFreeCount, g_fastReallocInPlace, g_crtFallbackAllocs,
            g_socketsTuned, g_sendToCalls, g_sendToBytes, g_recvFromCalls, g_recvFromBytes);
        fclose(f);
    }
}

DWORD WINAPI TelemetryThreadProc(LPVOID) {
    while (WaitForSingleObject(g_telemetryStopEvent, 5000) == WAIT_TIMEOUT) {
        WriteTelemetrySnapshot();
    }
    WriteTelemetrySnapshot();
    return 0;
}

void ApplyOptimizations() {
    g_startTick = GetTickCount();
    EnsureAllCpuCores();
    if (g_cfg.highPriority) {
        if (SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS)) {
            LogMsg("[bfme_opt] Process priority set to HIGH_PRIORITY_CLASS");
        }
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);
    }
    if (g_cfg.disablePowerThrottling) {
        DisablePowerThrottling();
    }
    if (g_cfg.enableTimer1ms && g_pTimeBeginPeriod) {
        if (g_pTimeBeginPeriod(1) == 0 /* TIMERR_NOERROR */) {
            g_timerActive = true;
            LogMsg("[bfme_opt] timeBeginPeriod(1) active");
        }
    }
    if (g_cfg.enableLfh) {
        EnableLowFragmentationHeap();
    }
    if (g_cfg.enableFastAllocator) {
        InitFastArena();
    }
    InstallNetworkHooks();
    if (g_cfg.telemetryEnabled) {
        WriteTelemetrySnapshot();
        g_telemetryStopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (g_telemetryStopEvent) {
            g_telemetryThread = CreateThread(nullptr, 0, TelemetryThreadProc, nullptr, 0, nullptr);
        }
    }
}

// Forwarded winmm.dll function pointers for mss32.dll compatibility
#define WINMM_FORWARD_LIST(X) \
    X(auxGetDevCapsA) \
    X(auxGetVolume) \
    X(auxSetVolume) \
    X(mciSendCommandA) \
    X(midiOutClose) \
    X(midiOutLongMsg) \
    X(midiOutOpen) \
    X(midiOutPrepareHeader) \
    X(midiOutReset) \
    X(midiOutShortMsg) \
    X(midiOutUnprepareHeader) \
    X(mixerClose) \
    X(mixerGetControlDetailsA) \
    X(mixerGetLineControlsA) \
    X(mixerGetLineInfoA) \
    X(mixerGetNumDevs) \
    X(mixerOpen) \
    X(mixerSetControlDetails) \
    X(waveInAddBuffer) \
    X(waveInClose) \
    X(waveInOpen) \
    X(waveInPrepareHeader) \
    X(waveInReset) \
    X(waveInStart) \
    X(waveInUnprepareHeader) \
    X(waveOutClose) \
    X(waveOutGetDevCapsA) \
    X(waveOutGetID) \
    X(waveOutOpen) \
    X(waveOutPrepareHeader) \
    X(waveOutReset) \
    X(waveOutUnprepareHeader) \
    X(waveOutWrite)

#define DECLARE_PTR(name) FARPROC g_real_##name = nullptr;
WINMM_FORWARD_LIST(DECLARE_PTR)
#undef DECLARE_PTR

bool LoadRealWinmm() {
    if (g_realWinmm) return true;
    wchar_t sysDir[MAX_PATH]{};
    UINT n = GetSystemDirectoryW(sysDir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH - 16) return false;
    wchar_t fullPath[MAX_PATH]{};
    _snwprintf_s(fullPath, MAX_PATH, _TRUNCATE, L"%s\\winmm.dll", sysDir);
    g_realWinmm = LoadLibraryW(fullPath);
    if (!g_realWinmm) return false;

    g_pTimeBeginPeriod = reinterpret_cast<FnTimeBeginPeriod>(GetProcAddress(g_realWinmm, "timeBeginPeriod"));
    g_pTimeEndPeriod = reinterpret_cast<FnTimeEndPeriod>(GetProcAddress(g_realWinmm, "timeEndPeriod"));
    g_pTimeGetTime = reinterpret_cast<FnTimeGetTime>(GetProcAddress(g_realWinmm, "timeGetTime"));

#define RESOLVE_PTR(name) g_real_##name = GetProcAddress(g_realWinmm, #name);
    WINMM_FORWARD_LIST(RESOLVE_PTR)
#undef RESOLVE_PTR
    return g_pTimeGetTime != nullptr;
}

static INIT_ONCE g_initOnce = INIT_ONCE_STATIC_INIT;

BOOL CALLBACK InitOnceCallback(PINIT_ONCE, PVOID, PVOID*) {
    InitPaths(GetModuleHandleW(L"winmm.dll"));
    LoadConfig();
    LoadRealWinmm();
    ApplyOptimizations();
    return TRUE;
}

void EnsureInitialized() {
    InitOnceExecuteOnce(&g_initOnce, InitOnceCallback, nullptr, nullptr);
}

} // namespace

extern "C" {

void __stdcall EnsureWinmmLoaded() {
    EnsureInitialized();
}

UINT WINAPI Proxy_timeBeginPeriod(UINT uPeriod) {
    EnsureInitialized();
    if (!g_pTimeBeginPeriod) return 97 /* TIMERR_NOCANDO */;
    return g_pTimeBeginPeriod(uPeriod);
}

UINT WINAPI Proxy_timeEndPeriod(UINT uPeriod) {
    EnsureInitialized();
    if (!g_pTimeEndPeriod) return 97 /* TIMERR_NOCANDO */;
    return g_pTimeEndPeriod(uPeriod);
}

DWORD WINAPI Proxy_timeGetTime() {
    EnsureInitialized();
    if (!g_pTimeGetTime) return GetTickCount();
    return g_pTimeGetTime();
}

#define DEFINE_STUB(name) \
    __declspec(naked) void Proxy_##name() { \
        __asm { cmp dword ptr [g_real_##name], 0 } \
        __asm { jne short ready_##name } \
        __asm { pushad } \
        __asm { call EnsureWinmmLoaded } \
        __asm { popad } \
        __asm { ready_##name: jmp dword ptr [g_real_##name] } \
    }

WINMM_FORWARD_LIST(DEFINE_STUB)
#undef DEFINE_STUB

} // extern "C"

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
    } else if (reason == DLL_PROCESS_DETACH) {
        if (g_telemetryStopEvent) {
            SetEvent(g_telemetryStopEvent);
            if (g_telemetryThread) {
                WaitForSingleObject(g_telemetryThread, 1000);
                CloseHandle(g_telemetryThread);
                g_telemetryThread = nullptr;
            }
            CloseHandle(g_telemetryStopEvent);
            g_telemetryStopEvent = nullptr;
        }
        if (g_timerActive && g_pTimeEndPeriod) {
            g_pTimeEndPeriod(1);
            g_timerActive = false;
        }
        if (g_realWinmm) {
            FreeLibrary(g_realWinmm);
            g_realWinmm = nullptr;
        }
    }
    return TRUE;
}
