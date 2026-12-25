#include "appraisal.hpp"

#include <algorithm>
#include <array>
#include <ctime>
#include <memory>
#include <openssl/sha.h>
#include <unicode/normalizer2.h>
#include <unicode/regex.h>
#include <unicode/uchar.h>
#include <unicode/unistr.h>
#include <unicode/utf8.h>

namespace appraisal {
namespace {
std::string utf8(const icu::UnicodeString& text) {
    std::string result;
    return text.toUTF8String(result);
}
void check(UErrorCode status) {
    if (U_FAILURE(status))
        throw std::runtime_error(u_errorName(status));
}
} // namespace

std::string sha256(const std::string& data) {
    std::array<unsigned char, SHA256_DIGEST_LENGTH> bytes{};
    SHA256(reinterpret_cast<const unsigned char*>(data.data()), data.size(), bytes.data());
    std::string result;
    constexpr char hex[] = "0123456789abcdef";
    for (auto byte : bytes) {
        result += hex[byte >> 4];
        result += hex[byte & 15];
    }
    return result;
}

std::string timestamp(std::time_t when, const char* format) {
    std::tm tm{};
#ifdef _WIN32
    if (gmtime_s(&tm, &when) != 0)
        throw std::runtime_error("Invalid UTC timestamp");
#else
    gmtime_r(&when, &tm);
#endif
    char buffer[48]{};
    std::strftime(buffer, sizeof(buffer), format, &tm);
    return buffer;
}

std::time_t utc_mktime(std::tm* value) {
#ifdef _WIN32
    return static_cast<std::time_t>(_mkgmtime64(value));
#else
    return timegm(value);
#endif
}

std::string trimInput(const std::string& text) {
    const auto* bytes = reinterpret_cast<const uint8_t*>(text.data());
    int32_t size = static_cast<int32_t>(text.size());
    int32_t begin = size, end = size;
    for (int32_t i = 0; i < size;) {
        int32_t at = i;
        UChar32 c;
        U8_NEXT(bytes, i, size, c);
        if (c < 0)
            throw Error(400, "INVALID_REQUEST", "病历正文需要有效的 UTF-8 编码。");
        if (!u_isUWhiteSpace(c) && c != 0xfeff) {
            begin = std::min(begin, at);
            end = i;
        }
    }
    return text.substr(begin, end - begin);
}

std::string normalize(const std::string& text) {
    UErrorCode status = U_ZERO_ERROR;
    auto nfkc = icu::Normalizer2::getNFKCInstance(status);
    check(status);
    auto chars = nfkc->normalize(icu::UnicodeString::fromUTF8(text), status);
    check(status);
    icu::UnicodeString result;
    bool pendingSpace = false;
    for (int i = 0; i < chars.length(); ++i) {
        auto c = chars[i];
        if (c == '\r' && chars[i + 1] == '\n')
            ++i;
        if (c == '\r' || c == '\n') {
            pendingSpace = false;
            result.append(u'\n');
        } else if (c == '\t' || c == ' ' || c == 0xa0) {
            pendingSpace = !result.isEmpty() && result[result.length() - 1] != '\n';
        } else {
            if (pendingSpace)
                result.append(u' ');
            pendingSpace = false;
            result.append(c);
        }
    }
    return utf8(result.trim());
}

std::string clinicalSourceText(const std::string& text) {
    const auto normalized = normalize(text);
    const auto markers = matches(normalized,
        R"((?m)^[ \t]*(?:[一二三四五六七八九十0-9]+[、.．]|\([一二三四五六七八九十0-9]+\))[ \t]*【?(?:论证|分析说明|分析意见|鉴定意见|鉴定结论|鉴定结果)(?:[:：】]|[ \t]*$)|(?:原|既往|此前|上次|前次|伤情|伤残)?鉴定(?:结论|意见|结果)(?:[:：]|认为|认定|为)|(?:参考答案|参考等级|参考结论|标准答案)[:：]|标准原文|标准条文|条文原文|条款原文|(?:引用|摘录|照录)了?(?:标准|条文|条款)|结论[ \t\r\n:：]*(?:[一二三四五六七八九十0-9]+级伤残|[轻重]伤[一二]级|轻微伤)|(?:评定为|鉴定为|评为|构成)(?:[一二三四五六七八九十0-9]+级伤残|[轻重]伤[一二]级|轻微伤))", 1);
    return markers.empty() ? text : slice16(normalized, 0, markers.front().start);
}

int length16(const std::string& text) { return icu::UnicodeString::fromUTF8(text).length(); }

std::string slice16(const std::string& text, int start, int end) {
    auto chars = icu::UnicodeString::fromUTF8(text);
    return utf8(chars.tempSubStringBetween(std::max(0, start), std::min(end, chars.length())));
}

std::string firstChars(const std::string& text, int limit) {
    auto chars = icu::UnicodeString::fromUTF8(text);
    int end = std::min(limit, chars.length());
    if (end && U16_IS_LEAD(chars[end - 1]))
        --end;
    return utf8(chars.tempSubStringBetween(0, end));
}

Strings chunks(const std::string& text, int limit) {
    auto chars = icu::UnicodeString::fromUTF8(text);
    Strings parts;
    for (int start = 0; start < chars.length();) {
        int end = std::min(start + limit, chars.length());
        if (end < chars.length()) {
            if (U16_IS_LEAD(chars[end - 1]))
                --end;
            for (int i = end; i > start + limit / 2; --i) {
                if (chars[i - 1] == u'。' || chars[i - 1] == '\n' || chars[i - 1] == ';') {
                    end = i;
                    break;
                }
            }
        }
        parts.push_back(utf8(chars.tempSubStringBetween(start, end)));
        start = end;
    }
    return parts;
}

bool contains(const std::string& text, const std::string& term) {
    return !term.empty() && text.find(term) != std::string::npos;
}
bool hasAny(const std::string& text, std::initializer_list<const char*> terms) {
    return std::any_of(terms.begin(), terms.end(), [&](auto term) { return contains(text, term); });
}
void appendUnique(Strings& list, const std::string& value) {
    if (!value.empty() && std::find(list.begin(), list.end(), value) == list.end())
        list.push_back(value);
}
std::string join(const Strings& parts, const std::string& separator) {
    std::string result;
    for (const auto& part : parts) {
        if (!result.empty())
            result += separator;
        result += part;
    }
    return result;
}

std::vector<Match> matches(const std::string& text, const std::string& pattern, int limit) {
    // All expressions come from the program. ICU runs them on Unicode code points.
    thread_local std::map<std::string, std::unique_ptr<icu::RegexPattern>> patterns;
    auto& compiled = patterns[pattern];
    UErrorCode status = U_ZERO_ERROR;
    if (!compiled)
        compiled.reset(icu::RegexPattern::compile(icu::UnicodeString::fromUTF8(pattern), 0, status));
    check(status);
    auto chars = icu::UnicodeString::fromUTF8(text);
    std::unique_ptr<icu::RegexMatcher> matcher(compiled->matcher(chars, status));
    check(status);
    std::vector<Match> result;
    while (matcher->find(status)) {
        Match m{{}, matcher->start(status), matcher->end(status)};
        for (int i = 0; i <= matcher->groupCount(); ++i)
            m.group.push_back(utf8(matcher->group(i, status)));
        result.push_back(std::move(m));
        if (limit && static_cast<int>(result.size()) == limit)
            break;
    }
    check(status);
    return result;
}
} // namespace appraisal
