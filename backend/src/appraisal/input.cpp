#include "appraisal.hpp"
#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <openssl/evp.h>

namespace appraisal {
namespace {
[[noreturn]] void invalid(const char* message) { throw Error(400, "INVALID_REQUEST", message); }

std::string stringField(const Json& obj, const char* key, const std::string& fallback = "") {
    if (!obj.contains(key))
        return fallback;
    if (!obj[key].is_string())
        invalid("请求字段的类型不正确。");
    return obj[key].get<std::string>();
}

bool validDate(const std::string& date) {
    if (matches(date, R"(^[0-9]{4}-[0-9]{2}-[0-9]{2}$)").empty())
        return false;
    int year = std::stoi(date.substr(0, 4)), month = std::stoi(date.substr(5, 2)), day = std::stoi(date.substr(8));
    int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0))
        ++days[1];
    return year > 0 && month >= 1 && month <= 12 && day >= 1 && day <= days[month - 1] &&
           date <= timestamp(std::time(nullptr) + 8 * 3600, "%Y-%m-%d");
}

bool validImage(const std::string& mime, const std::string& encoded) {
    constexpr size_t maxBytes = 6 * 1024 * 1024;
    if (encoded.empty() || encoded.size() > 4 * ((maxBytes + 2) / 3) || encoded.size() % 4)
        return false;
    size_t padding = encoded.back() == '=' ? (encoded[encoded.size() - 2] == '=' ? 2 : 1) : 0;
    if (encoded.find('=') < encoded.size() - padding ||
        encoded.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=") !=
            std::string::npos)
        return false;
    std::string bytes(encoded.size() / 4 * 3, '\0');
    int n =
        EVP_DecodeBlock(reinterpret_cast<unsigned char*>(bytes.data()),
                        reinterpret_cast<const unsigned char*>(encoded.data()), static_cast<int>(encoded.size()));
    if (n < 12 || size_t(n) - padding > maxBytes)
        return false;
    bytes.resize(n - padding);
    if (mime == "image/jpeg")
        return bytes.compare(0, 3, "\xff\xd8\xff") == 0 && bytes.compare(bytes.size() - 2, 2, "\xff\xd9") == 0;
    if (mime == "image/png")
        return bytes.size() >= 45 && bytes.compare(0, 8, "\x89PNG\r\n\x1a\n") == 0 &&
               bytes.compare(12, 4, "IHDR") == 0 && bytes.compare(16, 4, "\0\0\0\0", 4) != 0 &&
               bytes.compare(20, 4, "\0\0\0\0", 4) != 0 && bytes.compare(bytes.size() - 8, 4, "IEND") == 0;
    if (mime != "image/webp" || bytes.size() < 20 || bytes.compare(0, 4, "RIFF") || bytes.compare(8, 4, "WEBP"))
        return false;
    uint32_t len = 0;
    for (int i = 0; i != 4; ++i)
        len |= uint32_t(static_cast<unsigned char>(bytes[4 + i])) << (i * 8);
    return len == bytes.size() - 8;
}

Json fromLegacy(const Json& body) {
    if (!body.contains("contents") || !body["contents"].is_array() || body["contents"].empty())
        return body;
    const auto& content = body["contents"][0];
    if (!content.contains("parts") || !content["parts"].is_array() || content["parts"].empty())
        return body;
    Strings parts;
    Json images = Json::array();
    for (const auto& part : content["parts"]) {
        if (part.contains("text"))
            parts.push_back(stringField(part, "text"));
        if (part.contains("inline_data")) {
            const auto& image = part["inline_data"];
            images.push_back({{"mimeType", stringField(image, "mime_type", "image/jpeg")},
                              {"data", stringField(image, "data")}});
        }
    }
    auto description = join(parts, "\n");
    return {
        {"description", description},
        {"images", images},
        {"assessmentType", stringField(body, "assessmentType",
                                       contains(description, "人体损伤致残程度分级") ? "disability" : "injury")}};
}
} // namespace

Input parseInput(Json body) {
    if (!body.is_object())
        invalid("请求必须是 JSON 对象。");
    body = fromLegacy(body);
    Input input;
    input.type = stringField(body, "assessmentType");
    if (input.type != "injury" && input.type != "disability")
        invalid("assessmentType 须为 injury 或 disability。");
    auto description = trimInput(stringField(body, "description"));
    if (length16(description) > 40000)
        invalid("病历文字超过 40000 个 UTF-16 码元。");
    input.description = clinicalSourceText(description);
    input.excludedAppraisalText = input.description != description;
    input.date = body.contains("injuryDate") && body["injuryDate"].is_null() ? "" : stringField(body, "injuryDate");
    if (!input.date.empty() && !validDate(input.date))
        invalid("受伤日期须为有效的 YYYY-MM-DD，且不能晚于上海时区当天。");
    input.treatment = stringField(body, "treatmentStatus", "unknown");
    if (input.treatment != "unknown" && input.treatment != "ongoing" && input.treatment != "stable")
        invalid("治疗状态须为 unknown、ongoing 或 stable。");
    if (body.contains("forceReanalysis") && !body["forceReanalysis"].is_boolean())
        invalid("forceReanalysis 须为布尔值。");
    input.force = body.value("forceReanalysis", false);
    input.images = body.value("images", Json::array());
    if (!input.images.is_array() || input.images.size() > 6)
        invalid("最多可上传六张报告图片。");
    for (const auto& image : input.images) {
        if (!image.is_object() || length16(stringField(image, "name")) > 200 ||
            !validImage(stringField(image, "mimeType"), stringField(image, "data")))
            throw Error(400, "INVALID_IMAGE",
                        "图片编码、文件格式或大小无效，仅支持 6 MiB 以内的 JPEG、PNG 和 WebP。");
    }
    if (input.description.empty() && input.images.empty())
        invalid("请填写病历内容或上传报告图片。");
    return input;
}

Config Config::load() {
    auto env = [](const char* name, const std::string& def) -> std::string {
        const char* value = std::getenv(name);
        return value && *value ? value : def;
    };
    auto integer = [&](const char* name, const std::string& def, int lo, int hi) {
        auto value = env(name, def);
        size_t consumed = 0;
        int n = std::stoi(value, &consumed);
        if (consumed != value.size() || n < lo || n > hi)
            throw std::runtime_error(std::string("配置无效: ") + name);
        return n;
    };
    Config config{env("HOST", "127.0.0.1"),
                  env("LLAMA_BASE_URL", "http://127.0.0.1:8080"),
                  env("LLAMA_TEXT_MODEL", env("LLAMA_MODEL", "")),
                  env("LLAMA_VISION_MODEL", ""),
                  integer("PORT", "3000", 1, 65535),
                  integer("REQUEST_TIMEOUT_MS", "600000", 1000, 3600000),
                  integer("MODEL_CHUNK_CHARS", "0", 0, 40000),
                  integer("MODEL_MAX_TOKENS", env("LLAMA_MAX_TOKENS", "10000"), 1024, 32768)};
    if (config.chunkChars > 0 && config.chunkChars < 32)
        throw std::runtime_error("MODEL_CHUNK_CHARS 须为 0 或至少 32。");
    auto& url = config.upstream;
    if (url.back() == '/')
        url.pop_back();
    if (url.size() >= 3 && url.substr(url.size() - 3) == "/v1")
        url.resize(url.size() - 3);
    if (matches(url, R"(^http://(?:localhost|127\.0\.0\.1|\[::1\])(?::[0-9]{1,5})?$)").empty())
        throw std::runtime_error("LLAMA_BASE_URL 须为本地 llama-server 的 HTTP 地址。");
    return config;
}
} // namespace appraisal
