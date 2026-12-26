// Production logger.cpp bounds tests (C++17, Windows).
#include "logger.h"
#include "startup_breadcrumb.h"

#include <Windows.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

int Log_FormattedLength(int requested, size_t capacity) noexcept;

// Standalone host stubs so LogLevel::Warn/Error forwarding via reshade::log::message
// never dereferences a null ReShadeLogMessage function pointer.
extern "C" __declspec(dllexport) bool ReShadeRegisterAddon(void*, uint32_t) { return false; }
extern "C" __declspec(dllexport) void ReShadeUnregisterAddon(void*) {}
extern "C" __declspec(dllexport) void ReShadeLogMessage(void*, int, const char*) {}

namespace {

void Check(bool cond, const char* expr, int line) {
    if (cond) return;
    std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    std::exit(1);
}
#define CHECK(expr) Check(!!(expr), #expr, __LINE__)

}  // namespace

static void TestLogWrites() {
    Log_Init(nullptr, LogLevel::Info);
    const std::string log_path = Log_GetFilePath();
    CHECK(!log_path.empty());

    // Write oversized messages (4096 bytes) during init phase (direct RawWrite path).
    Log_Write(LogLevel::Info, "%s", std::string(4096, 'A').c_str());
    Log_Write(LogLevel::Warn, "%s", std::string(4096, 'B').c_str());

    // End init phase so BufferedWrite path runs too.
    Log_EndInitPhase();
    Log_SetLevel(LogLevel::Warn); // lowering the level is rejected during synchronous init
    CHECK(!Log_IsEnabled(LogLevel::Info));
    Log_SetLevel(LogLevel::Info);
    Log_Write(LogLevel::Info, "%s", std::string(4096, 'C').c_str());
    Log_Write(LogLevel::Warn, "%s", std::string(4096, 'D').c_str());

    CHECK(Log_Shutdown());
    Breadcrumb_Mark(StartupStage::Closed);
    Breadcrumb_Detach();

    std::FILE* f = nullptr;
    CHECK(fopen_s(&f, log_path.c_str(), "rb") == 0 && f);
    std::string contents;
    char buf[512];
    size_t got = 0;
    while ((got = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        contents.append(buf, got);
    }
    std::fclose(f);

    CHECK(contents.find('\0') == std::string::npos);
    size_t next = 0;
    for (const char marker : {'A', 'B', 'C', 'D'}) {
        const std::string payload(1023, marker);
        const auto start = contents.find(payload);
        CHECK(start != std::string::npos && start >= next);
        CHECK(start == 0 || contents[start - 1] != marker);
        CHECK(contents.compare(start + payload.size(), 2, "\r\n") == 0);
        CHECK(contents.find(payload, start + 1) == std::string::npos);
        next = start + payload.size() + 2;
    }

    // Every line must stay within the 1200-byte logger buffer (never overread garbage).
    size_t pos = 0;
    while (pos < contents.size()) {
        const size_t nl = contents.find('\n', pos);
        const size_t end = nl == std::string::npos ? contents.size() : nl + 1;
        CHECK(end - pos < 1200);
        pos = end;
    }

    // Clean up test log artifacts; Breadcrumb_Detach() above ensures .crumb is unlocked.
    CHECK(DeleteFileA(log_path.c_str()) != 0);
    const size_t dot = log_path.rfind(".log");
    if (dot != std::string::npos) {
        const std::string stem = log_path.substr(0, dot);
        CHECK(DeleteFileA((stem + ".crumb").c_str()) != 0 ||
              GetLastError() == ERROR_FILE_NOT_FOUND);
        DeleteFileA((stem + ".prev.log").c_str());
    }

}

int main() {
    CHECK(Log_FormattedLength(-1, 8) == 0);
    CHECK(Log_FormattedLength(1, 0) == 0);
    CHECK(Log_FormattedLength(6, 8) == 6);
    CHECK(Log_FormattedLength(7, 8) == 7);
    CHECK(Log_FormattedLength(8, 8) == 7);
    CHECK(Log_FormattedLength(4096, 1024) == 1023);
    CHECK(Log_FormattedLength(4096, 1200) == 1199);
    TestLogWrites();
    TestLogWrites();
    std::puts("logger_bounds: all tests passed");
    return 0;
}
