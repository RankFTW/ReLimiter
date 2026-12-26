// Production logger.cpp bounds tests (C++17, Windows).
#include "logger.h"

#include <Windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

void Check(bool cond, const char* expr, int line) {
    if (cond) return;
    std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
    std::exit(1);
}
#define CHECK(expr) Check(!!(expr), #expr, __LINE__)

}  // namespace

int main() {
    Log_Init(nullptr, LogLevel::Info);
    const std::string log_path = Log_GetFilePath();
    CHECK(!log_path.empty());

    // Write an oversized message (4096 bytes) during init phase (direct RawWrite path).
    std::string huge(4096, 'A');
    Log_Write(LogLevel::Info, "%s", huge.c_str());

    // End init phase so BufferedWrite path runs too.
    Log_EndInitPhase();
    Log_Write(LogLevel::Info, "%s", huge.c_str());

    CHECK(Log_Shutdown());

    std::FILE* f = nullptr;
    CHECK(fopen_s(&f, log_path.c_str(), "rb") == 0 && f);
    std::string contents;
    char buf[512];
    size_t got = 0;
    while ((got = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        contents.append(buf, got);
    }
    std::fclose(f);

    CHECK(contents.find("=== relimiter log [") == 0);
    CHECK(contents.find("ReLimiter ") != std::string::npos);
    CHECK(contents.find("=== relimiter log closed ===") != std::string::npos);

    // Every line must stay within the 1200-byte logger buffer (never overread garbage).
    size_t pos = 0;
    while (pos < contents.size()) {
        const size_t nl = contents.find('\n', pos);
        const size_t end = nl == std::string::npos ? contents.size() : nl + 1;
        CHECK(end - pos < 1200);
        pos = end;
    }

    // Clean up test log artifacts.
    DeleteFileA(log_path.c_str());
    const size_t dot = log_path.rfind(".log");
    if (dot != std::string::npos) {
        const std::string stem = log_path.substr(0, dot);
        DeleteFileA((stem + ".crumb").c_str());
        DeleteFileA((stem + ".prev.log").c_str());
    }

    std::puts("logger_bounds: all tests passed");
    return 0;
}
