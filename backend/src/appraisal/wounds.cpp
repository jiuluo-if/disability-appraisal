#include "appraisal.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>

namespace appraisal {
namespace {
const std::string amount = R"((?:\d+(?:\.\d+)?|[零〇一二两三四五六七八九十百]+))";
const std::string unit = R"(\s*(?:cm|厘米))";
const std::string lesion = "(?:创口|伤口|创痕|划痕|划伤|瘢痕|疤痕|切口|裂口|裂创|裂伤)";
const std::string openWound = "(?:创口|伤口|创痕|划痕|划伤|裂口|裂伤|切口)";
const std::string site =
    R"((?:左侧|右侧|左|右|双侧|两侧)?(?:左耳|右耳|双耳|两耳|头顶部|额顶部|后枕部|颞枕部|顶枕部|颞顶部|头皮|头部|发际内|发际外|额部|前额|额头|颞部|枕部|眉弓|眉部|眼眶|眼上睑|眼下睑|下睑缘|上睑|眼睑|眼外侧|颧面部|面部|脸部|面颊|颊部|颊|颧部|鼻唇沟|鼻部|鼻背|鼻梁|鼻翼|耳廓|耳部|外耳|口唇|上唇|下唇|唇红|唇黏膜|口腔|下颌|颈部|颈前|锁骨|胸前|胸部|胸骨|背部|肩胛|肩部|上臂|肘部|前臂|腕部|手背|手指|掌部|腹部|腰部|臀部|髋部|大腿|股部|小腿|膝部|踝部|足背|足部|趾部|躯干|四肢))";

int woundStart(const std::string& clause, int at) {
    auto before = firstChars(clause, at);
    const auto sites = matches(before, site + "|(?:左|右)?(?:下睑|上睑|唇角)");
    if (sites.empty())
        return std::max(0, at - 12);
    const auto& last = sites.back();
    // Do not carry a site across an unrelated examination or a new wound.
    // A measurement-only continuation may retain the preceding wound site.
    const auto following = slice16(before, last.end, length16(before));
    const auto boundaries = matches(following, "[,、;]");
    if (!boundaries.empty()) {
        const auto prefix = slice16(before, last.start, last.end + boundaries.front().start);
        const auto suffix = slice16(following, boundaries.back().end, length16(following));
        if (matches(prefix, lesion, 1).empty() || !matches(suffix, lesion, 1).empty())
            return last.end + boundaries.back().end;
    }
    const auto separators = matches(firstChars(before, last.start), "[,、;]");
    if (!separators.empty())
        return separators.back().end;
    if (sites.size() > 1) {
        const auto& prior = sites[sites.size() - 2];
        if ((hasAny(prior.group[0], {"左耳", "右耳", "双耳", "两耳"}) &&
             hasAny(last.group[0], {"耳廓", "耳部", "外耳"})) ||
            (last.group[0] == "头皮" && hasAny(prior.group[0], {"枕部", "顶部", "颞部"})) ||
            (hasAny(prior.group[0], {"枕部", "顶部", "颞部", "头皮", "发际内"}) &&
             hasAny(slice16(before, prior.end, last.start), {"至", "到", "经", "延", "连"})) ||
            (hasAny(prior.group[0], {"下睑", "上睑", "眼睑", "面部", "眉部"}) &&
             hasAny(last.group[0], {"唇角", "口唇", "下唇", "上唇"}) &&
             hasAny(slice16(before, prior.end, last.start), {"至", "到", "经", "延", "连"})))
            return prior.start;
    }
    const int offset = std::max(0, last.start - 40);
    const auto headings =
        matches(slice16(before, offset, last.start),
                R"((?:法医临床检查结果|法医检查|检查记录|查体记录|检查结果|查体)(?:所见|见|记录)?:?\s*$)", 1);
    return headings.empty() ? last.start : offset + headings[0].start;
}

double valueOf(const std::string& s) {
    if (!s.empty() && s.front() >= '0' && s.front() <= '9')
        return std::strtod(s.c_str(), nullptr);
    int value = 0, digit = 0;
    static const Strings digits = {"零", "一", "二", "三", "四", "五", "六", "七", "八", "九"};
    for (const auto& ch : matches(s, ".")) {
        auto it = std::find(digits.begin(), digits.end(), ch.group[0]);
        if (it != digits.end())
            digit = static_cast<int>(it - digits.begin());
        else if (ch.group[0] == "两")
            digit = 2;
        else if (ch.group[0] == "十" || ch.group[0] == "百") {
            value += std::max(digit, 1) * (ch.group[0] == "十" ? 10 : 100);
            digit = 0;
        }
    }
    return value + digit;
}

bool excludedMeasurement(const std::string& text, int at) {
    const auto before = slice16(text, std::max(0, at - 96), at);
    if (!matches(before, R"((?:深度?|不足|不及|小于|未达)\s*(?:约|为|达)?\s*$)", 1).empty())
        return true;
    if (!matches(before, R"((?:多[处个条]|(?:[两二三四五六七八九十百]|[2-9]\d*|1\d+)\s*[处道条])[^。;\n]*$)", 1)
             .empty() &&
        hasAny(before, {"创口", "伤口", "创痕", "裂口", "裂创", "裂伤", "瘢痕", "疤痕"}) &&
        !matches(before, R"((?:总长度?|累计长度?|长度合计|长度累计)\s*(?:约|为|达)?\s*$)", 1).empty() &&
        matches(before, R"((?:各(?:长|为|约)|每(?:处|道)(?:长|为|约)|均(?:长|为|约))\s*(?:约|为|达)?\s*$)", 1).empty())
        return true;
    auto local = slice16(text, std::max(0, at - 24), at + 40);
    auto cues = matches(slice16(text, std::max(0, at - 32), at + 32), lesion);
    int distance = 100;
    bool scratch = false;
    for (const auto& cue : cues) {
        int rel = std::min(32, at);
        int gap = std::max({0, rel - cue.end, cue.start - rel});
        if (gap < distance) {
            distance = gap;
            scratch = cue.group[0] == "划痕";
        }
    }
    return scratch ||
           !matches(local, R"((?:手术|开颅|开胸|剖胸|开腹|剖腹)[^。;\n]{0,18}(?:切口|瘢痕|疤痕))", 1).empty();
}
} // namespace

std::vector<WoundReading> woundReadings(const std::string& text) {
    if (!hasAny(text, {"cm", "厘米"}) || matches(text, lesion, 1).empty())
        return {};
    std::map<int, WoundReading> found;
    std::vector<int> order;
    auto store = [&](const std::string& token, int pos, int start, int end) {
        if (pos < start || pos >= end || excludedMeasurement(text, pos))
            return;
        double value = valueOf(token);
        if (!std::isfinite(value))
            return;
        if (!found.count(pos))
            order.push_back(pos);
        found[pos] = {pos, start, value, slice16(text, start, end)};
    };
    const auto captured = "(" + amount + ")";
    static const Strings patterns = {
        R"((?:竖形|斜形|环形|三角形|弧形|横形|纵形)[^,、]{0,8}(?:创口|伤口)\s*约\s*)" + captured + unit,
        R"((?:裂口|裂创|裂伤|划伤)\s*(?:(?:长度|长)\s*)?约\s*)" + captured + unit,
        lesion + R"(\s*(?:(?:长度|长)\s*)?(?:为|达)?\s*)" + captured + unit,
        R"((?:瘢痕|疤痕)\s*(?:(?:长度|长)\s*)?(?:约|为|达)\s*)" + captured + unit,
        lesion + R"([^,、]{0,12}?(?:,\s*)?(?:长|长度)(?:约|为)?\s*)" + captured + unit,
        lesion +
            R"(.{0,12}?(?:,\s*)?(?:入院|急诊|法医)?(?:查体|检查)(?:记录)?(?:见|测得|量得)?(?:长|长度)(?:约|为)?\s*)" +
            captured + unit,
        R"((?:长|长度)(?:约|为)?\s*)" + captured + unit + "[^,、]{0,12}" + lesion,
        captured + unit + "(?:长|长的|大小|纵形|纵向|横形|横向|线形|缝合|縫合){1,3}[^,、]{0,8}" + lesion,
        captured + unit + "[^,、]{0,16}" + lesion};
    for (const auto& pattern : patterns)
        for (const auto& m : matches(text, pattern)) {
            const auto& token = m.group[1];
            const int pos = m.start + length16(m.group[0].substr(0, m.group[0].find(token)));
            const auto before = slice16(text, std::max(0, pos - 20), pos);
            const auto after = slice16(text, pos + length16(token), pos + length16(token) + 24);
            const auto nearby = slice16(text, std::max(0, m.start - 24), m.end + 20);
            if (!matches(
                     nearby,
                     R"((?:肺(?:部|组织|叶|上叶|下叶)?|肝(?:脏|组织)?|脾(?:脏|组织)?|肾(?:脏|组织)?|胃壁|肠壁|心脏|[左右]室|心包膜?)[^,、]{0,16}(?:裂口|裂伤|裂创|破裂))",
                     1)
                     .empty())
                continue;
            if (!matches(after, R"(^\s*(?:cm|厘米)?\s*(?:颅骨|额骨|顶骨|枕骨|颞骨|骨折|骨片|骨脊))", 1).empty() &&
                matches(before, lesion + R"([^,、]{0,12}(?:长|长度|为|约|达)\s*$)", 1).empty())
                continue;
            bool adjacent = !matches(before, R"([×xX*]\s*(?:宽|高|深)?\s*$)", 1).empty() ||
                            !matches(after, R"(^\s*(?:cm|厘米)?\s*[×xX*]\s*(?:宽|高|深)?\s*\d)", 1).empty();
            if (adjacent && matches(before, R"((?:长|长度)\s*(?:约|为|达)?\s*$)", 1).empty())
                continue;
            store(token, pos, woundStart(text, m.start), m.end);
        }

    const auto size = length16(text);
    const std::string axis = captured + R"(\s*(?:cm|厘米)?\s*[×xX*]\s*)" + captured + unit;
    for (const auto& pattern : {axis + R"(\s*(?:["“”]?Y["“”]?形)?(?:缝合)?)" + openWound,
                                "(?:缝合)?" + openWound + "[^,、]{0,12}?" + axis, axis})
        for (const auto& m : matches(text, pattern)) {
            const auto a = valueOf(m.group[1]), b = valueOf(m.group[2]);
            if (std::min(a, b) <= 0 || std::max(a, b) / std::min(a, b) < 1.5)
                continue;
            const bool scar = pattern == axis;
            if (scar) {
                const auto near = slice16(text, std::max(0, m.start - 32), m.end + 32);
                if (!hasAny(near, {"瘢痕", "疤痕"}) ||
                    (!hasAny(near, {"横行", "横向", "纵行", "纵向", "线状", "条状"}) &&
                     (std::max(a, b) / std::min(a, b) < 10 ||
                      hasAny(near, {"片状", "斑片", "椭圆", "类圆", "不规则"}))))
                    continue;
            }
            const auto& token = a >= b ? m.group[1] : m.group[2];
            auto offset = a >= b ? m.group[0].find(token) : m.group[0].rfind(token);
            store(token, m.start + length16(m.group[0].substr(0, offset)), scar ? 0 : std::max(0, m.start - 16),
                  scar ? size : m.end);
        }

    const auto separated = amount + R"(\s*(?:cm|厘米)?\s*(?:[、,+]|和|及)\s*)";
    const auto list = "(?:" + separated + ")+" + amount + unit;
    for (const auto& m :
         matches(text, lesion + R"(.{0,32}?(?:分别|各)\s*(?:(?:为|长|长度)\s*)?(?:约|大约)?\s*()" + list + ")"))
        for (const auto& n : matches(m.group[1], amount))
            store(n.group[0], m.start + length16(m.group[0].substr(0, m.group[0].find(m.group[1]))) + n.start, 0,
                  m.end);
    const auto values = "(" + amount + "(?:" + R"(\s*(?:cm|厘米)?\s*(?:[、,]|和|及)\s*(?:约|大约)?)" + amount + ")+)";
    const auto counted = captured + R"(\s*处.{0,28}?)";
    const auto qualifier = R"((?:(?:分别|各)?(?:约|大约|为|长|长度)\s*)?)";
    const Strings countedLists = {counted + qualifier + values + R"(\s*(?:cm|厘米)?.{0,24})" + lesion,
                                  counted + lesion + R"(.{0,20}?(?:,\s*)?)" + qualifier + values + R"(\s*(?:cm|厘米)?)",
                                  values + R"(\s*(?:cm|厘米)?\s*)" + captured + R"(\s*处.{0,16})" + lesion};
    for (size_t i = 0; i < countedLists.size(); ++i) {
        for (const auto& match : matches(text, countedLists[i])) {
            auto count = valueOf(match.group[i == 2 ? 2 : 1]);
            const auto& listText = match.group[i == 2 ? 1 : 2];
            auto tokens = matches(listText, amount);
            if (std::floor(count) != count || count < 2 || tokens.size() < 2 || tokens.size() > count)
                continue;
            auto start = match.start + length16(match.group[0].substr(0, match.group[0].find(listText)));
            for (const auto& n : tokens) {
                int at = start + n.start;
                if (matches(slice16(text, std::max(0, at - 8), at), R"([×xX*]\s*(?:宽|高|深)?\s*$)", 1).empty())
                    store(n.group[0], at, 0, size);
            }
        }
    }
    for (const auto& m : matches(text, "(?:(?:" + amount + unit + ")\\s*(?:[、,]|和|及)\\s*)+" + amount + unit +
                                           "(?=.{0,8}(?:瘢痕|疤痕))"))
        for (const auto& n : matches(m.group[0], amount))
            store(n.group[0], m.start + n.start, 0, size);

    if (hasAny(text, {"其中", "总长", "长度合计"}))
        for (
            const auto& m : matches(
                text,
                R"((?:面部|颈部|头部|头皮|下颌|颏下|下唇|上唇)\s*(?:创口|创痕|划痕|划伤|瘢痕|疤痕)?\s*(?:长|长度)?\s*为?\s*)" +
                    captured + unit))
            store(m.group[1], m.start + length16(m.group[0].substr(0, m.group[0].find(m.group[1]))),
                  std::max(0, m.start - 6), m.end);

    if (hasAny(text, {"瘢痕", "疤痕"}))
        for (
            const auto& m : matches(
                text,
                R"((?:左|右|双侧|两侧)?(?:颞枕部|顶枕部|后枕部|枕骨隆突部|枕项部|颞顶部|额顶部|头顶部|额部|颞部|顶部|枕部|头皮|颈后|颈部|项部)(?:发际线?(?:内|外))?\s*)" +
                    captured + unit)) {
            auto scar = matches(slice16(text, m.end, m.end + 68), "(?:头皮)?(?:瘢痕|疤痕)", 1);
            if (!scar.empty() && scar[0].start <= 64)
                store(m.group[1], m.start + length16(m.group[0].substr(0, m.group[0].find(m.group[1]))), m.start,
                      m.end + scar[0].end);
        }
    std::vector<WoundReading> readings;
    for (auto pos : order)
        readings.push_back(std::move(found.at(pos)));
    return readings;
}

namespace {
const std::string woundCount = R"(([0-9零〇一二两三四五六七八九十百]+)\s*(?:处|道))";
const std::string scalpSites = "枕骨隆突部|枕项部|头顶部|额顶部|后枕部|颞枕部|顶枕部|颞顶部|颞部|顶部|枕部|头皮";
const std::string faceSites =
    "眼内眦|眼外侧|眼外眦|外眦|眼上方|眼下方|下睑|上睑|眼睑|眉弓|眉部|前额|额部|额头|面颊|颊部|颊|颧部|鼻唇沟|鼻背|"
    "鼻梁|鼻部|鼻翼|口唇|唇上方|唇下方|上唇|下唇|唇部|下颌|面部|脸部";
const std::string otherSites = "头顶部|额顶部|颞部|枕部|头皮|头部|颈部|颈|胸部|胸|腹部|腹|背部|背|腰部|腰|肩部|肩|上肢|"
                               "下肢|大腿|小腿|手部|手指|手|膝部|膝|足部|足|踝部|踝|肋骨|骨盆";
const std::string sides = "(?:双侧|两侧|左侧|右侧|左|右)";

bool test(const std::string& text, const std::string& pattern) { return !matches(text, pattern, 1).empty(); }
int multiplicity(const Fact& f) {
    const auto& text = f.evidence;
    if (!test(text, lesion) || test(text, "[×xX*]|分别") ||
        !test(text, R"((?:各(?:长|为|约)|每(?:处|道)|均(?:长|为|约)))"))
        return 1;
    const auto counts = matches(text, woundCount, 1), measures = matches(text, amount + unit, 2);
    if (counts.empty() || measures.size() != 1 || counts[0].end > measures[0].start ||
        test(slice16(text, counts[0].end, measures[0].start), amount))
        return 1;
    double count = valueOf(counts[0].group[1]);
    return count >= 2 && count <= 12 ? static_cast<int>(count) : 1;
}

std::string scalpSite(const std::string& text) {
    if (hasAny(text, {"面部", "脸部", "眉", "眼睑", "眼外侧", "眼外眦", "外眦", "面颊", "颊", "鼻部", "口唇", "下颌"}))
        return {};
    const auto sites = matches(text, sides + "?(?:" + scalpSites + ")", 1);
    return sites.empty() ? std::string{} : sites.front().group[0];
}

bool overlappingSites(const std::set<std::string>& sites, const std::string& quote,
                      const Strings& broad, const Strings& landmarks) {
    for (const auto& first : sites) {
        for (const auto& second : sites) {
            if (first == second)
                continue;
            const bool opposite = (contains(first, "左") && contains(second, "右")) ||
                                  (contains(first, "右") && contains(second, "左"));
            const bool overlap = std::any_of(broad.begin(), broad.end(), [&](const auto& region) {
                    return contains(first, region) || contains(second, region);
                }) ||
                std::any_of(landmarks.begin(), landmarks.end(),
                            [&](const auto& region) { return contains(first, region) && contains(second, region); });
            if (!overlap || opposite)
                continue;
            const auto a = quote.find(first), b = quote.find(second);
            if (a == std::string::npos || b == std::string::npos)
                return true;
            const auto earlier = a < b ? a : b, later = a < b ? b : a;
            const auto between = quote.substr(earlier, later - earlier);
            if (!hasAny(between, {"另见", "另有", "另一", "分别"}))
                return true;
        }
    }
    return false;
}
bool overlappingScalpSites(const std::set<std::string>& sites, const std::string& quote) {
    return overlappingSites(sites, quote, {"头皮"}, {"顶", "枕", "颞", "额"});
}
std::string measurementExcerpt(const std::string& text, const Fact& f) {
    const auto& quote = f.evidence;
    if (!scalpSite(quote).empty() && test(quote, lesion) &&
        !test(quote, "手(?:背|掌|指|腕|部|食指|中指|无名指|小指|拇指)|腕部|前臂|上臂|肩部|背部|腰部|腹部|胸部|颈部|"
                     "肘部|膝部|踝部|足背|大腿|小腿") &&
        (hasAny(quote, {"分别", "各"}) || (matches(quote, amount + unit, 2).size() >= 2 && test(quote, "[、,和及]"))))
        return quote;
    const auto before = matches(firstChars(text, f.measurementAt), "[,、;。\\n]");
    const auto after = matches(slice16(text, f.measurementAt, length16(text)), "[,、;。\\n]", 1);
    return slice16(text, before.empty() ? 0 : before.back().end,
                   after.empty() ? length16(text) : f.measurementAt + after[0].start);
}
std::string faceSite(const Fact& f) {
    const auto& text = f.evidence;
    const std::string locations = faceSites + "|" + otherSites;
    for (const auto& m : matches(text, amount + R"((?=\s*(?:cm|厘米|[、,和及×xX*+])))")) {
        if (valueOf(m.group[0]) != *f.number)
            continue;
        const auto after = slice16(text, m.end, m.end + 24);
        if (!test(
                after,
                R"(^\s*(?:cm|厘米|[、,和及][^。;]{0,18}(?:cm|厘米)|[×xX*]\s*\d+(?:\.\d+)?\s*(?:cm|厘米)|\+\s*\d+(?:\.\d+)?\s*(?:cm|厘米)))"))
            continue;
        auto boundaries = matches(firstChars(text, m.start), "[。;\\n]");
        const int start = boundaries.empty() ? 0 : boundaries.back().end;
        auto prefix = slice16(text, start, m.start);
        if (test(prefix, R"([×xX*]\s*$)"))
            continue;
        auto sites = matches(prefix, locations);
        auto forward = matches(after, locations, 1);
        const bool useForward =
            !forward.empty() && test(firstChars(after, forward[0].start), R"(^\s*(?:cm|厘米)?\s*(?:位于|在|属于))");
        if (!useForward && sites.empty())
            continue;
        const auto& location = useForward ? forward.front() : sites.back();
        if (!test(location.group[0], faceSites))
            continue;
        const int localStart = std::max(start, m.start - 70);
        auto cues = matches(slice16(text, localStart, m.end + 24), "皮肤划痕|" + lesion);
        if (cues.empty())
            continue;
        const auto closest = std::min_element(cues.begin(), cues.end(), [&](const Match& a, const Match& b) {
            return std::abs(localStart + a.start - m.start) < std::abs(localStart + b.start - m.start);
        });
        if (contains(closest->group[0], "划痕"))
            continue;
        auto at = (useForward ? m.end : start) + location.start;
        auto side = matches(slice16(text, std::max(start, at - 8), at), sides);
        return (side.empty() ? std::string{} : side.back().group[0]) + location.group[0];
    }
    return {};
}

struct WoundSite {
    const Fact* fact;
    std::string site, location, excerpt;
    int count;
};
using Wounds = std::vector<WoundSite>;
using Grouped = std::vector<std::pair<std::string, Wounds>>;
// Preserve the order in which positions and anatomical locations were first observed.
Grouped byLocation(const Wounds& candidates) {
    Grouped result;
    for (const auto& w : candidates) {
        auto group = std::find_if(result.begin(), result.end(), [&](const auto& g) { return g.first == w.location; });
        if (group == result.end())
            result.emplace_back(w.location, Wounds{w});
        else
            group->second.push_back(w);
    }
    return result;
}
std::string between(const std::string& text, const Wounds& group) {
    auto [low, high] = std::minmax_element(group.begin(), group.end(), [](const WoundSite& a, const WoundSite& b) {
        return a.fact->measurementAt < b.fact->measurementAt;
    });
    return slice16(text, low->fact->measurementAt, high->fact->measurementAt + 1);
}
bool observationsDiffer(const std::string& text, const Wounds& group) {
    return group.size() > 1 &&
           test(between(text, group), R"((?:19|20)\d{2}年|手术后|术后|再次|复查|复诊|后续|随后|此后|之后|随访|再检查)");
}
void appendTotal(std::vector<WoundTotal>& totals, const Wounds& group, const Match& sentence,
                 const std::string& region) {
    if (group.empty())
        return;
    Strings parents, quotes;
    double value = 0;
    for (const auto& w : group) {
        if (w.fact->event != group.front().fact->event)
            return;
        parents.push_back(w.fact->id);
        appendUnique(quotes, w.fact->evidence);
        value += *w.fact->number * w.count;
    }
    auto quote = region == "face" ? join(quotes, "；") : trimInput(sentence.group[0]);
    totals.push_back(
        {quote, group.front().fact->event, region, std::move(parents), value, sentence.start});
}

void scalpTotal(std::vector<WoundTotal>& out, const std::string& text, const Match& sentence, const Wounds& candidates,
                int scalpMeasurements) {
    if (candidates.empty() || observationsDiffer(text, candidates))
        return;
    const auto& quote = sentence.group[0];
    if (test(quote, R"((?:既往|曾经|陈旧|旧伤|此前|之前|原有|既有|历史)[^;]{0,48}(?:创口|伤口|瘢痕|外伤|损伤))") &&
        !test(quote, R"(既往(?:史)?(?:未见|无|没有|否认|排除)|(?:未见|无|没有|否认|排除)(?:既往|历史|旧伤))"))
        return;
    const auto grouped = byLocation(candidates);
    std::set<std::string> sites;
    std::map<std::string, std::pair<int, int>> counted;
    bool repeated = false;
    for (const auto& w : candidates) {
        sites.insert(w.site);
        repeated |= w.count > 1;
        auto count = matches(w.excerpt, woundCount + "[^;]{0,48}?" + openWound, 1);
        if (count.empty() || hasAny(w.excerpt, {"瘢痕", "疤痕"}))
            continue;
        auto n = static_cast<int>(valueOf(count[0].group[1]));
        if (n >= 2) {
            auto& g = counted[w.excerpt];
            g.first = n;
            ++g.second;
        }
    }
    if (overlappingScalpSites(sites, quote))
        return;
    bool complete =
        std::all_of(counted.begin(), counted.end(), [](const auto& g) { return g.second.first == g.second.second; });
    auto scarList =
        matches(quote, "((?:" + amount + unit + R"(\s*[、,]\s*)" + ")+" + amount + unit + ")[^;]{0,8}(?:瘢痕|疤痕)", 1);
    bool listed = !scarList.empty() && !scalpSite(firstChars(quote, scarList[0].start)).empty() &&
                  matches(scarList[0].group[1], amount + unit).size() == candidates.size();
    bool separate =
        complete && (repeated || (candidates.size() >= 2 && (!counted.empty() || sites.size() == candidates.size() ||
                                                             listed || hasAny(quote, {"另有", "另见"}))));
    bool single = candidates.size() == 1 && scalpMeasurements == 1;
    if (!single && !separate && (grouped.size() < 2 || grouped.size() != candidates.size()))
        return;
    Wounds ordered;
    for (const auto& group : grouped)
        ordered.insert(ordered.end(), group.second.begin(), group.second.end());
    appendTotal(out, ordered, sentence, "scalp");
}

void facialTotal(std::vector<WoundTotal>& out, const std::string& text, const Match& sentence,
                 const Wounds& candidates) {
    if (candidates.empty() || observationsDiffer(text, candidates))
        return;
    const auto groups = byLocation(candidates);
    Wounds selected;
    bool sameSite = false;
    int count = 0;
    for (const auto& g : groups) {
        const auto& group = g.second;
        const auto& quote = group.front().fact->evidence;
        if (group.size() == 1)
            sameSite |= group[0].count > 1;
        else {
            bool same =
                std::all_of(group.begin(), group.end(), [&](const WoundSite& w) { return w.fact->evidence == quote; });
            bool counted = std::all_of(group.begin(), group.end(), [&](const WoundSite& w) {
                auto counts = matches(w.fact->evidence, woundCount, 1);
                return !counts.empty() && valueOf(counts[0].group[1]) == group.size() &&
                       hasAny(w.fact->evidence, {"分别", "各"});
            });
            if ((same && (test(quote, woundCount) || hasAny(quote, {"多处", "多道"}))) || counted)
                sameSite = true;
            else {
                auto span = between(text, group);
                bool joined =
                    test(span, "及|和") && std::any_of(group.begin(), group.end(), [](const WoundSite& w) {
                        return test(w.fact->evidence, "及|和") && matches(w.fact->evidence, lesion, 2).size() == 2;
                    });
                if (!joined && !test(span, "另见|另有|另处|另外|此外"))
                    continue;
            }
        }
        for (const auto& w : group) {
            selected.push_back(w);
            count += w.count;
        }
    }
    std::set<std::string> sites;
    for (const auto& wound : selected)
        sites.insert(wound.site);
    if (overlappingSites(sites, sentence.group[0], {"面部", "脸部"},
                         {"颊", "额", "眉", "眼", "睑", "鼻", "唇", "颌", "颧"}))
        return;
    if (count >= 2 && (groups.size() >= 2 || sameSite))
        appendTotal(out, selected, sentence, "face");
}

void auricleTotal(std::vector<WoundTotal>& out, const std::string& text, const Match& sentence,
                  const Wounds& candidates) {
    if (candidates.empty())
        return;
    if (std::any_of(candidates.begin(), candidates.end(),
                    [&](const WoundSite& w) { return w.site != candidates[0].site; }))
        return;
    if (candidates.size() > 1 && byLocation(candidates).size() == 1) {
        if (!test(between(text, candidates), "[、,和及]") ||
            !std::all_of(candidates.begin(), candidates.end(),
                         [&](const WoundSite& w) { return w.fact->evidence == candidates[0].fact->evidence; }))
            return;
    }
    appendTotal(out, candidates, sentence, "auricle");
}
} // namespace

std::vector<WoundTotal> woundTotals(const Source& source, const std::vector<Fact>& facts) {
    std::vector<const Fact*> readings;
    int scalpMeasurements = 0;
    for (const auto& fact : facts) {
        if (fact.source != source.id || fact.field != "wound_length_cm" || !fact.eligible || !fact.number ||
            *fact.number <= 0 || fact.measurementAt < 0)
            continue;
        if (!scalpSite(fact.evidence).empty())
            ++scalpMeasurements;
        if (fact.unit == "cm")
            readings.push_back(&fact);
    }
    std::vector<WoundTotal> out;
    if (readings.empty())
        return out;
    const auto& text = source.text;
    for (const auto& sentence : matches(text, R"([^。！？\n]+)")) {
        if (sentence.end - sentence.start > 500)
            continue;
        Wounds scalp, face, ear;
        for (auto f : readings) {
            int at = f->measurementAt;
            if (at < sentence.start || at >= sentence.end)
                continue;
            auto excerpt = measurementExcerpt(text, *f);
            auto site = scalpSite(excerpt);
            int count = multiplicity(*f);
            if (!site.empty()) {
                auto region = contains(site, "顶部")              ? "top"
                              : test(site, "颞枕|顶枕|后枕|枕部") ? "occipital"
                                                                  : "scalp";
                scalp.push_back({f, site, region, excerpt, count});
            }
            auto location = faceSite(*f);
            if (!location.empty())
                face.push_back({f, location, location, {}, count});
            auto prefix = slice16(text, std::max(0, at - 28), at);
            auto ears = matches(prefix, "(" + sides + ")?(耳廓内|耳廓外|耳屏|耳垂|耳背|耳前|耳后|耳廓)");
            if (!ears.empty() && contains(f->evidence, ears.back().group[2]) &&
                test(f->evidence, "创口|伤口|裂口|裂创|裂伤|瘢痕|疤痕")) {
                auto gap = slice16(prefix, ears.back().end, length16(prefix));
                if (length16(gap) <= 16 && !test(gap, "头皮|额部|颞部|面部|之后|复查|再次")) {
                    auto side = ears.back().group[1];
                    ear.push_back({f, side.empty() ? side : side.substr(0, 3), ears.back().group[2], {}, 1});
                }
            }
        }
        if (matches(sentence.group[0], R"((?:19|20)\d{2}年?\d{0,2}月?\d{0,2}日?)", 2).size() < 2) {
            scalpTotal(out, text, sentence, scalp, scalpMeasurements);
            facialTotal(out, text, sentence, face);
        }
        auricleTotal(out, text, sentence, ear);
    }
    return out;
}

bool woundSupportsFinding(const Fact& fact, const std::string& finding) {
    if (!fact.eligible || fact.field != "wound_length_cm" || !fact.number) return false;
    const auto text = normalize(finding);
    const bool scalp = text == "头皮创口" || text == "头皮瘢痕";
    const bool face = text == "面部软组织创" || text == "面部创口" || text == "面部瘢痕";
    if (!scalp && !face) return false;
    const bool scar = contains(text, "瘢痕");
    Json groups = Json::array();
    if (scalp) groups.push_back({"头皮", "头顶部", "额顶部", "颞顶部", "顶枕部", "后枕部", "颞枕部", "颞部", "枕部"});
    else {
        const auto site = faceSite(fact);
        if (site.empty()) return false;
        const auto location = matches(site, faceSites, 1);
        if (location.empty()) return false;
        groups.push_back(Json::array({location.front().group[0]}));
    }
    groups.push_back(scar ? Json::array({"瘢痕", "疤痕"}) : Json::array({"创口", "伤口", "裂口", "裂创", "裂伤"}));
    return woundMatchesPredicate(fact, groups);
}

bool woundMatchesPredicate(const Fact& fact, const Json& groups) {
    static const std::string sites =
        "头顶部|额顶部|颞顶部|顶枕部|后枕部|颞枕部|头皮|头部|枕部|颞部|" + faceSites +
        "|口角|耳廓|颈前正中|颈前部|颈前|颈部|颈|外阴|阴茎|阴囊|胸部|胸|腹部|腹|背部|背|腰部|腰|左肩|右肩|肩部|肩|上肢|"
        "上臂|前臂|肘部|腕部|下肢|髋部|大腿|股部|膝部|小腿|踝部|足部|趾部|手部|手掌|手背|手指|掌部|手|足|踝|肋骨|骨盆";
    const std::string siteTerms =
        "头|额|枕|颞|面|脸|眉|眼|颊|颧|鼻|唇|颌|耳|颈|胸|腹|背|腰|肩|肢|腿|手|膝|足|踝|肋|骨盆";
    Strings quotes;
    for (const auto& ref : fact.refs) {
        auto quote = ref.at("evidence").get<std::string>();
        if (quote != fact.evidence)
            appendUnique(quotes, quote);
    }
    if (quotes.empty())
        quotes.push_back(fact.evidence);
    for (const auto& text : quotes) {
        if (!test(text, "创口|伤口|裂口|裂创|裂伤|切口|瘢痕|疤痕|划伤"))
            continue;
        const auto locations = matches(text, sites + "|[;。\\n]");
        std::vector<std::pair<std::string, std::string>> contexts;
        auto record = [&](const Match& m) {
            auto next = std::lower_bound(locations.begin(), locations.end(), m.end,
                                         [](const Match& site, int end) { return site.start < end; });
            int start = 0, end = next == locations.end() ? length16(text) : next->start;
            std::string site;
            if (next != locations.begin()) {
                const auto& prev = *std::prev(next);
                if (prev.end <= m.start) {
                    start = prev.start;
                    if (!test(prev.group[0], "[;。\\n]"))
                        site = prev.group[0];
                }
            }
            contexts.emplace_back(site, slice16(text, start, end));
        };
        for (const auto& m : matches(text, "(" + amount + ")" + unit))
            if (valueOf(m.group[1]) == *fact.number)
                record(m);
        for (const auto& m : matches(text, "(" + amount + R"()\s*(?:(?:cm|厘米)\s*)?[×xX*]\s*()" + amount + ")" + unit))
            if (std::max(valueOf(m.group[1]), valueOf(m.group[2])) == *fact.number)
                record(m);
        if (contexts.empty())
            continue;
        const bool supported = std::any_of(contexts.begin(), contexts.end(), [&](const auto& ctx) {
            return std::all_of(groups.begin(), groups.end(), [&](const Json& group) {
                const bool regional = std::any_of(group.begin(), group.end(), [&](const Json& alias) {
                    return test(alias, siteTerms);
                });
                if (regional && fact.unit == "cross_region") return false;
                return std::any_of(group.begin(), group.end(), [&](const Json& alias) {
                    const auto& term = alias.get_ref<const std::string&>();
                    const auto& text = regional ? ctx.first : ctx.second;
                    bool faceEquivalent = false;
                    if (regional && test(term, faceSites) && test(text, faceSites)) {
                        auto location = matches(text, faceSites, 1).front().group[0];
                        auto target = matches(term, faceSites, 1).front().group[0];
                        auto trimSite = [](std::string& value) {
                            const std::string suffix = "部";
                            if (value.size() > suffix.size() && value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0)
                                value.erase(value.size() - suffix.size());
                            const std::string prefix = "面";
                            if (value.size() > prefix.size() && value.compare(0, prefix.size(), prefix) == 0)
                                value.erase(0, prefix.size());
                        };
                        trimSite(location);
                        trimSite(target);
                        faceEquivalent = !location.empty() && location == target;
                    }
                    return contains(text, term) || faceEquivalent ||
                           (term == "眼睑" && hasAny(text, {"下睑", "上睑"})) ||
                           (term == "口唇" && contains(text, "唇角"));
                });
            });
        });
        if (supported)
            return true;
    }
    return false;
}

bool scalpParentsSupportTotal(const Fact& total, const std::vector<Fact>& facts) {
    std::set<std::string> sites;
    std::set<std::string> parents;
    double sum = 0;
    for (const auto& id : total.parents) {
        if (!parents.insert(id).second) return false;
        auto f = std::find_if(facts.begin(), facts.end(), [&](const Fact& fact) { return fact.id == id; });
        if (f == facts.end() || !f->eligible || !f->number || f->event != total.event)
            return false;
        std::string site;
        for (const auto& m : matches(f->evidence, "(" + amount + ")" + unit)) {
            if (valueOf(m.group[1]) != *f->number)
                continue;
            auto before = matches(firstChars(f->evidence, m.start), "[,、;。\\n]");
            auto after = matches(slice16(f->evidence, m.end, length16(f->evidence)), "[,、;。\\n]", 1);
            site = scalpSite(slice16(f->evidence, before.empty() ? 0 : before.back().end,
                                     after.empty() ? length16(f->evidence) : m.end + after[0].start));
            if (!site.empty())
                break;
        }
        if (site.empty()) {
            const auto amounts = matches(total.evidence, "(" + amount + ")" + unit);
            if (std::count_if(amounts.begin(), amounts.end(),
                              [&](const Match& m) { return valueOf(m.group[1]) == *f->number; }) != 1)
                return false;
            site = scalpSite(total.evidence);
        }
        if (site.empty())
            return false;
        sites.insert(site);
        sum += *f->number * multiplicity(*f);
    }
    const bool separate =
        sites.size() == total.parents.size() ||
        test(total.evidence, woundCount + "|另有|另见|多处|分别|各有|两道|多道|[0-9零〇一二两三四五六七八九十百]+\\s*["
                                          "条道].{0,24}(?:瘢痕|疤痕)") ||
        test(total.evidence, "(?:" + amount + unit + "\\s*[、,]\\s*)+" + amount + unit + ".{0,8}(?:瘢痕|疤痕)");
    const double tolerance = 8 * std::numeric_limits<double>::epsilon() *
                             std::max({1.0, std::abs(sum), std::abs(*total.number)});
    return separate && !overlappingScalpSites(sites, total.evidence) &&
           std::abs(sum - *total.number) <= tolerance;
}

bool facialParentsSupportTotal(const Fact& total, const std::vector<Fact>& facts) {
    // Only the source-based wound aggregation may establish this total.
    if (total.origin != FactOrigin::Parser || total.field != "aggregate_wound_length_cm" ||
        total.aggregateRegion != "face" || !total.number || total.parents.empty()) return false;
    std::set<std::string> seen;
    double sum = 0;
    for (const auto& id : total.parents) {
        if (!seen.insert(id).second) return false;
        const auto parent = std::find_if(facts.begin(), facts.end(), [&](const Fact& f) { return f.id == id; });
        if (parent == facts.end() || !parent->eligible || parent->field != "wound_length_cm" ||
            parent->unit != "cm" || !parent->number || parent->event != total.event ||
            parent->source != total.source || faceSite(*parent).empty()) return false;
        sum += *parent->number * multiplicity(*parent);
    }
    const double tolerance = 8 * std::numeric_limits<double>::epsilon() *
                             std::max({1.0, std::abs(sum), std::abs(*total.number)});
    return std::abs(sum - *total.number) <= tolerance;
}

} // namespace appraisal
