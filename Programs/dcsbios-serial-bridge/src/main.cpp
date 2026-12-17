/**
 * @file main.cpp
 * @brief Hornet Link — Win32 application entry point and bridge controller.
 *
 * @details
 * Receives cockpit state from the Hornet-native DCS exporter
 * (HornetLinkNative.lua, UDP 127.0.0.1:42003) into a CatalogState keyed by
 * catalogue id, and sends it to panels on COM ports using protocol v2
 * (COBS + CRC frames, see docs/PROTOCOL_V2.md). Each link may be a single USB
 * panel or an RS-485 bus master with slaves behind it; nodes subscribe to the
 * controls they need and only those are sent.
 *
 * Inputs from panels are validated against the catalogue, acknowledged, and
 * forwarded to the exporter on UDP 127.0.0.1:42004 as text lines.
 *
 * ### Threading model
 * | Thread | Responsibility |
 * |--------|----------------|
 * | UI thread (WndProc) | Win32 message loop, user interaction |
 * | Source worker (HornetNativeSource) | UDP receive, datagram parse, state dispatch |
 * | ReadPortThread (one per COM port) | Serial read, LinkSession (ACK/NACK, inputs) |
 *
 * @copyright Copyright 2016-2026 Hornet Link contributors.
 *            Licensed under the Apache License, Version 2.0.
 */

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shlwapi.h>
#include <commdlg.h>
#include <shellapi.h>

#include "HornetNativeLink.hpp"
#include "HornetNativeSource.hpp"
#include "LogPost.hpp"

// Set by CMake from project(VERSION); "dev" for ad-hoc builds.
#ifndef HORNET_LINK_VERSION
#define HORNET_LINK_VERSION "dev"
#endif
#define HORNET_LINK_WIDEN2(x) L##x
#define HORNET_LINK_WIDEN(x) HORNET_LINK_WIDEN2(x)
#define HORNET_LINK_VERSION_W HORNET_LINK_WIDEN(HORNET_LINK_VERSION)
#include "TextConv.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "comdlg32.lib")

namespace {

using namespace hornet_link;

// ─── Window message and control IDs ──────────────────────────────────────────

/// After the bridge starts, state-change logging is suppressed for this long
/// so the operator does not see the burst of cockpit-initialisation values
/// that arrives while a mission loads.
constexpr auto   kLogStartupSettleWindow = std::chrono::seconds(15);

constexpr int kHotkeyId  = 1;
constexpr int kBridgeStoppedMessage = WM_APP + 2;
constexpr UINT_PTR kLogFlushTimer = 42;
constexpr UINT_PTR kStatusRefreshTimer = 43;
constexpr UINT_PTR kLogFlushIntervalMs = 50;
constexpr UINT_PTR kStatusRefreshIntervalMs = 250;
constexpr size_t kMaxPendingUiLines = 2000;
constexpr size_t kMaxUiDisplayLines = 400;
/// Maximum number of lines retained in the in-memory logBuffer.
/// Older lines are silently dropped. Use stream-to-disk capture for full retention.
constexpr size_t kMaxLogBufferLines = 5000;

constexpr UINT_PTR kControlMode       = 1001;
constexpr UINT_PTR kControlPorts      = 1002;
constexpr UINT_PTR kControlAutoDetect = 1003;
constexpr UINT_PTR kControlToggle     = 1004;
constexpr UINT_PTR kControlStatus     = 1005;
constexpr UINT_PTR kControlLog        = 1006;
constexpr UINT_PTR kControlDryRun     = 1007;
constexpr UINT_PTR kControlExportLog  = 1008;
constexpr UINT_PTR kControlLogChanges = 1009;
constexpr UINT_PTR kControlSelfTest   = 1010;
constexpr UINT_PTR kControlRawKnobs         = 1011;
constexpr UINT_PTR kControlRawGauges        = 1012;
constexpr UINT_PTR kControlLogDiagnostics   = 1013; ///< Transport Diagnostics log channel checkbox
constexpr UINT_PTR kControlCapture          = 1014; ///< Start / Stop stream-to-disk capture button
constexpr UINT_PTR kControlModeSimBtn       = 1015; ///< "Sim" mode toolbar button
constexpr UINT_PTR kControlModeLampTestBtn  = 1016; ///< "Lamp Test" mode toolbar button
constexpr UINT_PTR kControlModeMainBtn      = 1017; ///< "Maintenance" mode toolbar button
constexpr UINT_PTR kControlModeWiringBtn    = 1018; ///< "Wiring Test" mode toolbar button
constexpr UINT_PTR kControlNodes            = 1019; ///< "Show Nodes" button

// ─── Dark-theme colours ───────────────────────────────────────────────────────
constexpr COLORREF kColorBg        = RGB(26,  28,  34);
constexpr COLORREF kColorPanel     = RGB(44,  48,  56);
constexpr COLORREF kColorText      = RGB(225, 230, 240);
constexpr COLORREF kColorTextMuted = RGB(155, 165, 180);
constexpr COLORREF kColorInputBg   = RGB(35,  38,  46);
constexpr COLORREF kColorButtonBg  = RGB(30,  33,  40);

// ─── Bridge mode ──────────────────────────────────────────────────────────────

/**
 * @brief Hub operating mode, broadcast to every link as a protocol v2 MODE frame.
 * Values are the protocol's MODE_* constants.
 */
enum class BridgeMode : uint8_t {
    Sim         = hn::MODE_SIM,          ///< Live DCS data; inputs forwarded to DCS
    LampTest    = hn::MODE_LAMP_TEST,    ///< All outputs on; inputs not forwarded
    Maintenance = hn::MODE_MAINTENANCE,  ///< Panel self-check; DCS not required
    WiringTest  = hn::MODE_WIRING_TEST,  ///< Inputs logged by name, not forwarded
};

// ─── Config / startup structs ─────────────────────────────────────────────────

/**
 * @brief Runtime configuration for one bridge session.
 *
 * Assembled from the UI controls when the operator clicks Start, then passed
 * to BridgeController::Start(). Immutable for the lifetime of the session.
 */
struct BridgeConfig {
    BridgeMode    initialMode    = BridgeMode::Sim;           ///< Starting hub mode
    bool dryRun           = false;    ///< True → parse exporter data but open no COM ports
    bool logStateChanges  = false;    ///< True → emit state-change lines to the operator log
    bool logRawKnobsDials = true;     ///< True → also log axis (potentiometer) controls
    bool logRawGauges     = false;    ///< True → also log gauge outputs
    bool logDiagnostics   = false;    ///< True → emit transport diagnostics and frame decodes
    std::vector<int> comPorts;        ///< Ordered list of COM port numbers to open
};

/**
 * @brief Command-line options applied once at application startup.
 *
 * Parsed by ParseStartupOptions() from GetCommandLineW() and used to
 * pre-populate UI controls and optionally trigger auto-start.
 */
struct StartupOptions {
    bool autoStart = false;    ///< True → call Start() immediately after window creation
    bool dryRun    = false;    ///< Pre-check the dry-run checkbox
    std::optional<std::vector<int>> ports;    ///< Pre-fill the COM ports field
};

// ─── Utility helpers ─────────────────────────────────────────────────────────

/**
 * @brief Post a timestamped message to the UI log via the window message queue.
 *
 * @details
 * Allocates a `std::wstring` on the heap and sends its address as the LPARAM
 * of a `kLogMessage` (WM_APP+1) message. The WndProc takes ownership and
 * deletes the string after appending it to the log text buffer.
 *
 * Safe to call from any thread — PostMessage is thread-safe on Win32.
 *
 * @param hwnd     Target window handle.
 * @param message  Text to display (without timestamp or line ending).
 */
void PostLog(HWND hwnd, const std::wstring& message) {
    auto now = std::chrono::system_clock::now();
    auto time = std::chrono::system_clock::to_time_t(now);
    struct tm timeinfo;
    localtime_s(&timeinfo, &time);
    wchar_t timestamp[32];
    wcsftime(timestamp, sizeof(timestamp) / sizeof(wchar_t), L"[%H:%M:%S]", &timeinfo);
    PostLogLine(hwnd, std::wstring(timestamp) + L" " + message + L"\r\n");
}

std::wstring Trim(const std::wstring& input) {
    size_t start = 0;
    while (start < input.size() && iswspace(input[start])) ++start;
    size_t end = input.size();
    while (end > start && iswspace(input[end - 1])) --end;
    return input.substr(start, end - start);
}

// Forward declarations for helpers used by config functions below.
std::vector<int> ParsePorts(const std::wstring& raw);
std::wstring     JoinPorts(const std::vector<int>& ports);

std::vector<int> ParsePorts(const std::wstring& raw) {
    std::wstring s = raw;
    std::replace(s.begin(), s.end(), L';', L',');
    std::replace(s.begin(), s.end(), L' ', L',');
    std::vector<int> ports;
    std::wstringstream ss(s);
    std::wstring chunk;
    while (std::getline(ss, chunk, L',')) {
        chunk = Trim(chunk);
        if (chunk.empty()) continue;
        int v = _wtoi(chunk.c_str());
        if (v > 0 && std::find(ports.begin(), ports.end(), v) == ports.end())
            ports.push_back(v);
    }
    return ports;
}

bool StartsWithI(const std::wstring& value, const std::wstring& prefix) {
    if (value.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i)
        if (towlower(value[i]) != towlower(prefix[i])) return false;
    return true;
}

StartupOptions ParseStartupOptions() {
    StartupOptions opt;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return opt;
    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--autostart") { opt.autoStart = true; continue; }
        if (arg == L"--dry-run")   { opt.dryRun    = true; continue; }
        if (StartsWithI(arg, L"--ports=")) {
            opt.ports = ParsePorts(arg.substr(8)); continue;
        }
        int p = _wtoi(arg.c_str());
        if (p > 0) opt.ports = std::vector<int>{p};
    }
    LocalFree(argv);
    return opt;
}

// ─── Saved config (hornet-link.ini beside the executable) ─────────────────────

/// Returns the full path to `hornet-link.ini` placed next to the executable.
static std::wstring GetConfigFilePath() {
    wchar_t exePath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::wstring path(exePath);
    size_t slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos)
        path.resize(slash + 1);
    path += L"hornet-link.ini";
    return path;
}

static constexpr wchar_t kIniSection[] = L"HornetLink";

/**
 * @brief Load persisted settings into @p opts, skipping any field already set
 *        by a command-line argument.  No-op if the INI file does not exist yet.
 */
static void LoadSavedConfig(StartupOptions& opts) {
    std::wstring ini = GetConfigFilePath();
    if (GetFileAttributesW(ini.c_str()) == INVALID_FILE_ATTRIBUTES) return; // first run

    if (!opts.ports.has_value()) {
        wchar_t buf[256] = {};
        GetPrivateProfileStringW(kIniSection, L"ports", L"", buf, 256, ini.c_str());
        auto p = ParsePorts(buf);
        if (!p.empty()) opts.ports = std::move(p);
    }
}

/**
 * @brief Persist the settings from a successfully-started session so they are
 *        pre-filled on the next launch.
 */
static void SaveCurrentConfig(const BridgeConfig& cfg) {
    std::wstring ini = GetConfigFilePath();
    WritePrivateProfileStringW(kIniSection, L"ports",
        JoinPorts(cfg.comPorts).c_str(), ini.c_str());
}

std::vector<int> DetectAvailableComPorts() {
    std::vector<int> ports;
    for (int i = 1; i <= 256; ++i) {
        wchar_t name[16] = {}, path[512] = {};
        swprintf_s(name, L"COM%d", i);
        if (QueryDosDeviceW(name, path, static_cast<DWORD>(std::size(path))) != 0)
            ports.push_back(i);
    }
    return ports;
}

std::wstring JoinPorts(const std::vector<int>& ports) {
    std::wstringstream out;
    for (size_t i = 0; i < ports.size(); ++i) {
        if (i > 0) out << L", ";
        out << ports[i];
    }
    return out.str();
}

/**
 * @brief Write all of @p size bytes to a serial handle.
 * @return True only if WriteFile succeeded and wrote every byte.
 */
bool WriteAll(HANDLE h, const void* data, size_t size) {
    DWORD written = 0;
    return WriteFile(h, data, static_cast<DWORD>(size), &written, nullptr) &&
           written == static_cast<DWORD>(size);
}

bool ConfigureSerialPort(HANDLE h) {
    DCB dcb = {};
    dcb.DCBlength = sizeof(DCB);
    if (!GetCommState(h, &dcb)) return false;
    dcb.BaudRate     = 250000;
    dcb.ByteSize     = 8;
    dcb.Parity       = NOPARITY;
    dcb.StopBits     = ONESTOPBIT;
    dcb.fDtrControl  = DTR_CONTROL_DISABLE;
    dcb.fRtsControl  = RTS_CONTROL_DISABLE;
    if (!SetCommState(h, &dcb)) return false;
    COMMTIMEOUTS ct = {};
    ct.ReadIntervalTimeout        = MAXDWORD;
    ct.ReadTotalTimeoutMultiplier = 0;
    ct.ReadTotalTimeoutConstant   = 0;
    ct.WriteTotalTimeoutMultiplier= 0;
    ct.WriteTotalTimeoutConstant  = 50;
    return SetCommTimeouts(h, &ct) == TRUE;
}

// ─── OnlineAverage ────────────────────────────────────────────────────────────

/**
 * @brief Thread-safe incremental mean tracker using Welford's online algorithm.
 *
 * @details
 * Welford's algorithm computes a running mean without accumulating a sum,
 * which avoids catastrophic cancellation for large sample counts:
 * @code
 *   new_mean = old_mean + (x - old_mean) / n
 * @endcode
 *
 * @thread_safety
 * update() and reset() are serialised by an internal mutex so concurrent
 * writers (e.g. several port writes) never lose samples. Readers use the
 * atomic fields directly without locking; a reader may observe a count that
 * is one ahead of the mean, which is acceptable for instrumentation.
 */
struct OnlineAverage {
    std::atomic<uint64_t> count{0}; ///< Number of samples observed so far
    std::atomic<uint64_t> mean{0};  ///< Current running mean (integer microseconds)
    std::atomic<uint64_t> max{0};   ///< Maximum sample value observed

    /**
     * @brief Add a new sample to the running statistics.
     * @param sample  The new measurement to incorporate (microseconds).
     */
    void update(uint64_t sample) {
        std::lock_guard<std::mutex> lock(updateMutex_);
        uint64_t n    = ++count;
        uint64_t prev = mean.load(std::memory_order_relaxed);
        int64_t  delta = static_cast<int64_t>(sample) - static_cast<int64_t>(prev);
        mean.store(static_cast<uint64_t>(static_cast<int64_t>(prev) + delta / static_cast<int64_t>(n)),
                   std::memory_order_relaxed);
        uint64_t curMax = max.load(std::memory_order_relaxed);
        if (sample > curMax)
            max.store(sample, std::memory_order_relaxed);
    }

    /// Reset all statistics to zero.
    void reset() {
        std::lock_guard<std::mutex> lock(updateMutex_);
        count = 0; mean = 0; max = 0;
    }

private:
    std::mutex updateMutex_;
};

// ─── BridgeController ─────────────────────────────────────────────────────────

/**
 * @brief Runs one bridge session: the Hornet-native exporter on one side and
 *        protocol v2 COM ports on the other.
 *
 * @details
 * Lifecycle:
 * 1. Construct with the parent HWND (used for PostLog()).
 * 2. Call Start() with a fully populated BridgeConfig. Returns false on error.
 * 3. HornetNativeSource receives HornetLinkNative.lua datagrams on
 *    127.0.0.1:42003 and calls OnFrameSync() on its worker thread.
 * 4. One read thread per COM port feeds bytes into that port's LinkSession,
 *    which answers with ACK/NACK frames and reports validated inputs. Inputs
 *    are sent to DCS on 127.0.0.1:42004.
 * 5. Call Stop() (or let the destructor do it) to tear everything down.
 *
 * ### Threading
 * | Thread | Created by | Runs |
 * |--------|-----------|------|
 * | Source worker | HornetNativeSource::connect() | UDP recv → CatalogState → OnFrameSync |
 * | ReadPortThread | OpenSerialPorts() | One per COM port: serial read → LinkSession |
 *
 * A LinkSession is not thread-safe, so every call into one (feed, sendState,
 * setMode, nodes) holds that port's mutex. The CatalogState is only touched on
 * the source worker thread.
 */
class BridgeController {
public:
    /**
     * @brief Snapshot of dispatch timing metrics for the status bar.
     * All values are in microseconds.
     */
    struct DispatchMetricsSnapshot {
        uint64_t framesObserved         = 0; ///< Exporter datagrams processed since Start()
        uint64_t framesWithSerialWrites = 0; ///< Datagrams that produced at least one serial write
        uint64_t avgDispatchUs          = 0; ///< Running mean time between datagrams (µs)
        uint64_t maxDispatchUs          = 0; ///< Peak time between datagrams (µs)
        uint64_t avgPortWriteUs         = 0; ///< Running mean per-port WriteFile() latency (µs)
        uint64_t maxPortWriteUs         = 0; ///< Peak per-port WriteFile() latency (µs)
    };

    explicit BridgeController(HWND hwnd) : hwnd_(hwnd) {}
    ~BridgeController() { Stop(); }

    BridgeController(const BridgeController&) = delete;
    BridgeController& operator=(const BridgeController&) = delete;

    /**
     * @brief Start a bridge session.
     * @return True on success; false if no port could be opened, the UDP
     *         ports could not be bound, or the session is already running.
     */
    bool Start(const BridgeConfig& config) {
        if (running_) return false;

        if (!config.dryRun && config.comPorts.empty()) {
            PostLog(hwnd_, L"No COM ports specified.");
            return false;
        }

        config_ = config;
        liveLogChanges_.store(config.logStateChanges,    std::memory_order_relaxed);
        liveLogRawKnobs_.store(config.logRawKnobsDials,  std::memory_order_relaxed);
        liveLogRawGauges_.store(config.logRawGauges,     std::memory_order_relaxed);
        liveLogDiagnostics_.store(config.logDiagnostics, std::memory_order_relaxed);
        logStateChangesArmedAt_ = std::chrono::steady_clock::now() + kLogStartupSettleWindow;
        logStateChangesArmedNoticeSent_ = false;
        currentMode_ = config.initialMode;
        firstFrameNoticeSent_ = false;
        lastHeaderLogged_ = {};
        frameCounter_ = 0;
        dispatchFramesWithWrites_ = 0;
        dispatchMetrics_.reset();
        portWriteMetrics_.reset();
        haveLastFrameTime_ = false;

        source_ = std::make_unique<hornet_native::HornetNativeSource>();
        source_->log = [this](const std::string& line) { PostLog(hwnd_, Utf8ToWide(line)); };
        source_->onFrameSync = [this](const hornet_native::DatagramHeader& header,
                                      const std::vector<uint16_t>& dirty) {
            OnFrameSync(header, dirty);
        };

        running_ = true;
        startedAt_ = std::chrono::steady_clock::now();

        if (!OpenSerialPorts() || !source_->connect()) {
            Teardown();
            return false;
        }

        PostStartupReadinessSummary();
        PostLog(hwnd_, L"Bridge started.");
        return true;
    }

    /// Stop the session and release all resources. Safe to call repeatedly.
    void Stop() {
        const bool hadWork = running_ || !ports_.empty();
        Teardown();
        if (hadWork) PostLog(hwnd_, L"Bridge stopped.");
    }

    bool IsRunning() const { return running_; }

    /// Update the log channels while running (UI thread).
    void SetLoggingFlags(bool logChanges, bool logRawKnobs, bool logRawGauges, bool logDiagnostics) {
        liveLogChanges_.store(logChanges,         std::memory_order_relaxed);
        liveLogRawKnobs_.store(logRawKnobs,       std::memory_order_relaxed);
        liveLogRawGauges_.store(logRawGauges,     std::memory_order_relaxed);
        liveLogDiagnostics_.store(logDiagnostics, std::memory_order_relaxed);
    }

    /**
     * @brief Broadcast a protocol v2 MODE frame to every link.
     *
     * Inputs are only forwarded to DCS in Sim mode; in Wiring Test mode each
     * input is logged by name instead. LinkSession enforces both.
     */
    void SetMode(BridgeMode mode) {
        currentMode_ = mode;
        for (auto& port : ports_) {
            std::lock_guard<std::mutex> lock(port->mutex);
            port->link.session.setMode(static_cast<uint8_t>(mode));
        }
        PostLog(hwnd_, std::wstring(L"Hub mode set to: ") + ModeToText(mode));
    }

    BridgeMode GetMode() const { return currentMode_; }

    DispatchMetricsSnapshot GetDispatchMetrics() const {
        return DispatchMetricsSnapshot{
            dispatchMetrics_.count.load(),
            dispatchFramesWithWrites_.load(),
            dispatchMetrics_.mean.load(),
            dispatchMetrics_.max.load(),
            portWriteMetrics_.mean.load(),
            portWriteMetrics_.max.load(),
        };
    }

    /// Log every link and the nodes behind it (UI thread).
    void LogNodeSummary() {
        if (ports_.empty()) {
            PostLog(hwnd_, L"No COM ports open.");
            return;
        }
        for (auto& port : ports_) {
            std::lock_guard<std::mutex> lock(port->mutex);
            std::wstringstream head;
            head << L"COM" << port->comPort << L": "
                 << (port->link.v2Confirmed() ? L"protocol v2" : L"no v2 reply yet");
            const auto& c = port->link.session.counters();
            head << L" (frames " << c.frames << L", CRC errors " << c.crcErrors << L")";
            PostLog(hwnd_, head.str());
            for (const auto& kv : port->link.session.nodes()) {
                const auto& node = kv.second;
                std::wstringstream m;
                m << L"  " << Utf8ToWide(hornet_native::addressName(node.address)) << L" ";
                m << (node.haveHello ? Utf8ToWide(node.hello.name) : std::wstring(L"(no HELLO)"));
                m << (node.online ? L"" : L" [offline]");
                if (node.catalogMismatch) m << L" [catalogue mismatch]";
                PostLog(hwnd_, m.str());
            }
        }
    }

    /**
     * @brief In-process self-test of the native path with synthetic data.
     *
     * Parses an exporter datagram, encodes it as STATE frames and decodes them
     * back, and checks input validation and the exporter input line.
     */
    void RunSelfTest() {
        using namespace hornet_native;
        PostLog(hwnd_, L"--- Self-Test Begin ---");
        bool pass = true;
        auto fail = [&](const wchar_t* msg) { PostLog(hwnd_, msg); pass = false; };

        Hornet::ControlInfo sw{};
        if (!Hornet::findControlByName("MASTER_ARM.MASTER_ARM", sw)) {
            fail(L"  FAIL: MASTER_ARM.MASTER_ARM missing from the catalogue.");
        } else {
            char head[64];
            std::snprintf(head, sizeof(head), "HLN 2 0x%08X FA-18C_hornet 1 1\n",
                          static_cast<unsigned>(Hornet::kCatalogHash));
            char line[16];
            std::snprintf(line, sizeof(line), "%04X=1\n", static_cast<unsigned>(sw.id));
            CatalogState state;
            DatagramHeader header;
            ParseStats stats;
            if (parseExporterDatagram(std::string(head) + line, state, header, stats) != ParseResult::Ok)
                fail(L"  FAIL: exporter datagram was not accepted.");
            else if (!state.get(sw.id) || state.get(sw.id)->number != 1)
                fail(L"  FAIL: exporter datagram did not update the state.");

            uint8_t seq = 0;
            const auto frames = buildStateFrames(state, {sw.id}, hn::ADDR_BROADCAST, seq);
            hn::FrameDecoder decoder;
            int decoded = 0;
            for (const auto& f : frames)
                for (uint8_t b : f)
                    if (decoder.feed(b) == hn::FrameDecoder::Result::Frame) ++decoded;
            if (decoded != 1) fail(L"  FAIL: STATE frame did not decode back.");

            hn::InputRecord in;
            in.id = sw.id;
            in.action = hn::ACTION_SET_POSITION;
            in.arg = 1;
            if (validateInput(in) != 0) fail(L"  FAIL: valid input was refused.");
            in.arg = 200;
            if (validateInput(in) == 0) fail(L"  FAIL: out-of-range input was accepted.");
        }

        PostLog(hwnd_, pass ? L"  PASS: all checks passed." : L"  Some checks FAILED — see above.");
        PostLog(hwnd_, L"--- Self-Test End ---");
    }

    static const wchar_t* ModeToText(BridgeMode mode) {
        switch (mode) {
        case BridgeMode::Sim:         return L"Sim";
        case BridgeMode::LampTest:    return L"Lamp Test";
        case BridgeMode::Maintenance: return L"Maintenance";
        case BridgeMode::WiringTest:  return L"Wiring Test";
        }
        return L"Unknown";
    }

private:
    /// One open COM port speaking protocol v2.
    struct SerialPort {
        int comPort = 0;
        HANDLE handle = INVALID_HANDLE_VALUE;
        hornet_native::NativeLinkNegotiator link; ///< Guarded by mutex
        std::mutex mutex;
        std::thread readThread;
        std::atomic<bool> readRunning{false};
        bool helloTimeoutLogged = false; ///< Read thread only

        SerialPort() = default;
        SerialPort(const SerialPort&) = delete;
        SerialPort& operator=(const SerialPort&) = delete;
    };

    // ── Serial ports ─────────────────────────────────────────────────────────

    bool OpenSerialPorts() {
        if (config_.dryRun) {
            PostLog(hwnd_, L"Dry-run: COM ports not opened (exporter data is still parsed and logged).");
            return true;
        }
        for (int comPort : config_.comPorts) {
            wchar_t path[32] = {};
            swprintf_s(path, L"\\\\.\\COM%d", comPort);
            HANDLE portHandle = CreateFileW(path, GENERIC_READ | GENERIC_WRITE,
                                            0, nullptr, OPEN_EXISTING, 0, nullptr);
            if (portHandle == INVALID_HANDLE_VALUE) {
                std::wstringstream m;
                m << L"Failed to open COM" << comPort << L" (err " << GetLastError() << L").";
                PostLog(hwnd_, m.str());
                continue;
            }
            if (!ConfigureSerialPort(portHandle)) {
                std::wstringstream m;
                m << L"Failed to configure COM" << comPort << L".";
                PostLog(hwnd_, m.str());
                CloseHandle(portHandle);
                continue;
            }
            auto port = std::make_unique<SerialPort>();
            port->comPort = comPort;
            port->handle = portHandle;
            WireLink(*port);
            {
                std::lock_guard<std::mutex> lock(port->mutex);
                port->link.session.setMode(static_cast<uint8_t>(currentMode_.load()));
                port->link.start();
            }
            port->readRunning = true;
            port->readThread = std::thread(&BridgeController::ReadPortThread, this, port.get());
            ports_.push_back(std::move(port));
        }
        if (ports_.empty()) PostLog(hwnd_, L"No COM ports could be opened.");
        return !ports_.empty();
    }

    /// Connect a port's LinkSession callbacks to the serial handle, DCS and the log.
    void WireLink(SerialPort& port) {
        SerialPort* p = &port;
        auto& session = port.link.session;
        // Called with p->mutex held (every LinkSession call is made under it).
        session.write = [this, p](const uint8_t* data, size_t size) {
            const auto t0 = std::chrono::steady_clock::now();
            const bool ok = WriteAll(p->handle, data, size);
            portWriteMetrics_.update(static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - t0).count()));
            if (!ok) {
                std::wstringstream m;
                m << L"Write failed on COM" << p->comPort << L".";
                PostLog(hwnd_, m.str());
            }
        };
        session.onInput = [this, p](uint8_t src, const hn::InputRecord& r) {
            const bool sent = source_ && source_->sendInput(r);
            std::wstringstream m;
            m << L"COM" << p->comPort << L" " << Utf8ToWide(hornet_native::addressName(src))
              << L" \u2192 DCS: " << Utf8ToWide(hornet_native::describeInput(r));
            if (!sent) m << L" (not sent)";
            PostLog(hwnd_, m.str());
        };
        session.log = [this, p](const std::string& line) {
            // Catalogue warnings and wiring-test lines always reach the
            // operator; the per-frame decode is a diagnostics channel.
            const bool important = line.rfind("WARNING", 0) == 0 || line.rfind("WIRING", 0) == 0;
            if (!important && !liveLogDiagnostics_.load(std::memory_order_relaxed)) return;
            std::wstringstream m;
            m << L"COM" << p->comPort << L": " << Utf8ToWide(line);
            PostLog(hwnd_, m.str());
        };
    }

    /**
     * @brief Read thread for one COM port.
     *
     * Feeds received bytes into the LinkSession, and re-sends HELLO_REQUEST
     * until a v2 frame arrives (the board may still be booting). The first
     * timeout on a port is logged once.
     */
    void ReadPortThread(SerialPort* port) {
        COMMTIMEOUTS ct = {};
        ct.ReadIntervalTimeout        = 20;
        ct.ReadTotalTimeoutMultiplier = 0;
        ct.ReadTotalTimeoutConstant   = 100;
        ct.WriteTotalTimeoutConstant  = 50;
        SetCommTimeouts(port->handle, &ct);

        std::vector<uint8_t> buf(512);
        bool confirmedLogged = false;
        while (port->readRunning) {
            DWORD bytesRead = 0;
            const BOOL ok = ReadFile(port->handle, buf.data(), static_cast<DWORD>(buf.size()),
                                     &bytesRead, nullptr);
            bool timedOut = false;
            bool confirmed = false;
            {
                std::lock_guard<std::mutex> lock(port->mutex);
                if (ok && bytesRead > 0) port->link.feed(buf.data(), bytesRead);
                timedOut = port->link.poll();
                if (timedOut) port->link.start(); // ask again
                confirmed = port->link.v2Confirmed();
            }
            if (timedOut && !port->helloTimeoutLogged) {
                port->helloTimeoutLogged = true;
                std::wstringstream m;
                m << L"COM" << port->comPort
                  << L": no protocol v2 reply yet. Is the board running Hornet.h firmware at 250000 baud? Still asking.";
                PostLog(hwnd_, m.str());
            }
            if (confirmed && !confirmedLogged) {
                confirmedLogged = true;
                std::wstringstream m;
                m << L"COM" << port->comPort << L": protocol v2 link up.";
                PostLog(hwnd_, m.str());
            }
            if (!ok) {
                const DWORD err = GetLastError();
                std::wstringstream m;
                m << L"COM" << port->comPort << L": read failed (err " << err << L"); port closed.";
                PostLog(hwnd_, m.str());
                break;
            }
        }
    }

    void CloseSerialPorts() {
        for (auto& port : ports_) {
            port->readRunning = false;
            if (port->readThread.joinable()) port->readThread.join();
            if (port->handle != INVALID_HANDLE_VALUE) {
                CloseHandle(port->handle);
                port->handle = INVALID_HANDLE_VALUE;
            }
        }
        ports_.clear();
    }

    /**
     * @brief Stop every thread, then free what they used.
     *
     * Read threads call into source_ (inputs) and the source thread walks
     * ports_ (state), so both kinds of thread are joined before either the
     * port list or the source is destroyed.
     */
    void Teardown() {
        std::lock_guard<std::mutex> lock(resourceMutex_);
        running_ = false;
        for (auto& port : ports_) {
            port->readRunning = false;
            if (port->readThread.joinable()) port->readThread.join();
        }
        if (source_) source_->disconnect();
        CloseSerialPorts();
        source_.reset();
    }

    // ── Exporter data → panels ───────────────────────────────────────────────

    /// Called on the source worker thread for every accepted exporter datagram.
    void OnFrameSync(const hornet_native::DatagramHeader& header, const std::vector<uint16_t>& dirty) {
        const uint64_t fc = ++frameCounter_;

        if (!firstFrameNoticeSent_.exchange(true)) {
            const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - startedAt_).count();
            std::wstringstream m;
            m << L"Exporter data: first datagram after " << elapsedMs << L" ms.";
            PostLog(hwnd_, m.str());
        }
        LogHeaderChanges(header);

        const uint64_t writes = DispatchState(dirty);
        UpdateDispatchMetrics(writes);
        LogStateChanges(dirty);

        if (liveLogDiagnostics_.load(std::memory_order_relaxed) && (fc == 1 || fc % 300 == 0)) {
            std::wstringstream m;
            m << (config_.dryRun ? L"Dry-run: " : L"Bridge: ") << fc << L" exporter datagrams processed.";
            PostLog(hwnd_, m.str());
        }
    }

    /// Tell the operator when the aircraft, activity or catalogue changes.
    void LogHeaderChanges(const hornet_native::DatagramHeader& header) {
        if (header.aircraft == lastHeaderLogged_.aircraft && header.active == lastHeaderLogged_.active &&
            header.catalogHash == lastHeaderLogged_.catalogHash)
            return;
        if (header.catalogHash != Hornet::kCatalogHash) {
            PostLog(hwnd_, L"WARNING: HornetLinkNative.lua was generated from a different control catalogue "
                           L"than this program. Copy the exporter from this release into Saved Games\\DCS\\Scripts.");
        }
        std::wstringstream m;
        m << L"Exporter: aircraft " << (header.aircraft.empty() ? std::wstring(L"(none)") : Utf8ToWide(header.aircraft))
          << (header.active ? L", active." : L", idle (not in a supported aircraft).");
        PostLog(hwnd_, m.str());
        lastHeaderLogged_ = header;
    }

    /// Send the changed ids (or everything, after a join or mode change) to every link.
    uint64_t DispatchState(const std::vector<uint16_t>& dirty) {
        if (config_.dryRun || !source_) return 0;
        const auto& state = source_->state();
        uint64_t writes = 0;
        for (auto& port : ports_) {
            std::lock_guard<std::mutex> lock(port->mutex);
            if (!port->link.v2Confirmed()) continue;
            auto& session = port->link.session;
            if (session.takeFullStateDue()) session.sendState(state, state.allIds());
            else if (!dirty.empty()) session.sendState(state, dirty);
            else continue;
            ++writes;
        }
        return writes;
    }

    /// Track the interval between exporter datagrams.
    void UpdateDispatchMetrics(uint64_t portWritesThisFrame) {
        const auto now = std::chrono::steady_clock::now();
        if (haveLastFrameTime_) {
            dispatchMetrics_.update(static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(now - lastFrameTime_).count()));
        }
        lastFrameTime_ = now;
        haveLastFrameTime_ = true;
        if (portWritesThisFrame > 0) ++dispatchFramesWithWrites_;
    }

    /// True when the control's kind is selected by the log channel checkboxes.
    bool ShouldLogControl(uint16_t id, bool logRawKnobs, bool logRawGauges) const {
        Hornet::ControlInfo row{};
        if (!Hornet::findControl(id, row)) return false;
        switch (static_cast<Hornet::Kind>(row.kind)) {
        case Hornet::Kind::Axis:  return logRawKnobs;
        case Hornet::Kind::Gauge: return logRawGauges;
        default:                  return true;
        }
    }

    /**
     * @brief Log controls that changed this datagram.
     *
     * Suppressed for @ref kLogStartupSettleWindow after Start() so the mission
     * load burst is not logged. At most 20 lines per datagram.
     */
    void LogStateChanges(const std::vector<uint16_t>& dirty) {
        if (!liveLogChanges_.load(std::memory_order_relaxed) || dirty.empty() || !source_) return;
        if (std::chrono::steady_clock::now() < logStateChangesArmedAt_) return;
        if (!logStateChangesArmedNoticeSent_) {
            logStateChangesArmedNoticeSent_ = true;
            PostLog(hwnd_, L"State-change logging armed (startup settle complete).");
            return; // this datagram may still carry the settle burst
        }

        const bool logRawKnobs  = liveLogRawKnobs_.load(std::memory_order_relaxed);
        const bool logRawGauges = liveLogRawGauges_.load(std::memory_order_relaxed);
        const auto& state = source_->state();
        size_t changed = 0;
        size_t emitted = 0;
        for (uint16_t id : dirty) {
            if (!ShouldLogControl(id, logRawKnobs, logRawGauges)) continue;
            const hornet_native::Value* v = state.get(id);
            if (!v) continue;
            ++changed;
            if (emitted >= 20) continue;
            std::string text = v->kind == hn::VALUE_TEXT ? "\"" + v->text + "\""
                                                          : hornet_native::valueText(id, v->number);
            PostLog(hwnd_, L"  " + Utf8ToWide(hornet_native::controlName(id)) + L" = " + Utf8ToWide(text));
            ++emitted;
        }
        if (changed > emitted) {
            std::wstringstream m;
            m << L"  ... and " << (changed - emitted) << L" more changes.";
            PostLog(hwnd_, m.str());
        }
    }

    void PostStartupReadinessSummary() {
        PostLog(hwnd_, L"=== Startup Readiness ===");
        PostLog(hwnd_, L"Source: HornetLinkNative.lua, state on 127.0.0.1:42003, inputs to 127.0.0.1:42004");
        PostLog(hwnd_, L"Exporter data: waiting for the first datagram (start a mission in DCS)...");
        std::wstringstream cat;
        cat << L"Control catalogue: " << Hornet::kCatalogControlCount << L" controls, hash 0x"
            << std::hex << std::uppercase << std::setw(8) << std::setfill(L'0')
            << static_cast<unsigned>(Hornet::kCatalogHash);
        PostLog(hwnd_, cat.str());
        std::wstringstream com;
        com << L"COM ports: opened " << ports_.size() << L" / requested " << config_.comPorts.size()
            << L"; asking each for a protocol v2 HELLO.";
        PostLog(hwnd_, com.str());
        PostLog(hwnd_, std::wstring(L"Hub mode: ") + ModeToText(currentMode_));
        PostLog(hwnd_, L"=========================");
    }

    // ── Members ──────────────────────────────────────────────────────────────

    HWND hwnd_ = nullptr;
    BridgeConfig config_;
    std::unique_ptr<hornet_native::HornetNativeSource> source_;
    std::vector<std::unique_ptr<SerialPort>> ports_;
    std::atomic<bool> running_{false};
    std::mutex resourceMutex_;
    std::atomic<BridgeMode> currentMode_{BridgeMode::Sim};
    std::chrono::steady_clock::time_point startedAt_ = std::chrono::steady_clock::now();
    std::atomic<bool> firstFrameNoticeSent_{false};

    // Source worker thread only
    hornet_native::DatagramHeader lastHeaderLogged_;
    std::chrono::steady_clock::time_point lastFrameTime_{};
    bool haveLastFrameTime_ = false;
    std::chrono::steady_clock::time_point logStateChangesArmedAt_ = std::chrono::steady_clock::now();
    bool logStateChangesArmedNoticeSent_ = false;

    std::atomic<uint64_t> frameCounter_{0};
    std::atomic<uint64_t> dispatchFramesWithWrites_{0};
    OnlineAverage dispatchMetrics_;
    OnlineAverage portWriteMetrics_;

    // Written by the UI thread, read by worker threads
    std::atomic<bool> liveLogChanges_{false};
    std::atomic<bool> liveLogRawKnobs_{true};
    std::atomic<bool> liveLogRawGauges_{false};
    std::atomic<bool> liveLogDiagnostics_{false};
};

// ─── UI state ─────────────────────────────────────────────────────────────────

/**
 * @brief All Win32 window handles and runtime state for the main UI window.
 *
 * Owned by WinMain() and passed to WndProc() via SetWindowLongPtr/GWLP_USERDATA.
 * All members are accessed from the UI thread only, except where explicitly noted.
 */
struct UiState {
    // Window handles
    HWND sourceLabel       = nullptr; ///< "Source:" static label
    HWND portsLabel        = nullptr; ///< "COM Ports:" static label
    HWND hintLabel         = nullptr; ///< Usage hint label below the port field
    HWND sourceCombo       = nullptr; ///< Sim source selector (one entry today)
    HWND portsEdit         = nullptr; ///< COM port range text field (e.g. "3,5-7")
    HWND autoDetectButton  = nullptr; ///< "Auto-detect" button
    HWND toggleButton      = nullptr; ///< Start / Stop button
    HWND statusText        = nullptr; ///< Current bridge state label
    HWND dryRunCheckbox    = nullptr; ///< "Dry run (no serial writes)" checkbox
    HWND logChangesCheckbox= nullptr; ///< "Log state changes" checkbox
    HWND rawKnobsCheckbox  = nullptr; ///< "Log raw knobs/dials" checkbox
    HWND rawGaugesCheckbox = nullptr; ///< "Log raw gauges" checkbox
    HWND exportLogButton   = nullptr; ///< "Export Log…" button
    HWND selfTestButton    = nullptr; ///< "Self-test" button
    HWND logDiagnosticsCheckbox = nullptr; ///< "Log Diagnostics" channel toggle
    HWND captureButton     = nullptr; ///< "Start Capture" / "Stop Capture" stream-to-disk button
    HWND modeSimBtn        = nullptr; ///< "Sim" mode toolbar button
    HWND modeLampTestBtn   = nullptr; ///< "Lamp Test" mode toolbar button
    HWND modeMainBtn       = nullptr; ///< "Maintenance" mode toolbar button
    HWND modeWiringBtn     = nullptr; ///< "Wiring Test" mode toolbar button
    HWND nodesButton       = nullptr; ///< "Show Nodes" button
    HWND logText           = nullptr; ///< Scrolling read-only log edit control

    // GDI resources
    HFONT  uiFont          = nullptr; ///< Segoe UI 9pt font for all controls
    HBRUSH bgBrush         = nullptr; ///< Window background colour brush
    HBRUSH panelBrush      = nullptr; ///< Panel / groupbox background brush
    HBRUSH inputBrush      = nullptr; ///< Edit control background brush
    HBRUSH buttonBrush     = nullptr; ///< Button background brush

    // Runtime state
    bool activeDryRun         = false; ///< Whether the current run is a dry run
    std::wstring statusPrefix = L"Stopped"; ///< Prefix for the status label

    // Log buffer (UI-thread only)
    std::wstring logBuffer;            ///< Full accumulated log text in the edit control
    std::wstring pendingUiLog;         ///< Lines received but not yet flushed to the control
    bool logFlushScheduled = false;    ///< True while a WM_TIMER flush is pending
    size_t pendingUiLineCount = 0;     ///< Number of lines in pendingUiLog

    // Log flow metrics (UI-thread only)
    uint64_t droppedUiLines       = 0;   ///< Lines dropped due to queue overload
    uint64_t linesReceivedWindow  = 0;   ///< Lines received in the current metrics window
    uint64_t linesRenderedWindow  = 0;   ///< Lines rendered in the current metrics window
    double   linesReceivedPerSec  = 0.0; ///< Smoothed receive rate
    double   linesRenderedPerSec  = 0.0; ///< Smoothed render rate
    double   avgFlushMs           = 0.0; ///< Running average UI flush duration
    double   maxFlushMs           = 0.0; ///< Peak UI flush duration since last reset
    uint64_t flushCount           = 0;   ///< Total number of log flushes performed
    bool     queueOverloadNoticeShown = false; ///< Prevents repeated overload warnings
    std::chrono::steady_clock::time_point metricsWindowStartedAt = std::chrono::steady_clock::now(); ///< Window start for rate calc

    // Owned controller
    std::unique_ptr<BridgeController> controller; ///< Active bridge controller, or null if stopped
    StartupOptions startupOptions;                 ///< Parsed command-line options
    std::wofstream captureStream;                  ///< Open when stream-to-disk capture is active
};

// ─── Layout ───────────────────────────────────────────────────────────────────

/**
 * @brief Reposition all controls to fill the client area after a resize.
 *
 * Called on WM_SIZE. Uses a fixed left margin, label column, and row height;
 * the log edit control fills the remaining vertical space.
 */
void LayoutControls(UiState* state, int W, int H) {
    if (!state) return;
    const int margin = 16, gap = 8, rowH = 28;
    const int labelW = 62, modeW = 300, buttonW = 110, startW = 110, modeBtnW = 100;

    int y = margin;
    MoveWindow(state->sourceLabel, margin, y + 4, labelW, 20, TRUE);
    MoveWindow(state->sourceCombo, margin + labelW + 4, y, modeW, rowH + 220, TRUE);
    // Mode toolbar buttons (right-aligned on source row)
    int modeBtnX = W - margin - modeBtnW * 4 - gap * 3;
    MoveWindow(state->modeSimBtn,      modeBtnX,                         y, modeBtnW, rowH, TRUE);
    MoveWindow(state->modeLampTestBtn, modeBtnX + modeBtnW + gap,        y, modeBtnW, rowH, TRUE);
    MoveWindow(state->modeMainBtn,     modeBtnX + (modeBtnW + gap) * 2,  y, modeBtnW, rowH, TRUE);
    MoveWindow(state->modeWiringBtn,   modeBtnX + (modeBtnW + gap) * 3,  y, modeBtnW, rowH, TRUE);

    y += rowH + gap;
    int portsX = margin + labelW + 4;
    int rightW  = (buttonW + gap) + startW;
    int portsW  = std::max(120, W - portsX - margin - rightW - gap);
    MoveWindow(state->portsLabel,       margin,                        y + 4, labelW + 10, 20,   TRUE);
    MoveWindow(state->portsEdit,        portsX,                        y,     portsW,      rowH,  TRUE);
    MoveWindow(state->autoDetectButton, portsX + portsW + gap,         y,     buttonW,     rowH,  TRUE);
    MoveWindow(state->toggleButton,     portsX + portsW + gap*2 + buttonW, y, startW,      rowH,  TRUE);

    y += rowH + gap;
    MoveWindow(state->dryRunCheckbox,     margin,                      y + 2, 200, 22,    TRUE);
    MoveWindow(state->logChangesCheckbox, margin + 210,                y + 2, 200, 22,    TRUE);
    MoveWindow(state->exportLogButton,    std::max(margin, W - margin - buttonW - gap - buttonW), y - 2, buttonW, rowH, TRUE);
    MoveWindow(state->selfTestButton,     std::max(margin, W - margin - buttonW),                 y - 2, buttonW, rowH, TRUE);

    y += rowH;
    MoveWindow(state->rawKnobsCheckbox,      margin,       y + 2, 200, 22, TRUE);
    MoveWindow(state->rawGaugesCheckbox,     margin + 210, y + 2, 180, 22, TRUE);
    MoveWindow(state->logDiagnosticsCheckbox,margin + 400, y + 2, 170, 22, TRUE);
    MoveWindow(state->nodesButton,   std::max(margin, W - margin - buttonW - gap - buttonW), y - 2, buttonW, rowH, TRUE);
    MoveWindow(state->captureButton, std::max(margin, W - margin - buttonW), y - 2, buttonW, rowH, TRUE);

    y += rowH + gap + 16;
    int hintW = 220;
    int statusW = std::max(320, W - margin * 2 - hintW - gap);
    MoveWindow(state->statusText, margin, y, statusW, 26, TRUE);
    MoveWindow(state->hintLabel,  margin + statusW + gap, y, hintW, 26, TRUE);

    y += 28 + gap + 12;
    int logH = std::max(120, H - y - margin);
    MoveWindow(state->logText, margin, y, std::max(200, W - margin * 2), logH, TRUE);
}

// ─── Wnd helpers ──────────────────────────────────────────────────────────────

UiState* GetUiState(HWND hwnd) {
    return reinterpret_cast<UiState*>(GetWindowLongPtr(hwnd, GWLP_USERDATA));
}

size_t CountLogicalLines(const std::wstring& text) {
    if (text.empty()) return 0;

    size_t lines = 0;
    for (wchar_t ch : text) {
        if (ch == L'\n') ++lines;
    }
    return lines == 0 ? 1 : lines;
}

void UpdateStatusText(UiState* s) {
    if (!s || !s->statusText) return;

    if (!s->controller || !s->controller->IsRunning()) {
        SetWindowTextW(s->statusText, s->statusPrefix.c_str());
        return;
    }

    std::wstringstream status;
    status << s->statusPrefix
           << L" | q:" << s->pendingUiLineCount
           << L" drop:" << s->droppedUiLines
           << L" rx:" << std::fixed << std::setprecision(0) << s->linesReceivedPerSec << L"/s"
           << L" ui:" << std::fixed << std::setprecision(0) << s->linesRenderedPerSec << L"/s"
           << L" flush:" << std::fixed << std::setprecision(1) << s->avgFlushMs << L"/" << s->maxFlushMs << L" ms";

    if (s->controller) {
        auto dispatch = s->controller->GetDispatchMetrics();
        status << L" tx:" << std::fixed << std::setprecision(2)
               << (static_cast<double>(dispatch.avgDispatchUs) / 1000.0)
               << L"/" << (static_cast<double>(dispatch.maxDispatchUs) / 1000.0) << L" ms"
               << L" port:" << (static_cast<double>(dispatch.avgPortWriteUs) / 1000.0)
               << L"/" << (static_cast<double>(dispatch.maxPortWriteUs) / 1000.0) << L" ms";
    }

    if (s->pendingUiLineCount >= (kMaxPendingUiLines / 2) || s->droppedUiLines > 0) {
        status << L" [UI lag]";
    }

    SetWindowTextW(s->statusText, status.str().c_str());
}

void SetStatus(UiState* s, const std::wstring& t) {
    if (!s) return;
    s->statusPrefix = t;
    UpdateStatusText(s);
}

void ResetUiMetrics(UiState* s) {
    if (!s) return;

    s->pendingUiLineCount = 0;
    s->droppedUiLines = 0;
    s->linesReceivedWindow = 0;
    s->linesRenderedWindow = 0;
    s->linesReceivedPerSec = 0.0;
    s->linesRenderedPerSec = 0.0;
    s->avgFlushMs = 0.0;
    s->maxFlushMs = 0.0;
    s->flushCount = 0;
    s->queueOverloadNoticeShown = false;
    s->metricsWindowStartedAt = std::chrono::steady_clock::now();
}

void UpdateUiRates(UiState* s) {
    if (!s) return;

    auto now = std::chrono::steady_clock::now();
    std::chrono::duration<double> elapsed = now - s->metricsWindowStartedAt;
    if (elapsed.count() < 1.0) return;

    s->linesReceivedPerSec = static_cast<double>(s->linesReceivedWindow) / elapsed.count();
    s->linesRenderedPerSec = static_cast<double>(s->linesRenderedWindow) / elapsed.count();
    s->linesReceivedWindow = 0;
    s->linesRenderedWindow = 0;
    s->metricsWindowStartedAt = now;
}

void RecordUiFlush(UiState* s, size_t renderedLines, double flushMs) {
    if (!s) return;

    s->linesRenderedWindow += renderedLines;
    ++s->flushCount;
    double sampleCount = static_cast<double>(s->flushCount);
    s->avgFlushMs += (flushMs - s->avgFlushMs) / sampleCount;
    s->maxFlushMs = std::max(s->maxFlushMs, flushMs);
}

void ApplyFont(UiState* s, HWND c) {
    if (s && c && s->uiFont) SendMessage(c, WM_SETFONT, reinterpret_cast<WPARAM>(s->uiFont), TRUE);
}

void ScrollLogControlToBottom(UiState* s) {
    if (!s || !s->logText) return;

    int end = GetWindowTextLengthW(s->logText);
    SendMessage(s->logText, EM_SETSEL, end, end);
    SendMessage(s->logText, EM_SCROLLCARET, 0, 0);
    SendMessage(s->logText, WM_VSCROLL, SB_BOTTOM, 0);
}

void TrimLogControlToMaxLines(UiState* s) {
    if (!s || !s->logText) return;

    int n = GetWindowTextLengthW(s->logText);
    if (n <= 0) return;

    std::wstring text(static_cast<size_t>(n) + 1, L'\0');
    GetWindowTextW(s->logText, text.data(), n + 1);
    text.resize(static_cast<size_t>(n));

    size_t lineCount = CountLogicalLines(text);
    if (lineCount <= kMaxUiDisplayLines) return;

    size_t linesToDrop = lineCount - kMaxUiDisplayLines;
    size_t cutPos = 0;
    while (cutPos < text.size() && linesToDrop > 0) {
        if (text[cutPos] == L'\n') {
            --linesToDrop;
        }
        ++cutPos;
    }

    if (cutPos > 0) {
        SendMessage(s->logText, EM_SETSEL, 0, static_cast<LPARAM>(cutPos));
        SendMessage(s->logText, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(L""));
        ScrollLogControlToBottom(s);
    }
}

void AppendToLogControl(UiState* s, const std::wstring& text) {
    if (!s || !s->logText) return;

    // Update the edit control as one visual transaction. We do briefly select
    // the oldest text while trimming the ring buffer, but suppress redraw until
    // the control is re-anchored at the newest line so the user never sees the
    // thumb or caret jump to the top mid-update.
    SendMessage(s->logText, WM_SETREDRAW, FALSE, 0);
    int n = GetWindowTextLengthW(s->logText);
    SendMessage(s->logText, EM_SETSEL, n, n);
    SendMessage(s->logText, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(text.c_str()));
    TrimLogControlToMaxLines(s);
    ScrollLogControlToBottom(s);
    SendMessage(s->logText, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(s->logText, nullptr, TRUE);
    UpdateWindow(s->logText);
}

void AppendToLog(UiState* s, const std::wstring& text) {
    s->logBuffer += text;
    AppendToLogControl(s, text);
}

bool WriteUtf8File(const std::wstring& path, const std::wstring& content) {
    int n = WideCharToMultiByte(CP_UTF8, 0, content.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return false;
    std::string utf8(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, content.c_str(), -1, utf8.data(), n, nullptr, nullptr);
    std::ofstream out(std::filesystem::path(path), std::ios::binary);
    if (!out.is_open()) return false;
    const unsigned char bom[] = {0xEF, 0xBB, 0xBF};
    out.write(reinterpret_cast<const char*>(bom), sizeof(bom));
    out.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
    return out.good();
}

void ExportLogToFile(HWND hwnd) {
    UiState* s = GetUiState(hwnd);
    if (!s) return;
    if (s->logBuffer.empty()) { AppendToLog(s, L"No log content to export.\r\n"); return; }

    wchar_t fp[MAX_PATH] = L"hornet-link-log.txt";
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = hwnd;
    ofn.lpstrFilter = L"Text Files (*.txt)\0*.txt\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile   = fp;
    ofn.nMaxFile    = MAX_PATH;
    ofn.Flags       = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    ofn.lpstrDefExt = L"txt";
    if (!GetSaveFileNameW(&ofn)) return;

    if (WriteUtf8File(fp, s->logBuffer)) {
        std::wstringstream m; m << L"Log exported to: " << fp;
        AppendToLog(s, m.str() + L"\r\n");
    } else {
        AppendToLog(s, L"Failed to export log.\r\n");
    }
}

std::wstring GetWindowTextContent(HWND hwnd) {
    int n = GetWindowTextLengthW(hwnd);
    std::wstring t(static_cast<size_t>(n) + 1, L'\0');
    if (n > 0) GetWindowTextW(hwnd, t.data(), n + 1);
    t.resize(static_cast<size_t>(n));
    return t;
}

// ─── Bridge toggle ───────────────────────────────────────────────────────────

void ToggleBridge(HWND hwnd) {
    UiState* s = GetUiState(hwnd);
    if (!s || !s->controller) return;

    if (s->controller->IsRunning()) {
        s->controller->Stop();
        SetWindowTextW(s->toggleButton, L"Start");
        SetStatus(s, L"Stopped");
        EnableWindow(s->sourceCombo, TRUE);
        EnableWindow(s->portsEdit, TRUE);
        EnableWindow(s->autoDetectButton, TRUE);
        return;
    }

    auto parsedPorts = ParsePorts(GetWindowTextContent(s->portsEdit));
    if (parsedPorts.empty()) {
        parsedPorts = DetectAvailableComPorts();
        if (!parsedPorts.empty())
            SetWindowTextW(s->portsEdit, JoinPorts(parsedPorts).c_str());
    }

    BridgeConfig cfg;
    cfg.initialMode = s->controller->GetMode();
    cfg.dryRun          = (SendMessage(s->dryRunCheckbox,     BM_GETCHECK, 0, 0) == BST_CHECKED);
    cfg.logStateChanges = (SendMessage(s->logChangesCheckbox, BM_GETCHECK, 0, 0) == BST_CHECKED);
    cfg.logRawKnobsDials = (SendMessage(s->rawKnobsCheckbox,  BM_GETCHECK, 0, 0) == BST_CHECKED);
    cfg.logRawGauges     = (SendMessage(s->rawGaugesCheckbox, BM_GETCHECK, 0, 0) == BST_CHECKED);
    cfg.logDiagnostics   = (SendMessage(s->logDiagnosticsCheckbox, BM_GETCHECK, 0, 0) == BST_CHECKED);
    cfg.comPorts        = std::move(parsedPorts);
    s->activeDryRun     = cfg.dryRun;

    if (!s->controller->Start(cfg)) { SetStatus(s, L"Start failed"); return; }

    SaveCurrentConfig(cfg);  // persist ports + source for next launch
    ResetUiMetrics(s);
    SetWindowTextW(s->toggleButton, L"Stop");
    std::wstring status = L"Running (Hornet Link native)";
    if (cfg.dryRun) status += L" [Dry Run]";
    SetStatus(s, status);
    EnableWindow(s->sourceCombo, FALSE);
    EnableWindow(s->portsEdit, FALSE);
    EnableWindow(s->autoDetectButton, FALSE);
}

// ─── Window proc ─────────────────────────────────────────────────────────────

/**
 * @brief Main window procedure for the bridge UI.
 *
 * Handles WM_CREATE (create controls, restore settings), WM_SIZE (re-layout),
 * WM_COMMAND (button/checkbox interactions), WM_TIMER (log flush, metrics),
 * kLogMessage (append log line from any thread), kBridgeStoppedMessage
 * (re-enable Start button after worker exits), WM_CTLCOLORSTATIC /
 * WM_CTLCOLOREDIT (themed colours), and WM_DESTROY (cleanup).
 */
LRESULT CALLBACK WindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    switch (uMsg) {

    case WM_CREATE: {
        auto* s = new UiState();
        SetWindowLongPtr(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(s));
        s->controller  = std::make_unique<BridgeController>(hwnd);
        s->bgBrush     = CreateSolidBrush(kColorBg);
        s->panelBrush  = CreateSolidBrush(kColorPanel);
        s->inputBrush  = CreateSolidBrush(kColorInputBg);
        s->buttonBrush = CreateSolidBrush(kColorButtonBg);
        s->uiFont      = CreateFontW(-18, 0, 0, 0, FW_MEDIUM, FALSE, FALSE, FALSE,
                            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");

        auto cw = [&](LPCWSTR cls, LPCWSTR txt, DWORD style, UINT_PTR id = 0) {
            return CreateWindowW(cls, txt, WS_CHILD | WS_VISIBLE | style,
                                 0, 0, 100, 28, hwnd, reinterpret_cast<HMENU>(id), nullptr, nullptr);
        };

        s->sourceLabel  = cw(L"STATIC",   L"Source:",                  0);
        s->sourceCombo  = cw(L"COMBOBOX", L"",          CBS_DROPDOWNLIST,  kControlMode);
        SendMessage(s->sourceCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"DCS \u2014 Hornet Link native (HornetLinkNative.lua)"));
        SendMessage(s->sourceCombo, CB_SETCURSEL, 0, 0); // Default: Hornet Link

        // Mode toolbar buttons (protocol v2 modes)
        s->modeSimBtn      = cw(L"BUTTON", L"Sim",         BS_PUSHBUTTON, kControlModeSimBtn);
        s->modeLampTestBtn = cw(L"BUTTON", L"Lamp Test",   BS_PUSHBUTTON, kControlModeLampTestBtn);
        s->modeMainBtn     = cw(L"BUTTON", L"Maintenance", BS_PUSHBUTTON, kControlModeMainBtn);
        s->modeWiringBtn   = cw(L"BUTTON", L"Wiring Test", BS_PUSHBUTTON, kControlModeWiringBtn);

        s->portsLabel       = cw(L"STATIC",   L"COM Ports:",               0);
        s->portsEdit        = cw(L"EDIT",      L"",    WS_BORDER | ES_AUTOHSCROLL, kControlPorts);
        s->autoDetectButton = cw(L"BUTTON",    L"Auto Detect",  BS_PUSHBUTTON, kControlAutoDetect);
        s->toggleButton     = cw(L"BUTTON",    L"Start",        BS_PUSHBUTTON, kControlToggle);
        s->dryRunCheckbox   = cw(L"BUTTON",    L"Dry Run (no serial write)", BS_AUTOCHECKBOX, kControlDryRun);
        s->logChangesCheckbox = cw(L"BUTTON",  L"Log State Changes",        BS_AUTOCHECKBOX, kControlLogChanges);
        s->rawKnobsCheckbox = cw(L"BUTTON",    L"Axes (Knobs/Pots)",        BS_AUTOCHECKBOX, kControlRawKnobs);
        s->rawGaugesCheckbox = cw(L"BUTTON",   L"Gauges",                   BS_AUTOCHECKBOX, kControlRawGauges);
        s->logDiagnosticsCheckbox = cw(L"BUTTON", L"Log Diagnostics",        BS_AUTOCHECKBOX, kControlLogDiagnostics);
        s->exportLogButton  = cw(L"BUTTON",    L"Export Log",   BS_PUSHBUTTON, kControlExportLog);
        s->selfTestButton   = cw(L"BUTTON",    L"Self Test",    BS_PUSHBUTTON, kControlSelfTest);
        s->captureButton    = cw(L"BUTTON",    L"Start Capture", BS_PUSHBUTTON, kControlCapture);
        s->nodesButton      = cw(L"BUTTON",    L"Show Nodes",   BS_PUSHBUTTON, kControlNodes);
        s->statusText       = cw(L"STATIC",    L"Stopped",                  0, kControlStatus);
        s->hintLabel        = cw(L"STATIC",    L"F8 toggles Start/Stop",    0);
        s->logText          = cw(L"EDIT",       L"",
                                  WS_BORDER | ES_LEFT | ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | WS_VSCROLL,
                                  kControlLog);

        // Apply font to all controls
        for (HWND c : { s->sourceLabel, s->portsLabel, s->sourceCombo, s->portsEdit,
                         s->autoDetectButton, s->toggleButton, s->dryRunCheckbox,
                         s->logChangesCheckbox, s->rawKnobsCheckbox, s->rawGaugesCheckbox,
                         s->logDiagnosticsCheckbox, s->captureButton,
                         s->modeSimBtn, s->modeLampTestBtn, s->modeMainBtn, s->modeWiringBtn,
                         s->nodesButton,
                         s->exportLogButton, s->selfTestButton,
                         s->statusText, s->hintLabel, s->logText }) {
            ApplyFont(s, c);
        }

        SendMessage(s->rawKnobsCheckbox, BM_SETCHECK, BST_CHECKED, 0);
        SendMessage(s->rawGaugesCheckbox, BM_SETCHECK, BST_UNCHECKED, 0);

        auto detected = DetectAvailableComPorts();
        if (!detected.empty()) SetWindowTextW(s->portsEdit, JoinPorts(detected).c_str());

        RECT rc = {};
        GetClientRect(hwnd, &rc);
        LayoutControls(s, rc.right, rc.bottom);

        RegisterHotKey(hwnd, kHotkeyId, MOD_NOREPEAT, VK_F8);
        SetTimer(hwnd, kStatusRefreshTimer, kStatusRefreshIntervalMs, nullptr);
        return 0;
    }

    case WM_SIZE: {
        UiState* s = GetUiState(hwnd);
        if (s && wParam != SIZE_MINIMIZED) LayoutControls(s, LOWORD(lParam), HIWORD(lParam));
        return 0;
    }

    case WM_ERASEBKGND: {
        UiState* s = GetUiState(hwnd);
        RECT rc = {};
        GetClientRect(hwnd, &rc);
        FillRect(reinterpret_cast<HDC>(wParam), &rc,
                 s && s->bgBrush ? s->bgBrush : reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1));
        return 1;
    }

    case WM_CTLCOLORSTATIC: {
        UiState* s = GetUiState(hwnd);
        HDC hdc = reinterpret_cast<HDC>(wParam);
        SetTextColor(hdc, kColorText);
        SetBkColor(hdc, kColorBg);
        SetBkMode(hdc, TRANSPARENT);
        return reinterpret_cast<INT_PTR>(s && s->bgBrush ? s->bgBrush : GetStockObject(NULL_BRUSH));
    }

    case WM_CTLCOLOREDIT: {
        UiState* s = GetUiState(hwnd);
        HDC hdc = reinterpret_cast<HDC>(wParam);
        SetTextColor(hdc, kColorText);
        SetBkColor(hdc, kColorInputBg);
        return reinterpret_cast<INT_PTR>(s && s->inputBrush ? s->inputBrush : GetStockObject(BLACK_BRUSH));
    }

    case WM_CTLCOLORBTN: {
        UiState* s   = GetUiState(hwnd);
        HWND ctrl    = reinterpret_cast<HWND>(lParam);
        HDC  hdc     = reinterpret_cast<HDC>(wParam);
        SetTextColor(hdc, IsWindowEnabled(ctrl) ? kColorText : kColorTextMuted);
        SetBkColor(hdc, kColorButtonBg);
        return reinterpret_cast<INT_PTR>(s && s->buttonBrush ? s->buttonBrush : GetStockObject(GRAY_BRUSH));
    }

    case WM_HOTKEY:
        if (wParam == kHotkeyId) ToggleBridge(hwnd);
        return 0;

    case WM_COMMAND: {
        int id = LOWORD(wParam);
        UiState* s = GetUiState(hwnd);
        if (!s) return 0;
        switch (id) {
        case kControlAutoDetect: {
            auto detected = DetectAvailableComPorts();
            SetWindowTextW(s->portsEdit, JoinPorts(detected).c_str());
            AppendToLog(s, detected.empty() ? L"No COM ports detected.\r\n"
                                             : L"Detected: " + JoinPorts(detected) + L"\r\n");
            break;
        }
        case kControlToggle:
            ToggleBridge(hwnd);
            break;
        case kControlDryRun:
            if (s->controller && s->controller->IsRunning()) {
                SendMessage(s->dryRunCheckbox, BM_SETCHECK,
                            s->activeDryRun ? BST_CHECKED : BST_UNCHECKED, 0);
                AppendToLog(s, L"Dry Run can only be changed while stopped.\r\n");
            }
            break;
        case kControlLogChanges:
        case kControlRawKnobs:
        case kControlRawGauges:
        case kControlLogDiagnostics: {
            // Apply checkbox changes immediately to the running controller.
            if (s->controller && s->controller->IsRunning()) {
                bool changes  = (SendMessage(s->logChangesCheckbox,      BM_GETCHECK, 0, 0) == BST_CHECKED);
                bool knobs    = (SendMessage(s->rawKnobsCheckbox,         BM_GETCHECK, 0, 0) == BST_CHECKED);
                bool gauges   = (SendMessage(s->rawGaugesCheckbox,        BM_GETCHECK, 0, 0) == BST_CHECKED);
                bool diag     = (SendMessage(s->logDiagnosticsCheckbox,   BM_GETCHECK, 0, 0) == BST_CHECKED);
                s->controller->SetLoggingFlags(changes, knobs, gauges, diag);
            }
            break;
        }
        case kControlModeSimBtn:
            if (s->controller) s->controller->SetMode(BridgeMode::Sim);
            break;
        case kControlModeLampTestBtn:
            if (s->controller) s->controller->SetMode(BridgeMode::LampTest);
            break;
        case kControlModeMainBtn:
            if (s->controller) s->controller->SetMode(BridgeMode::Maintenance);
            break;
        case kControlModeWiringBtn:
            if (s->controller) s->controller->SetMode(BridgeMode::WiringTest);
            break;
        case kControlNodes:
            if (s->controller) s->controller->LogNodeSummary();
            break;
        case kControlExportLog:
            ExportLogToFile(hwnd);
            break;
        case kControlCapture: {
            // Toggle stream-to-disk capture.
            if (s->captureStream.is_open()) {
                s->captureStream.close();
                SetWindowTextW(s->captureButton, L"Start Capture");
                AppendToLog(s, L"Capture stopped.\r\n");
            } else {
                // Open a Save dialog to choose the capture file path.
                wchar_t filePath[MAX_PATH] = {};
                OPENFILENAMEW ofn = {};
                ofn.lStructSize = sizeof(ofn);
                ofn.hwndOwner   = hwnd;
                ofn.lpstrFilter = L"Log Files (*.log)\0*.log\0Text Files (*.txt)\0*.txt\0All Files (*.*)\0*.*\0";
                ofn.lpstrFile   = filePath;
                ofn.nMaxFile    = MAX_PATH;
                ofn.lpstrDefExt = L"log";
                ofn.Flags       = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
                if (GetSaveFileNameW(&ofn)) {
                    s->captureStream.open(filePath, std::ios::out | std::ios::binary);
                    if (s->captureStream.is_open()) {
                        // Write UTF-16 LE BOM so editors recognise the encoding.
                        static constexpr wchar_t kUtf16LeBom = L'\xFEFF';
                        s->captureStream.put(kUtf16LeBom);
                        // Seed with the current in-memory log so the capture
                        // starts from the beginning of the session.
                        s->captureStream << s->logBuffer;
                        s->captureStream.flush();
                        SetWindowTextW(s->captureButton, L"Stop Capture");
                        AppendToLog(s, L"Capture started.\r\n");
                    } else {
                        AppendToLog(s, L"Failed to open capture file.\r\n");
                    }
                }
            }
            break;
        }
        case kControlSelfTest:
            if (s->controller) s->controller->RunSelfTest();
            break;
        }
        return 0;
    }

    case WM_TIMER: {
        UiState* s = GetUiState(hwnd);
        if (!s) return 0;
        if (wParam == kLogFlushTimer) {
            KillTimer(hwnd, kLogFlushTimer);
            s->logFlushScheduled = false;
            if (!s->pendingUiLog.empty()) {
                size_t renderedLines = s->pendingUiLineCount;
                auto flushStart = std::chrono::steady_clock::now();
                AppendToLogControl(s, s->pendingUiLog);
                auto flushEnd = std::chrono::steady_clock::now();
                double flushMs = std::chrono::duration<double, std::milli>(flushEnd - flushStart).count();
                RecordUiFlush(s, renderedLines, flushMs);
                s->pendingUiLog.clear();
                s->pendingUiLineCount = 0;
            }
            UpdateUiRates(s);
            UpdateStatusText(s);
        } else if (wParam == kStatusRefreshTimer) {
            UpdateUiRates(s);
            UpdateStatusText(s);
        }
        return 0;
    }

    case kLogMessage: {
        UiState* s = GetUiState(hwnd);
        if (s) {
            auto* payload = reinterpret_cast<std::wstring*>(lParam);
            if (payload) {
                size_t incomingLines = CountLogicalLines(*payload);

                // Write to capture file before any buffering decisions.
                if (s->captureStream.is_open()) {
                    s->captureStream << *payload;
                    s->captureStream.flush();
                }

                // Maintain bounded in-memory log. Trim from the front when the
                // buffer exceeds kMaxLogBufferLines so long sessions don't exhaust memory.
                s->logBuffer += *payload;
                size_t totalLines = CountLogicalLines(s->logBuffer);
                if (totalLines > kMaxLogBufferLines) {
                    size_t linesToDrop = totalLines - kMaxLogBufferLines;
                    size_t cutPos = 0;
                    while (cutPos < s->logBuffer.size() && linesToDrop > 0) {
                        if (s->logBuffer[cutPos] == L'\n') --linesToDrop;
                        ++cutPos;
                    }
                    s->logBuffer.erase(0, cutPos);
                }

                s->linesReceivedWindow += incomingLines;

                if (s->pendingUiLineCount + incomingLines > kMaxPendingUiLines) {
                    s->droppedUiLines += incomingLines;

                    // Preserve the full in-memory capture while dropping only the
                    // queued UI work. This keeps overload visible without implying
                    // the serial/export pipeline itself lost data.
                    if (!s->queueOverloadNoticeShown) {
                        AppendToLogControl(s, L"[ui] Pending render queue exceeded limit; dropping queued UI lines until it recovers.\r\n");
                        s->queueOverloadNoticeShown = true;
                    }
                } else {
                    s->pendingUiLog += *payload;
                    s->pendingUiLineCount += incomingLines;
                    if (!s->logFlushScheduled) {
                        SetTimer(hwnd, kLogFlushTimer, kLogFlushIntervalMs, nullptr);
                        s->logFlushScheduled = true;
                    }
                }

                if (s->pendingUiLineCount == 0) {
                    s->queueOverloadNoticeShown = false;
                }

                // Do NOT call UpdateStatusText here — it runs at kStatusRefreshIntervalMs
                // via kStatusRefreshTimer. Calling it on every message causes visible flicker.
                delete payload;
            }
        }
        return 0;
    }

    case kBridgeStoppedMessage: {
        UiState* s = GetUiState(hwnd);
        if (s) {
            SetWindowTextW(s->toggleButton, L"Start");
            SetStatus(s, L"Stopped");
            EnableWindow(s->sourceCombo, TRUE);
            EnableWindow(s->portsEdit, TRUE);
            EnableWindow(s->autoDetectButton, TRUE);
        }
        return 0;
    }

    case WM_DESTROY: {
        UiState* s = GetUiState(hwnd);
        if (s) {
            if (s->logFlushScheduled) KillTimer(hwnd, kLogFlushTimer);
            KillTimer(hwnd, kStatusRefreshTimer);
            if (!s->pendingUiLog.empty()) {
                AppendToLogControl(s, s->pendingUiLog);
                s->pendingUiLog.clear();
                s->pendingUiLineCount = 0;
            }
            if (s->controller) s->controller->Stop();
            DrainLogMessages(hwnd);
            if (s->captureStream.is_open()) s->captureStream.close();
            UnregisterHotKey(hwnd, kHotkeyId);
            if (s->uiFont)      DeleteObject(s->uiFont);
            if (s->bgBrush)     DeleteObject(s->bgBrush);
            if (s->panelBrush)  DeleteObject(s->panelBrush);
            if (s->inputBrush)  DeleteObject(s->inputBrush);
            if (s->buttonBrush) DeleteObject(s->buttonBrush);
            delete s;
            SetWindowLongPtr(hwnd, GWLP_USERDATA, 0);
        }
        PostQuitMessage(0);
        return 0;
    }

    default:
        return DefWindowProc(hwnd, uMsg, wParam, lParam);
    }
}

} // namespace

// ─── Entry point ─────────────────────────────────────────────────────────────

/**
 * @brief Windows application entry point.
 *
 * Parses startup options (--autostart, --ports, etc.), registers the window
 * class, creates the main window, and runs the standard Win32 message loop.
 */
int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    StartupOptions opts = ParseStartupOptions();
    LoadSavedConfig(opts);  // pre-fill any field not already set from the command line

    const wchar_t kClass[] = L"HornetLinkWindow";
    WNDCLASSW wc = {};
    wc.lpfnWndProc   = WindowProc;
    wc.hInstance     = hInstance;
    wc.lpszClassName = kClass;
    wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    RegisterClassW(&wc);

    HWND hwnd = CreateWindowExW(
        WS_EX_COMPOSITED, kClass, L"Hornet Link " HORNET_LINK_VERSION_W,
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 960, 600,
        nullptr, nullptr, hInstance, nullptr);
    if (!hwnd) return 1;

    ShowWindow(hwnd, nCmdShow);

    UiState* s = GetUiState(hwnd);
    if (s) {
        s->startupOptions = std::move(opts);
        if (s->startupOptions.ports.has_value())
            SetWindowTextW(s->portsEdit, JoinPorts(s->startupOptions.ports.value()).c_str());
        if (s->startupOptions.dryRun)
            SendMessage(s->dryRunCheckbox, BM_SETCHECK, BST_CHECKED, 0);
        if (s->startupOptions.autoStart)
            ToggleBridge(hwnd);
    }

    MSG msg = {};
    while (GetMessage(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    return static_cast<int>(msg.wParam);
}
