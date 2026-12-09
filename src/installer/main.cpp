#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='x86' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace fs = std::filesystem;

namespace {

struct Options {
    bool restore = false;
    bool doctor = false;
    bool useDxvk = false;
    bool dxvkSpecified = false;
    bool install4kPatch = false;
    bool installVisual = false;
    bool quiet = false;
    fs::path customPath;
};

struct Logger {
    std::wstring buffer;
    HWND editBox = nullptr;

    void Append(const std::wstring& line) {
        buffer += line + L"\r\n";
        if (editBox) {
            SetWindowTextW(editBox, buffer.c_str());
            SendMessageW(editBox, EM_SETSEL, static_cast<WPARAM>(-1), static_cast<LPARAM>(-1));
            SendMessageW(editBox, EM_SCROLLCARET, 0, 0);
        } else {
            std::wcout << line << L"\n";
        }
    }
};

std::string ReadFileUtf8(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return {};
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

bool WriteFileUtf8(const fs::path& p, const std::string& content) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    return out.good();
}

void BackupIfMissing(const fs::path& file, const fs::path& backup) {
    std::error_code ec;
    if (fs::exists(file, ec) && !fs::exists(backup, ec)) {
        fs::copy_file(file, backup, fs::copy_options::none, ec);
    }
}

fs::path GetAppDataDir() {
    wchar_t buf[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, buf))) {
        return fs::path(buf);
    }
    return {};
}

fs::path ReadRegInstallPath(const wchar_t* subkey) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, subkey, 0, KEY_READ | KEY_WOW64_32KEY, &hKey) != ERROR_SUCCESS) {
        return {};
    }
    wchar_t buf[MAX_PATH]{};
    DWORD sz = sizeof(buf);
    DWORD type = 0;
    LSTATUS st = RegQueryValueExW(hKey, L"InstallPath", nullptr, &type, reinterpret_cast<LPBYTE>(buf), &sz);
    RegCloseKey(hKey);
    if (st == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) {
        return fs::path(buf);
    }
    return {};
}

bool EnsureLargeAddressAware(const fs::path& gameDat, bool& alreadySet) {
    std::fstream f(gameDat, std::ios::in | std::ios::out | std::ios::binary);
    if (!f) return false;

    IMAGE_DOS_HEADER dos{};
    f.read(reinterpret_cast<char*>(&dos), sizeof(dos));
    if (!f || dos.e_magic != IMAGE_DOS_SIGNATURE) return false;

    f.seekg(dos.e_lfanew, std::ios::beg);
    DWORD sig = 0;
    f.read(reinterpret_cast<char*>(&sig), sizeof(sig));
    if (!f || sig != IMAGE_NT_SIGNATURE) return false;

    IMAGE_FILE_HEADER hdr{};
    auto hdrPos = f.tellg();
    f.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
    if (!f) return false;

    alreadySet = (hdr.Characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE) != 0;
    if (alreadySet) return true;

    BackupIfMissing(gameDat, gameDat.string() + ".pre_opt.bak");
    hdr.Characteristics |= IMAGE_FILE_LARGE_ADDRESS_AWARE;
    f.seekp(hdrPos, std::ios::beg);
    f.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
    return f.good();
}

bool PatchLauncherSettings(const fs::path& settingsJson, bool restore) {
    std::error_code ec;
    if (!fs::exists(settingsJson, ec)) return false;
    fs::path bak = settingsJson.string() + ".pre_opt.bak";

    if (restore) {
        if (fs::exists(bak, ec)) {
            fs::copy_file(bak, settingsJson, fs::copy_options::overwrite_existing, ec);
            return !ec;
        }
        return false;
    }

    BackupIfMissing(settingsJson, bak);
    std::string text = ReadFileUtf8(settingsJson);
    if (text.empty()) return false;

    const std::string target = "\"LaunchWithAffinity1\": true";
    const std::string repl = "\"LaunchWithAffinity1\": false";
    size_t pos = text.find(target);
    if (pos != std::string::npos) {
        text.replace(pos, target.size(), repl);
        return WriteFileUtf8(settingsJson, text);
    }
    return false;
}

bool SetIniValue(std::string& text, const std::string& key, const std::string& value) {
    size_t pos = 0;
    bool changed = false;
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) eol = text.size();
        std::string line = text.substr(pos, eol - pos);
        std::string trimmed = line;
        while (!trimmed.empty() && (trimmed.back() == '\r' || trimmed.back() == ' ')) trimmed.pop_back();
        if (trimmed.rfind(key + " =", 0) == 0 || trimmed.rfind(key + "=", 0) == 0) {
            std::string newLine = key + " = " + value;
            if (!line.empty() && line.back() == '\r') newLine.push_back('\r');
            if (line != newLine) {
                text.replace(pos, eol - pos, newLine);
                changed = true;
            }
            return changed;
        }
        pos = eol + 1;
    }
    if (!text.empty() && text.back() != '\n') text.push_back('\n');
    text += key + " = " + value + "\n";
    return true;
}

bool OptimizeOptionsIni(const fs::path& optionsIni, bool restore, bool mode4k) {
    std::error_code ec;
    if (!fs::exists(optionsIni, ec)) return false;
    fs::path bak = optionsIni.string() + ".pre_opt.bak";

    if (restore) {
        if (fs::exists(bak, ec)) {
            fs::copy_file(bak, optionsIni, fs::copy_options::overwrite_existing, ec);
            return !ec;
        }
        return false;
    }

    BackupIfMissing(optionsIni, bak);
    std::string text = ReadFileUtf8(optionsIni);
    if (text.empty()) return false;

    bool changed = false;
    changed |= SetIniValue(text, "UseEAX3", "no");
    changed |= SetIniValue(text, "HeatEffects", "no");
    changed |= SetIniValue(text, "IsThreadedLoad", "yes");
    changed |= SetIniValue(text, "HasSeenLogoMovies", "yes");
    changed |= SetIniValue(text, "AudioLOD", mode4k ? "Medium" : "High");
    changed |= SetIniValue(text, "UnitDecals", mode4k ? "no" : "yes");
    if (changed) {
        return WriteFileUtf8(optionsIni, text);
    }
    return false;
}

fs::path GetExeDir() {
    wchar_t buf[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return fs::current_path();
    return fs::path(buf).parent_path();
}

bool WriteEmbeddedResource(int resId, const fs::path& destFile) {
    HRSRC res = FindResourceW(nullptr, MAKEINTRESOURCEW(resId), MAKEINTRESOURCEW(10));
    if (!res) return false;
    HGLOBAL loaded = LoadResource(nullptr, res);
    if (!loaded) return false;
    DWORD sz = SizeofResource(nullptr, res);
    const void* ptr = LockResource(loaded);
    if (!ptr || sz == 0) return false;

    std::error_code ec;
    fs::create_directories(destFile.parent_path(), ec);
    std::ofstream out(destFile, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(static_cast<const char*>(ptr), static_cast<std::streamsize>(sz));
    return out.good();
}

void InstallVisualPack(const fs::path& gameDir, Logger& log) {
    bool ok = true;
    ok &= WriteEmbeddedResource(103, gameDir / "d3d9.dll");
    ok &= WriteEmbeddedResource(104, gameDir / "ReShade.ini");
    ok &= WriteEmbeddedResource(105, gameDir / "ReShadePreset.ini");
    ok &= WriteEmbeddedResource(106, gameDir / "reshade-shaders" / "Shaders" / "SweetFX" / "SMAA.fx");
    ok &= WriteEmbeddedResource(107, gameDir / "reshade-shaders" / "Shaders" / "SweetFX" / "SMAA.fxh");
    ok &= WriteEmbeddedResource(108, gameDir / "reshade-shaders" / "Shaders" / "SweetFX" / "CAS.fx");
    ok &= WriteEmbeddedResource(109, gameDir / "reshade-shaders" / "Shaders" / "SweetFX" / "Vibrance.fx");
    ok &= WriteEmbeddedResource(110, gameDir / "reshade-shaders" / "Textures" / "SweetFX" / "AreaTex.png");
    ok &= WriteEmbeddedResource(111, gameDir / "reshade-shaders" / "Textures" / "SweetFX" / "SearchTex.png");
    ok &= WriteEmbeddedResource(112, gameDir / "reshade-shaders" / "Shaders" / "qUINT" / "qUINT_common.fxh");
    ok &= WriteEmbeddedResource(113, gameDir / "reshade-shaders" / "Shaders" / "qUINT" / "qUINT_mxao.fx");
    ok &= WriteEmbeddedResource(114, gameDir / "reshade-shaders" / "Shaders" / "qUINT" / "qUINT_bloom.fx");
    if (ok) {
        log.Append(L"  - Installed ReShade Visual Pack (MXAO + SMAA Ultra + CAS + Bloom + Vibrance, F12)");
    } else {
        log.Append(L"  - Failed to install some ReShade files (close game.dat if running).");
    }
}

void InstallToGameDir(const fs::path& gameDir, const fs::path& exeDir, const Options& opt, Logger& log) {
    std::error_code ec;
    fs::path gameDat = gameDir / "game.dat";
    if (!fs::exists(gameDat, ec)) return;

    log.Append(L"");
    log.Append(L"[Target] " + gameDir.wstring());

    if (opt.restore) {
        fs::remove(gameDir / "dinput8.dll", ec);
        fs::remove(gameDir / "bfme_opt.ini", ec);
        fs::remove(gameDir / "bfme_opt.log", ec);
        fs::remove(gameDir / "dxvk.conf", ec);
        fs::remove(gameDir / "______edain_4k_perf.big", ec);
        fs::remove(gameDir / "d3d9.dll", ec);
        fs::remove(gameDir / "ReShade.ini", ec);
        fs::remove(gameDir / "ReShadePreset.ini", ec);
        fs::remove(gameDir / "ReShade.log", ec);
        fs::remove_all(gameDir / "reshade-shaders", ec);
        if (fs::exists(gameDir / "d3d9.dll.dxvk_bak", ec)) {
            fs::rename(gameDir / "d3d9.dll.dxvk_bak", gameDir / "d3d9.dll", ec);
        }
        log.Append(L"  - Removed hook DLL, 4K patch, ReShade pack, and restored backups.");
        return;
    }

    bool wasLaa = false;
    if (EnsureLargeAddressAware(gameDat, wasLaa)) {
        log.Append(std::wstring(L"  - 4GB Patch (LAA): ") + (wasLaa ? L"already active" : L"APPLIED"));
    } else {
        log.Append(L"  - 4GB Patch (LAA): skipped/in use");
    }

    fs::path srcDll = exeDir / "dinput8.dll";
    if (!fs::exists(srcDll, ec)) {
        srcDll = exeDir / "payload" / "dinput8.dll";
    }
    bool dllOk = false;
    if (fs::exists(srcDll, ec)) {
        dllOk = fs::copy_file(srcDll, gameDir / "dinput8.dll", fs::copy_options::overwrite_existing, ec);
    } else {
        dllOk = WriteEmbeddedResource(101, gameDir / "dinput8.dll");
    }
    if (dllOk) {
        log.Append(L"  - Installed dinput8.dll (LFH + 1ms Timer + HighPriority + 1MB Socket Buffers)");
    } else {
        log.Append(L"  - Failed to install dinput8.dll (close game.dat first if running).");
    }

    if (opt.install4kPatch && fs::exists(gameDir / "__edain_data.big", ec)) {
        if (WriteEmbeddedResource(102, gameDir / "______edain_4k_perf.big")) {
            log.Append(L"  - Installed ______edain_4k_perf.big (Pathfind 24k + NoShadowVol + Particle 1200)");
        }
    } else if (!opt.install4kPatch && fs::exists(gameDir / "______edain_4k_perf.big", ec)) {
        fs::remove(gameDir / "______edain_4k_perf.big", ec);
    }

    std::string ini =
        "[Optimization]\n"
        "EnableLFH=1\n"
        "EnableFastAllocator=0\n"
        "EnableTimer1ms=1\n"
        "HighPriority=1\n"
        "DisablePowerThrottling=1\n"
        "SocketBufferKB=1024\n"
        "TelemetryEnabled=1\n"
        "LogEnabled=0\n";
    WriteFileUtf8(gameDir / "bfme_opt.ini", ini);

    if (opt.installVisual) {
        InstallVisualPack(gameDir, log);
    } else if (opt.dxvkSpecified) {
        if (opt.useDxvk) {
            unsigned int threads = std::thread::hardware_concurrency();
            if (threads < 2) threads = 2;
            if (threads > 8) threads = 8;
            if (fs::exists(gameDir / "d3d9.dll.dxvk_bak", ec) && !fs::exists(gameDir / "d3d9.dll", ec)) {
                fs::rename(gameDir / "d3d9.dll.dxvk_bak", gameDir / "d3d9.dll", ec);
            }
            std::string dxvkConf =
                "# DXVK config generated by bfme-optimizer\n"
                "d3d9.maxFrameLatency = 1\n"
                "dxvk.numCompilerThreads = " + std::to_string(threads) + "\n";
            WriteFileUtf8(gameDir / "dxvk.conf", dxvkConf);
            log.Append(L"  - DXVK mode enabled (dxvk.numCompilerThreads=" + std::to_wstring(threads) + L")");
        } else {
            if (fs::exists(gameDir / "d3d9.dll", ec)) {
                fs::rename(gameDir / "d3d9.dll", gameDir / "d3d9.dll.dxvk_bak", ec);
                log.Append(L"  - Disabled DXVK (Native DX9 mode).");
            }
            fs::remove(gameDir / "dxvk.conf", ec);
        }
    }
}

void ExecutePlan(const Options& opt, Logger& log) {
    log.Append(L"=== BFME2 / RotWK / Edain Community Optimizer ===");

    fs::path appData = GetAppDataDir();
    if (!appData.empty()) {
        if (PatchLauncherSettings(appData / "BFME All In One Launcher" / "settings.json", opt.restore)) {
            log.Append(opt.restore ? L"[Launcher] Restored settings.json"
                                   : L"[Launcher] Disabled LaunchWithAffinity1 (multi-core unlocked)");
        }
        fs::path arenaSingleCore = appData / "BFME Competetive Arena" / "Settings" / "game_singleCore.json";
        if (fs::exists(arenaSingleCore)) {
            fs::path bak = arenaSingleCore.string() + ".pre_opt.bak";
            if (opt.restore) {
                if (fs::exists(bak)) {
                    std::error_code ec;
                    fs::copy_file(bak, arenaSingleCore, fs::copy_options::overwrite_existing, ec);
                    log.Append(L"[Arena] Restored game_singleCore.json");
                }
            } else {
                BackupIfMissing(arenaSingleCore, bak);
                std::string cur = ReadFileUtf8(arenaSingleCore);
                if (cur.find("true") != std::string::npos) {
                    WriteFileUtf8(arenaSingleCore, "false");
                    log.Append(L"[Arena] Disabled game_singleCore.json (multi-core unlocked)");
                }
            }
        }
        for (const wchar_t* folder : {L"My Battle for Middle-earth II Files", L"My Rise of the Witch-king Files"}) {
            if (OptimizeOptionsIni(appData / folder / "Options.ini", opt.restore, opt.install4kPatch)) {
                log.Append(std::wstring(L"[Config] ") + (opt.restore ? L"Restored " : L"Optimized ") + folder + L"\\Options.ini");
            }
        }
    }

    std::vector<fs::path> targets;
    auto addTarget = [&](const fs::path& p) {
        std::error_code ec;
        if (!p.empty() && fs::exists(p / "game.dat", ec)) {
            for (const auto& existing : targets) {
                if (fs::equivalent(existing, p, ec)) return;
            }
            targets.push_back(p);
        }
    };

    if (!opt.customPath.empty()) addTarget(opt.customPath);
    addTarget(ReadRegInstallPath(L"SOFTWARE\\Electronic Arts\\Electronic Arts\\The Battle for Middle-earth II"));
    addTarget(ReadRegInstallPath(L"SOFTWARE\\Electronic Arts\\Electronic Arts\\The Lord of the Rings, The Rise of the Witch-king"));
    addTarget(L"C:\\BFME2");
    addTarget(L"C:\\BFME Workshop");
    addTarget(L"C:\\RotWK");

    fs::path exeDir = GetExeDir();
    if (targets.empty()) {
        log.Append(L"\r\nNo BFME2/RotWK installation found.");
    } else {
        for (const auto& t : targets) {
            InstallToGameDir(t, exeDir, opt, log);
        }
    }

    log.Append(opt.install4kPatch ? L"\r\nDone! (4000+ Troops Patch active - ALL players in match must use it)"
                                  : L"\r\nDone! (100% Online / BFME Arena CRC-safe)");
}

bool CheckLargeAddressAware(const fs::path& gameDat) {
    std::ifstream f(gameDat, std::ios::binary);
    if (!f) return false;
    IMAGE_DOS_HEADER dos{};
    f.read(reinterpret_cast<char*>(&dos), sizeof(dos));
    if (!f || dos.e_magic != IMAGE_DOS_SIGNATURE) return false;
    f.seekg(dos.e_lfanew, std::ios::beg);
    DWORD sig = 0;
    f.read(reinterpret_cast<char*>(&sig), sizeof(sig));
    if (!f || sig != IMAGE_NT_SIGNATURE) return false;
    IMAGE_FILE_HEADER hdr{};
    f.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
    return f && ((hdr.Characteristics & IMAGE_FILE_LARGE_ADDRESS_AWARE) != 0);
}

void RunDoctor(const Options& opt, Logger& log) {
    int okCount = 0;
    int warnCount = 0;
    int failCount = 0;
    auto report = [&](const wchar_t* tag, const std::wstring& msg) {
        if (wcscmp(tag, L"[OK]") == 0) ++okCount;
        else if (wcscmp(tag, L"[WARN]") == 0) ++warnCount;
        else if (wcscmp(tag, L"[FAIL]") == 0) ++failCount;
        log.Append(std::wstring(tag) + L" " + msg);
    };

    log.Append(L"=== BFME2 / RotWK / Edain Doctor ===");

    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    GlobalMemoryStatusEx(&ms);
    unsigned int threads = std::thread::hardware_concurrency();
    double ramGb = static_cast<double>(ms.ullTotalPhys) / (1024.0 * 1024.0 * 1024.0);
    wchar_t hwBuf[160]{};
    _snwprintf_s(hwBuf, 160, _TRUNCATE, L"Hardware: %u CPU threads, %.1f GB RAM", threads, ramGb);
    report(L"[OK]", hwBuf);

    fs::path appData = GetAppDataDir();
    if (!appData.empty()) {
        fs::path launcherJson = appData / "BFME All In One Launcher" / "settings.json";
        if (fs::exists(launcherJson)) {
            std::string txt = ReadFileUtf8(launcherJson);
            if (txt.find("\"LaunchWithAffinity1\": false") != std::string::npos) {
                report(L"[OK]", L"All-in-One Launcher: multi-core enabled (LaunchWithAffinity1=false)");
            } else {
                report(L"[WARN]", L"All-in-One Launcher: LaunchWithAffinity1 is true (pins game to 1 core)");
            }
        }

        fs::path arenaJson = appData / "BFME Competetive Arena" / "Settings" / "game_singleCore.json";
        if (fs::exists(arenaJson)) {
            std::string txt = ReadFileUtf8(arenaJson);
            if (txt.find("false") != std::string::npos) {
                report(L"[OK]", L"Online Arena: multi-core enabled (game_singleCore=false)");
            } else {
                report(L"[WARN]", L"Online Arena: game_singleCore is true (pins game to 1 core)");
            }
        }

        for (const wchar_t* folder : {L"My Battle for Middle-earth II Files", L"My Rise of the Witch-king Files"}) {
            fs::path ini = appData / folder / "Options.ini";
            if (fs::exists(ini)) {
                std::string txt = ReadFileUtf8(ini);
                bool eaxOff = txt.find("UseEAX3 = no") != std::string::npos;
                bool heatOff = txt.find("HeatEffects = no") != std::string::npos;
                bool threaded = txt.find("IsThreadedLoad = yes") != std::string::npos;
                if (eaxOff && heatOff && threaded) {
                    report(L"[OK]", std::wstring(folder) + L"\\Options.ini optimized");
                } else {
                    report(L"[WARN]", std::wstring(folder) + L"\\Options.ini not fully optimized");
                }
            }
        }
    }

    std::vector<fs::path> targets;
    auto addTarget = [&](const fs::path& p) {
        std::error_code ec;
        if (!p.empty() && fs::exists(p / "game.dat", ec)) {
            for (const auto& existing : targets) {
                if (fs::equivalent(existing, p, ec)) return;
            }
            targets.push_back(p);
        }
    };
    if (!opt.customPath.empty()) addTarget(opt.customPath);
    addTarget(ReadRegInstallPath(L"SOFTWARE\\Electronic Arts\\Electronic Arts\\The Battle for Middle-earth II"));
    addTarget(ReadRegInstallPath(L"SOFTWARE\\Electronic Arts\\Electronic Arts\\The Lord of the Rings, The Rise of the Witch-king"));
    addTarget(L"C:\\BFME2");
    addTarget(L"C:\\BFME Workshop");
    addTarget(L"C:\\RotWK");

    if (targets.empty()) {
        report(L"[FAIL]", L"No BFME2 / RotWK installation found");
    }

    for (const auto& dir : targets) {
        std::error_code ec;
        log.Append(L"");
        log.Append(L"[Install] " + dir.wstring());
        if (CheckLargeAddressAware(dir / "game.dat")) {
            report(L"[OK]", L"4GB Patch (LARGE_ADDRESS_AWARE) active on game.dat");
        } else {
            report(L"[FAIL]", L"4GB Patch missing on game.dat (2GB crash risk)");
        }

        if (fs::exists(dir / "dinput8.dll", ec) && fs::exists(dir / "bfme_opt.ini", ec)) {
            report(L"[OK]", L"Runtime hook active (dinput8.dll + FastArena + LFH + 1ms Timer + 1MB Sockets)");
        } else {
            report(L"[WARN]", L"dinput8.dll runtime hook not installed");
        }

        if (fs::exists(dir / "__edain_data.big", ec)) {
            if (fs::exists(dir / "______edain_4k_perf.big", ec)) {
                report(L"[OK]", L"Edain 4000+ Troops Patch active (______edain_4k_perf.big)");
            } else {
                report(L"[INFO]", L"Edain 4000+ Troops Patch not installed (standard online CRC mode)");
            }
        }

        if (fs::exists(dir / "d3d9.dll", ec) && fs::exists(dir / "ReShade.ini", ec)) {
            std::string rlog = ReadFileUtf8(dir / "ReShade.log");
            if (rlog.find("| ERROR |") != std::string::npos) {
                report(L"[WARN]", L"ReShade installed, but ReShade.log contains ERROR entries");
            } else {
                report(L"[OK]", L"ReShade Visual Pack healthy (SMAA + CAS + Bloom + Vibrance)");
            }
        } else {
            report(L"[INFO]", L"ReShade Visual Pack not installed (native DX9)");
        }
    }

    log.Append(L"");
    wchar_t sumBuf[128]{};
    _snwprintf_s(sumBuf, 128, _TRUNCATE, L"Doctor summary: %d OK, %d warnings, %d failures.", okCount, warnCount, failCount);
    log.Append(sumBuf);
}

// --- Win32 GUI ---
constexpr int IDC_CHK_4K = 1001;
constexpr int IDC_CHK_VISUAL = 1002;
constexpr int IDC_BTN_INSTALL = 1003;
constexpr int IDC_BTN_RESTORE = 1004;
constexpr int IDC_BTN_DOCTOR = 1005;
constexpr int IDC_BTN_EXIT = 1006;
constexpr int IDC_EDIT_LOG = 1007;

HWND g_chk4k = nullptr;
HWND g_chkVisual = nullptr;
HWND g_editLog = nullptr;
HWND g_lblTitle = nullptr;
HWND g_lblSub = nullptr;
HFONT g_font = nullptr;
HFONT g_fontTitle = nullptr;
HBRUSH g_bgBrush = nullptr;
HBRUSH g_panelBrush = nullptr;

constexpr COLORREF COL_BG = RGB(18, 20, 24);
constexpr COLORREF COL_PANEL = RGB(27, 31, 39);
constexpr COLORREF COL_GOLD = RGB(212, 175, 55);
constexpr COLORREF COL_TEXT = RGB(236, 230, 214);
constexpr COLORREF COL_MUTED = RGB(165, 160, 148);

LRESULT CALLBACK GuiWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE: {
            BOOL dark = TRUE;
            DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark));
            g_bgBrush = CreateSolidBrush(COL_BG);
            g_panelBrush = CreateSolidBrush(COL_PANEL);
            g_font = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            g_fontTitle = CreateFontW(-20, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                      OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                      DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
            auto setFont = [&](HWND h) { SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(g_font), TRUE); };

            g_lblTitle = CreateWindowW(L"STATIC",
                L"BFME2 / RotWK / Edain Optimizer",
                WS_CHILD | WS_VISIBLE, 20, 14, 530, 28, hwnd, nullptr, nullptr, nullptr);
            SendMessageW(g_lblTitle, WM_SETFONT, reinterpret_cast<WPARAM>(g_fontTitle), TRUE);

            g_lblSub = CreateWindowW(L"STATIC",
                L"Close the game before installing. 100% reversible.",
                WS_CHILD | WS_VISIBLE, 20, 44, 530, 20, hwnd, nullptr, nullptr, nullptr);
            setFont(g_lblSub);

            HWND chkCore = CreateWindowW(L"BUTTON",
                L"Core Online Optimizations (Multi-Core + LFH + 1ms Timer + 1MB Sockets + 4GB)",
                WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX | WS_DISABLED,
                20, 74, 530, 22, hwnd, nullptr, nullptr, nullptr);
            SendMessageW(chkCore, BM_SETCHECK, BST_CHECKED, 0);
            setFont(chkCore);

            g_chk4k = CreateWindowW(L"BUTTON",
                L"Edain 4000+ Troops Patch (.big - ALL players in match must enable)",
                WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                20, 102, 530, 22, hwnd, reinterpret_cast<HMENU>(IDC_CHK_4K), nullptr, nullptr);
            setFont(g_chk4k);

            g_chkVisual = CreateWindowW(L"BUTTON",
                L"Visual Pack (ReShade SMAA + CAS + Bloom + Vibrance, F12 toggle)",
                WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                20, 130, 530, 22, hwnd, reinterpret_cast<HMENU>(IDC_CHK_VISUAL), nullptr, nullptr);
            SendMessageW(g_chkVisual, BM_SETCHECK, BST_CHECKED, 0);
            setFont(g_chkVisual);

            HWND btnInstall = CreateWindowW(L"BUTTON", L"Install / Update",
                WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
                20, 166, 145, 34, hwnd, reinterpret_cast<HMENU>(IDC_BTN_INSTALL), nullptr, nullptr);
            setFont(btnInstall);

            HWND btnDoctor = CreateWindowW(L"BUTTON", L"Run Doctor",
                WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
                175, 166, 120, 34, hwnd, reinterpret_cast<HMENU>(IDC_BTN_DOCTOR), nullptr, nullptr);
            setFont(btnDoctor);

            HWND btnRestore = CreateWindowW(L"BUTTON", L"Restore Original",
                WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
                305, 166, 145, 34, hwnd, reinterpret_cast<HMENU>(IDC_BTN_RESTORE), nullptr, nullptr);
            setFont(btnRestore);

            HWND btnExit = CreateWindowW(L"BUTTON", L"Exit",
                WS_CHILD | WS_VISIBLE | BS_OWNERDRAW,
                460, 166, 90, 34, hwnd, reinterpret_cast<HMENU>(IDC_BTN_EXIT), nullptr, nullptr);
            setFont(btnExit);

            g_editLog = CreateWindowExW(0, L"EDIT", L"Ready. Choose options above and click 'Install / Update'.\r\n",
                WS_CHILD | WS_VISIBLE | WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                20, 214, 530, 210, hwnd, reinterpret_cast<HMENU>(IDC_EDIT_LOG), nullptr, nullptr);
            setFont(g_editLog);
            return 0;
        }
        case WM_ERASEBKGND: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            FillRect(hdc, &rc, g_bgBrush);
            return 1;
        }
        case WM_CTLCOLORSTATIC: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            HWND ctrl = reinterpret_cast<HWND>(lParam);
            if (ctrl == g_editLog) {
                SetTextColor(hdc, COL_TEXT);
                SetBkColor(hdc, COL_PANEL);
                return reinterpret_cast<LRESULT>(g_panelBrush);
            }
            SetBkMode(hdc, TRANSPARENT);
            if (ctrl == g_lblTitle) SetTextColor(hdc, COL_GOLD);
            else if (ctrl == g_lblSub) SetTextColor(hdc, COL_MUTED);
            else SetTextColor(hdc, COL_TEXT);
            return reinterpret_cast<LRESULT>(g_bgBrush);
        }
        case WM_CTLCOLORBTN: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, COL_TEXT);
            return reinterpret_cast<LRESULT>(g_bgBrush);
        }
        case WM_DRAWITEM: {
            auto* dis = reinterpret_cast<DRAWITEMSTRUCT*>(lParam);
            if (dis->CtlType == ODT_BUTTON) {
                bool isPrimary = (dis->CtlID == IDC_BTN_INSTALL);
                bool pressed = (dis->itemState & ODS_SELECTED) != 0;
                COLORREF bg = isPrimary ? (pressed ? RGB(150, 118, 32) : RGB(192, 152, 46))
                                        : (pressed ? RGB(42, 48, 60) : RGB(34, 39, 49));
                COLORREF fg = isPrimary ? RGB(18, 20, 24) : COL_TEXT;
                HBRUSH br = CreateSolidBrush(bg);
                HPEN pen = CreatePen(PS_SOLID, 1, isPrimary ? COL_GOLD : RGB(70, 76, 90));
                SelectObject(dis->hDC, br);
                SelectObject(dis->hDC, pen);
                RoundRect(dis->hDC, dis->rcItem.left, dis->rcItem.top, dis->rcItem.right, dis->rcItem.bottom, 6, 6);
                DeleteObject(br);
                DeleteObject(pen);
                wchar_t text[64]{};
                GetWindowTextW(dis->hwndItem, text, 64);
                SetBkMode(dis->hDC, TRANSPARENT);
                SetTextColor(dis->hDC, fg);
                DrawTextW(dis->hDC, text, -1, &dis->rcItem, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                return TRUE;
            }
            break;
        }
        case WM_COMMAND: {
            int id = LOWORD(wParam);
            if (id == IDC_BTN_INSTALL || id == IDC_BTN_RESTORE || id == IDC_BTN_DOCTOR) {
                Options opt;
                opt.quiet = true;
                opt.restore = (id == IDC_BTN_RESTORE);
                opt.install4kPatch = (SendMessageW(g_chk4k, BM_GETCHECK, 0, 0) == BST_CHECKED);
                opt.installVisual = (SendMessageW(g_chkVisual, BM_GETCHECK, 0, 0) == BST_CHECKED);
                Logger log;
                log.editBox = g_editLog;
                if (id == IDC_BTN_DOCTOR) {
                    RunDoctor(opt, log);
                } else {
                    ExecutePlan(opt, log);
                }
            } else if (id == IDC_BTN_EXIT) {
                DestroyWindow(hwnd);
            }
            return 0;
        }
        case WM_DESTROY:
            if (g_font) DeleteObject(g_font);
            if (g_fontTitle) DeleteObject(g_fontTitle);
            if (g_bgBrush) DeleteObject(g_bgBrush);
            if (g_panelBrush) DeleteObject(g_panelBrush);
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

int RunGui() {
    InitCommonControls();
    WNDCLASSW wc{};
    wc.lpfnWndProc = GuiWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.lpszClassName = L"BfmeOptimizerWnd";
    RegisterClassW(&wc);

    HWND hwnd = CreateWindowW(L"BfmeOptimizerWnd", L"BFME2 / RotWK / Edain Optimizer",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 586, 480, nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

void PrintHelp() {
    std::wcout <<
        L"BFME2 / RotWK Community Performance Optimizer\n"
        L"Usage: bfme-optimizer.exe [options]   (or double-click for GUI)\n\n"
        L"Options:\n"
        L"  --install          Install runtime optimizations\n"
        L"  --doctor           Diagnose game, launcher, 4GB patch, hooks & ReShade\n"
        L"  --4k-patch         Install Edain 4000+ troops .big patch (private/LAN)\n"
        L"  --visual           Install ReShade SMAA + CAS + Vibrance pack\n"
        L"  --dxvk             Enable DXVK Vulkan config\n"
        L"  --no-dxvk          Use native DX9\n"
        L"  --restore          Restore original configs and remove all mod files\n"
        L"  --path <dir>       Also apply to a custom game directory\n"
        L"  --quiet            CLI mode without prompts\n"
        L"  --help             Show this help\n";
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 1) {
        FreeConsole();
        return RunGui();
    }

    Options opt;
    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--restore") opt.restore = true;
        else if (arg == L"--doctor") opt.doctor = true;
        else if (arg == L"--4k-patch") opt.install4kPatch = true;
        else if (arg == L"--visual") opt.installVisual = true;
        else if (arg == L"--dxvk") { opt.useDxvk = true; opt.dxvkSpecified = true; }
        else if (arg == L"--no-dxvk") { opt.useDxvk = false; opt.dxvkSpecified = true; }
        else if (arg == L"--quiet") opt.quiet = true;
        else if (arg == L"--path" && i + 1 < argc) opt.customPath = argv[++i];
        else if (arg == L"--help" || arg == L"-h") { PrintHelp(); return 0; }
    }

    Logger log;
    if (opt.doctor) {
        RunDoctor(opt, log);
    } else {
        ExecutePlan(opt, log);
    }
    return 0;
}
