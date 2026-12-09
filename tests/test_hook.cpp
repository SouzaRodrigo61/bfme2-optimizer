#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <unknwn.h>
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#pragma comment(lib, "ws2_32.lib")

namespace fs = std::filesystem;

static bool CheckSocketBufferMin(SOCKET s, int expectedMin) {
    int snd = 0, rcv = 0;
    int len = sizeof(int);
    if (getsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<char*>(&snd), &len) != 0) return false;
    len = sizeof(int);
    if (getsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<char*>(&rcv), &len) != 0) return false;
    std::printf("  [net] SO_SNDBUF=%d, SO_RCVBUF=%d (expected >= %d)\n", snd, rcv, expectedMin);
    return snd >= expectedMin && rcv >= expectedMin;
}

int main() {
    std::printf("=== BFME Hook Offline Test Harness ===\n");

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::printf("FAIL: WSAStartup failed\n");
        return 1;
    }

    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    fs::path dir = fs::path(exePath).parent_path();

    // Write bfme_opt.ini next to test_hook.exe so TelemetryEnabled=1 is active
    {
        std::ofstream ini(dir / "bfme_opt.ini", std::ios::trunc);
        ini << "[Optimization]\n"
            << "EnableLFH=1\n"
            << "EnableFastAllocator=0\n"
            << "EnableTimer1ms=1\n"
            << "HighPriority=1\n"
            << "DisablePowerThrottling=1\n"
            << "SocketBufferKB=1024\n"
            << "TelemetryEnabled=1\n"
            << "LogEnabled=0\n";
    }
    fs::remove(dir / "bfme_telemetry.json");

    HMODULE hDll = LoadLibraryW((dir / "dinput8.dll").c_str());
    if (!hDll) {
        std::printf("FAIL: could not load dinput8.dll\n");
        return 1;
    }

    using FnDi8 = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
    auto pDi8 = reinterpret_cast<FnDi8>(GetProcAddress(hDll, "DirectInput8Create"));
    auto pCanUnload = GetProcAddress(hDll, "DllCanUnloadNow");
    auto pGetClass = GetProcAddress(hDll, "DllGetClassObject");
    auto pReg = GetProcAddress(hDll, "DllRegisterServer");
    auto pUnreg = GetProcAddress(hDll, "DllUnregisterServer");

    if (!pDi8 || !pCanUnload || !pGetClass || !pReg || !pUnreg) {
        std::printf("FAIL: missing proxy export(s)\n");
        return 1;
    }
    std::printf("  [ok] All 5 dinput8.dll exports resolved\n");

    // Trigger lazy EnsureInitialized() via DirectInput8Create
    void* dummyOut = nullptr;
    const GUID dummyIid = {0xBF798031, 0x483A, 0x4DA2, {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};
    pDi8(GetModuleHandleW(nullptr), 0x0800, dummyIid, &dummyOut, nullptr);

    // 1. Verify HIGH_PRIORITY_CLASS
    DWORD prio = GetPriorityClass(GetCurrentProcess());
    if (prio != HIGH_PRIORITY_CLASS) {
        std::printf("FAIL: priority_class=0x%lx, expected HIGH_PRIORITY_CLASS (0x80)\n", prio);
        return 1;
    }
    std::printf("  [ok] PriorityClass = HIGH_PRIORITY_CLASS (0x%lx)\n", prio);

    // 2. Verify full CPU affinity mask
    DWORD_PTR procMask = 0, sysMask = 0;
    GetProcessAffinityMask(GetCurrentProcess(), &procMask, &sysMask);
    if (procMask != sysMask || procMask == 0) {
        std::printf("FAIL: affinity proc=0x%Ix != sys=0x%Ix\n", procMask, sysMask);
        return 1;
    }
    std::printf("  [ok] ProcessorAffinity = 0x%Ix (all cores)\n", procMask);

    // 3. Verify HeapCreate hook enables LFH (2)
    HANDLE hTestHeap = HeapCreate(0, 0, 0);
    if (!hTestHeap) {
        std::printf("FAIL: HeapCreate failed\n");
        return 1;
    }
    ULONG compat = 0;
    DWORD retLen = 0;
    if (!HeapQueryInformation(hTestHeap, HeapCompatibilityInformation, &compat, sizeof(compat), &retLen) || compat != 2) {
        std::printf("FAIL: HeapCreate LFH compat=%lu, expected 2\n", compat);
        HeapDestroy(hTestHeap);
        return 1;
    }
    HeapDestroy(hTestHeap);
    std::printf("  [ok] HeapCreate LFH active (compat=2)\n");

    // 4. Verify socket buffer enlargement & setsockopt shrink protection
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        std::printf("FAIL: socket() failed\n");
        return 1;
    }
    const int minExpected = 1024 * 1024;
    if (!CheckSocketBufferMin(s, minExpected)) {
        std::printf("FAIL: initial UDP socket buffer < 1MB\n");
        closesocket(s);
        return 1;
    }
    int smallBuf = 8192;
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&smallBuf), sizeof(smallBuf));
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&smallBuf), sizeof(smallBuf));
    if (!CheckSocketBufferMin(s, minExpected)) {
        std::printf("FAIL: setsockopt allowed shrinking buffer below 1MB\n");
        closesocket(s);
        return 1;
    }
    closesocket(s);
    std::printf("  [ok] Socket 1MB buffers & setsockopt shrink-clamp verified\n");

    // 5. Verify bfme_telemetry.json was generated
    if (!fs::exists(dir / "bfme_telemetry.json")) {
        std::printf("FAIL: bfme_telemetry.json not generated\n");
        return 1;
    }
    std::printf("  [ok] bfme_telemetry.json generated\n");

    FreeLibrary(hDll);
    WSACleanup();
    std::printf("PASS: All dinput8.dll hook tests passed!\n");
    return 0;
}
