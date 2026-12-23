#include "runtime_paths.hpp"
#include <cstdlib>
#include <string>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

namespace appraisal {
namespace fs = std::filesystem;

fs::path executableDirectory() {
    fs::path executable;
#ifdef _WIN32
    std::wstring buffer(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length && length < buffer.size()) executable = buffer.substr(0, length);
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string buffer(size, '\0');
    if (_NSGetExecutablePath(buffer.data(), &size) == 0) executable = fs::path(buffer.c_str());
#else
    std::string buffer(4096, '\0');
    const auto length = readlink("/proc/self/exe", buffer.data(), buffer.size());
    if (length > 0 && static_cast<size_t>(length) < buffer.size()) executable = buffer.substr(0, length);
#endif
    std::error_code error;
    auto resolved = fs::weakly_canonical(executable, error);
    return (error ? executable : resolved).parent_path();
}

fs::path installedDataDirectory() {
    auto executable = executableDirectory();
    return executable.empty() ? fs::path{} : executable.parent_path() / DISABILITY_APPRAISAL_DATA_DIR;
}

fs::path assessmentCoreDirectory() {
    auto installed = installedDataDirectory();
    std::error_code error;
    if (!installed.empty() && fs::is_regular_file(installed / "assessment/service.py", error))
        return installed / "assessment";
    auto portable = executableDirectory().parent_path() / "backend/src/appraisal/core";
    if (fs::is_regular_file(portable / "service.py", error)) return portable;
    return fs::u8path(T7B_REFERENCE_PATH);
}

fs::path webAssetsDirectory() {
    const char* configured = std::getenv("DISABILITY_APPRAISAL_WEB_ROOT");
    if (!configured || !*configured)
        configured = std::getenv("SHANGCAN_WEB_ROOT");
    if (configured && *configured)
        return fs::u8path(configured);
    auto installed = installedDataDirectory();
    auto portable = executableDirectory().parent_path() / "web/dist";
    for (const auto& path : {installed / "web", portable, fs::u8path(DISABILITY_APPRAISAL_WEB_SOURCE_DIR), fs::path("www")}) {
        std::error_code error;
        if (fs::is_directory(path / "assets", error) && fs::is_directory(path / "analyst.lintsing.net", error) &&
            fs::is_directory(path / "appraise.lintsing.net", error)) return path;
    }
    return {};
}
} // namespace appraisal
