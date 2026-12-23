#pragma once
#include <filesystem>

namespace appraisal {
std::filesystem::path executableDirectory();
std::filesystem::path installedDataDirectory();
std::filesystem::path assessmentCoreDirectory();
std::filesystem::path webAssetsDirectory();
} // namespace appraisal
