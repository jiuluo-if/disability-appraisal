#include "appraisal.hpp"
#include <algorithm>
#include <charconv>

namespace appraisal {
namespace {
struct ProofPath {
    std::vector<const Fact*> facts;
    std::vector<size_t> leaves;
};
struct Check {
    std::optional<bool> met;
    std::vector<const Fact*> proof;
    std::vector<size_t> leaves;
    std::vector<ProofPath> paths;
};

bool hasField(const Json& spec, const Fact& fact) {
    if (spec.at("field") == fact.field)
        return true;
    const auto it = spec.find("fields");
    return it != spec.end() && std::find(it->begin(), it->end(), fact.field) != it->end();
}

bool anyPhrase(const Json& spec, const char* key, const std::string& evidence) {
    if (!spec.contains(key))
        return false;
    for (const auto& value : spec[key]) {
        if (value.is_string() && contains(evidence, normalize(value.get_ref<const std::string&>())))
            return true;
    }
    return false;
}

bool historicalFinding(const std::string& evidence, const std::string& finding) {
    if (finding.empty() || !hasAny(evidence, {"既往", "既有", "历史", "陈旧", "原有", "此前", "术前", "曾"}))
        return false;
    auto pos = evidence.find(finding);
    if (pos == std::string::npos)
        return false;
    auto before = evidence.substr(0, pos + finding.size());
    const auto cues = matches(
        before,
        R"(既往(?:史)?|既有|历史(?:病历|手术|病史|资料)|陈旧|原有|此前|术前|曾(?:经|于|在|行|接受|做过|做|切除|修补|施行)|(?:本次|此次|当前)(?:交通)?(?:事故|外伤|受伤|损伤)|[。;\n])");
    return !cues.empty() && !hasAny(cues.back().group[0], {"本次", "此次", "当前", "。", ";", "\n"});
}

bool hasQuantifiedRequirement(const std::string& text) {
    return !matches(text, R"((?:[0-9一二两三四五六七八九十]+(?:\.[0-9]+)?|[ⅠⅡⅢⅣⅤⅥ]+|[IVX]+)\s*(?:周|天|日|个月|月|年|级|度|平方厘米|厘米|cm2|cm|mm|dBHL|%|％|分|处|根|枚|节|只))", 1).empty();
}

bool traumaCausationSupported(const std::string& quote, const std::string& context) {
    const auto position = context.find(quote);
    if (quote.empty() || position == std::string::npos)
        return false;
    const int start = length16(context.substr(0, position));
    const auto local = slice16(context, std::max(0, start - 24),
                               std::min(length16(context), start + length16(quote) + 16));
    for (const auto& part : matches(local, R"([^,，。;；\n]+)")) {
        const auto at = part.group[0].find(quote);
        if (at == std::string::npos)
            continue;
        const auto before = part.group[0].substr(0, at);
        const auto after = part.group[0].substr(at + quote.size());
        if (hasAny(quote, {"外伤性", "创伤性"}) ||
            !matches(before, R"((?:外伤性|创伤性|(?:外伤|创伤|受伤|撞击|击打|摔伤|车祸)(?:导致|引起|造成|致)(?:了)?)$)", 1).empty() ||
            !matches(after, R"(^(?:系|由|因)(?:本次)?(?:外伤|创伤)(?:所致|导致|引起)?)", 1).empty())
            return true;
    }
    return false;
}

constexpr char quantityPattern[] = R"((?<![0-9.第])([0-9]{1,6}(?:\.[0-9]{1,4})?|[一二两三四五六七八九十]+)\s*(dBHL|平方厘米|厘米|cm2|cm|mm|个月|周|天|日|月|年|级|度|%|％|分|处|根|枚|节|只))";

double quantityValue(const std::string& token) {
    if (!token.empty() && token.front() >= '0' && token.front() <= '9')
        return std::stod(token);
    const Strings digits = {"一", "二", "三", "四", "五", "六", "七", "八", "九"};
    int value = 0, digit = 0;
    for (const auto& part : matches(token, ".")) {
        const auto& c = part.group[0];
        const auto it = std::find(digits.begin(), digits.end(), c);
        if (it != digits.end()) digit = int(it - digits.begin()) + 1;
        else if (c == "两") digit = 2;
        else if (c == "十") { value += (digit ? digit : 1) * 10; digit = 0; }
    }
    return value + digit;
}

bool severityCompatible(const std::string& condition, const std::string& quote, bool requireExplicit) {
    constexpr const char* severity = "极重度|中重度|轻中度|重度|中度|轻度";
    const auto requiredSeverity = matches(condition, severity);
    if (requiredSeverity.empty())
        return true;
    const auto quotedSeverity = matches(quote, severity);
    if (quotedSeverity.empty())
        return !requireExplicit;
    std::set<std::string> required, quoted;
    for (const auto& item : requiredSeverity) required.insert(item.group[0]);
    for (const auto& item : quotedSeverity) quoted.insert(item.group[0]);
    return required == quoted;
}

bool localCausalSupport(const std::string& quote, const std::string& context, bool injuryRequired) {
    if (quote.empty())
        return false;
    for (const auto& part : matches(context, R"([^,，。;；\n]+)")) {
        if (!contains(part.group[0], quote))
            continue;
        const bool cue = hasAny(part.group[0], {"导致", "引起", "造成", "所致", "遗留", "后遗", "继发", "损伤致", "骨折致"});
        const bool injury = hasAny(part.group[0], {"外伤", "创伤", "损伤", "受伤", "伤后", "骨折", "挫伤", "断裂", "破裂", "穿孔",
                                                 "遗留", "后遗"});
        if (cue && (!injuryRequired || injury))
            return true;
    }
    return false;
}

bool matchWords(const Json& spec, const Fact& fact, const std::string& finding) {
    if (fact.field.rfind("scoped_", 0) == 0 || fact.field == "measurement" || fact.field == "prior_injury")
        return false;
    if (historicalFinding(fact.evidence, finding))
        return false;
    if (!severityCompatible(finding, fact.evidence, true))
        return false;
    if (hasAny(finding, {"遗留", "后遗", "该损伤", "该骨折", "损伤致", "骨折致", "导致", "所致", "继发"}) &&
        !localCausalSupport(fact.evidence, fact.evidence, true))
        return false;
    // A verified factual quote can state a condition verbatim even when its main field is a measurement.
    for (const char* key : {"values", "valueIncludes"}) {
        auto terms = spec.find(key);
        if (terms == spec.end())
            continue;
        for (const auto& term : *terms) {
            if (!term.is_string())
                continue;
            auto pos = fact.evidence.find(normalize(term.get_ref<const std::string&>()));
            if (pos == std::string::npos)
                continue;
            if (matches(
                    fact.evidence.substr(0, pos),
                    R"((?:未见|未发现|未提示|未查见|未检查出|未提及|未记载|未注明|未提供|未出现|没有|不存在|否认|排除|无)[^,。!?;、\n]{0,18}$)",
                    1)
                    .empty())
                return true;
        }
    }
    if (!hasField(spec, fact) && spec.at("field") != "clinical_finding")
        return false;
    const auto values = spec.find("values");
    if (values != spec.end() && std::find(values->begin(), values->end(), fact.value) != values->end()) {
        if (!fact.value.is_string())
            return true;
        if (fact.certainty == "derived" && fact.value == "外伤性鼓膜穿孔6周不能自行愈合")
            return true;
        auto value = fact.value.get<std::string>();
        if (hasAny(value, {"外伤性", "创伤性"})) {
            const auto prefix = value.find("外伤性") != std::string::npos ? "外伤性" : "创伤性";
            auto finding = value;
            finding.erase(finding.find(prefix), std::string(prefix).size());
            if (!traumaCausationSupported(normalize(finding), fact.evidence))
                return false;
        }
        if (fact.value == "rib_fracture")
            return contains(fact.evidence, "肋骨") && contains(fact.evidence, "骨折");
        if (hasQuantifiedRequirement(value) && !contains(fact.evidence, normalize(value)))
            return false;
        const int size = length16(value);
        return anyPhrase(spec, "evidenceAliases", fact.evidence) ||
               (size >= 2 && contains(fact.evidence, slice16(value, size - 2, size)) &&
                !hasAny(fact.evidence, {"未见", "未发现", "没有", "否认", "排除"}));
    }
    return fact.value.is_string() && anyPhrase(spec, "valueIncludes", fact.value.get_ref<const std::string&>()) &&
           anyPhrase(spec, "evidenceAliases", fact.evidence);
}

bool compare(double actual, const std::string& op, double target) {
    if (op == "gte")
        return actual >= target;
    if (op == "gt")
        return actual > target;
    if (op == "lte")
        return actual <= target;
    if (op == "lt")
        return actual < target;
    return op == "eq" && actual == target;
}

bool quantifiedSupport(const std::string& condition, const std::string& quote) {
    const auto required = matches(condition, quantityPattern);
    const auto measured = matches(quote, quantityPattern);
    if (required.empty() || measured.empty())
        return false;
    auto operation = [](const std::string& text, const Match& match) {
        const auto before = slice16(text, std::max(0, match.start - 3), match.start);
        const auto after = slice16(text, match.end, std::min(length16(text), match.end + 3));
        if (hasAny(before, {"≥", ">=", "不少于", "至少"}) || hasAny(after, {"以上"})) return std::string("gte");
        if (hasAny(before, {"≤", "<=", "不超过"}) || hasAny(after, {"以下"})) return std::string("lte");
        if (hasAny(before, {">", "超过"})) return std::string("gt");
        if (hasAny(before, {"<", "低于"})) return std::string("lt");
        return std::string("eq");
    };
    std::set<size_t> used;
    for (const auto& target : required) {
        bool supported = false;
        for (size_t i = 0; i < measured.size(); ++i) {
            const auto& actual = measured[i];
            const auto before = slice16(quote, std::max(0, actual.start - 3), actual.start);
            const auto after = slice16(quote, actual.end, std::min(length16(quote), actual.end + 3));
            if (used.count(i) || target.group[2] != actual.group[2] || operation(quote, actual) != "eq")
                continue;
            if (hasAny(before, {"约", "近", "未达", "不足", "～", "至", "到", "±", "-", "~"}) ||
                hasAny(after, {"左右", "上下", "余"}))
                continue;
            if (compare(quantityValue(actual.group[1]), operation(condition, target), quantityValue(target.group[1]))) {
                used.insert(i);
                supported = true;
                break;
            }
        }
        if (!supported)
            return false;
    }
    return true;
}

struct EventAges {
    std::optional<int> injury, assessment;
};
struct Context {
    const Evidence& evidence;
    const Material& material;
    const std::map<std::string, EventAges>& ages;
};

bool surgicalWound(const std::string& text) {
    return hasAny(text, {"手术创口", "手术伤口", "手术切口", "手术瘢痕", "手术疤痕", "术后切口", "术后创口",
                         "术后伤口", "术后瘢痕", "术后疤痕", "手术形成的瘢痕", "手术形成的创口"});
}

bool treatmentWound(const Json& node, const Fact& fact, const Material& material) {
    if (node.value("ageAdjustment", "") != "injury_standard_6_18" || !node.contains("predicate") ||
        !contains(node.at("predicate").at("field").get_ref<const std::string&>(), "wound_length"))
        return false;
    if (surgicalWound(fact.evidence))
        return true;
    for (const auto& p : material.passages) {
        if (p.source != fact.source || fact.evidence.empty())
            continue;
        const auto at = p.text.find(fact.evidence);
        if (at == std::string::npos)
            continue;
        const int start = length16(p.text.substr(0, at));
        const int end = start + length16(fact.evidence);
        if (surgicalWound(slice16(p.text, std::max(0, start - 20), std::min(length16(p.text), end + 20))))
            return true;
    }
    return false;
}

bool fitsMeasurement(const Json& predicate, const Fact& fact, const std::vector<Fact>& facts) {
    const auto field = predicate.at("field").get<std::string>();
    bool scalp = false;
    if (field == "aggregate_wound_length_cm" && predicate.contains("evidenceGroups"))
        for (const auto& group : predicate.at("evidenceGroups"))
            scalp |= std::find(group.begin(), group.end(), "头皮") != group.end();
    const bool singleWound = fact.field == "wound_length_cm" && (field == "wound_length_cm" || scalp);
    if (!fact.number || (fact.unit != predicate.value("unit", "") && !(singleWound && fact.unit == "cross_region")))
        return false;
    if (singleWound)
        return woundMatchesPredicate(fact, predicate.value("evidenceGroups", Json::array()));
    if (fact.aggregateRegion == "scalp" && !scalpParentsSupportTotal(fact, facts))
        return false;
    if (predicate.value("sides", "") == "both" && fact.side != "双")
        return false;
    if (fact.field != field && fact.field != "measurement")
        return false;
    if (field == "orbital_enophthalmos_cm" && fact.field != field)
        return false;
    if (fact.field == "measurement" && !predicate.contains("evidenceGroups")) {
        static const std::map<std::string, Strings> markers = {
            {"skin_avulsion_area_cm2", {"皮肤撕脱", "撕脱伤"}},
            {"skin_defect_area_cm2", {"皮肤缺损"}},
            {"skin_abrasion_area_cm2", {"皮肤擦伤", "擦伤面积"}},
            {"skin_contusion_area_cm2", {"皮肤挫伤", "挫伤面积"}},
            {"scalp_abrasion_area_cm2", {"头皮擦伤"}},
            {"gcs_score", {"GCS", "格拉斯哥"}},
            {"wound_length_cm", {"创口", "瘢痕", "伤口", "疤痕", "裂伤"}}};
        auto it = markers.find(field);
        if (it == markers.end() || std::none_of(it->second.begin(), it->second.end(),
                                                [&](const auto& marker) { return contains(fact.evidence, marker); }))
            return false;
        if (field == "gcs_score" && (*fact.number < 3 || *fact.number > 15))
            return false;
    }
    if (predicate.contains("evidenceGroups")) {
        // Region-specific wound lengths must name a concrete location in the measured quote.
        if (field == "wound_length_cm" && predicate["evidenceGroups"][0][0] == "肢体" &&
            !hasAny(fact.evidence, {"上肢", "上臂", "前臂", "肘", "腕", "手", "肩", "下肢", "髋", "大腿", "股", "膝",
                                    "小腿", "踝", "足", "趾"}))
            return false;
        for (const auto& group : predicate["evidenceGroups"])
            if (std::none_of(group.begin(), group.end(), [&](const Json& term) {
                    return contains(fact.evidence, normalize(term.get<std::string>()));
                }))
                return false;
    }
    if (fact.field == "measurement") {
        bool aggregate = hasAny(fact.evidence, {"累计", "合计", "总计", "总长", "总面积", "共长"});
        if (field.rfind("aggregate_", 0) == 0 && !aggregate) {
            // A single measured scalp wound is also a lower bound for the total length.
            if (field != "aggregate_wound_length_cm" || !contains(fact.evidence, "头皮"))
                return false;
        }
        if (field.rfind("aggregate_", 0) != 0 && aggregate)
            return false;
        if (field == "facial_scar_width_cm" && !hasAny(fact.evidence, {"宽", "宽度"}))
            return false;
        if ((field.find("length") != std::string::npos || field == "wound_length_cm") &&
            !hasAny(fact.evidence, {"长", "长度"}))
            return false;
    }
    return true;
}

std::optional<double> threshold(const Json& node, const EventAges& age) {
    double target = node["predicate"]["value"];
    if (!node.contains("ageAdjustment"))
        return target;
    if (!age.injury)
        return node["ageAdjustment"] == "injury_standard_6_18" ? std::optional<double>(target) : std::nullopt;
    auto factor = [](int age, bool injury) {
        if (age <= 6)
            return 0.5;
        if (age <= 10 && injury)
            return 0.6;
        return age <= 14 ? 0.8 : 1.0;
    };
    const bool injury = node["ageAdjustment"] == "injury_standard_6_18";
    auto scale = factor(*age.injury, injury);
    if (!injury && (!age.assessment || factor(*age.assessment, false) != scale))
        return {};
    // For a child the width of a facial scar must still meet the unscaled width.
    if (node["predicate"]["field"] != "facial_scar_width_cm")
        target *= scale;
    return target;
}

bool limbCounterexample(const std::string& report, const Fact& fact) {
    if (hasAny(report, {"与本次无关", "仍未证实", "诊断已排除", "畸形愈合", "骨折不愈合", "骺板断裂", "假关节",
                        "慢性骨髓炎", "关节面是否受累", "粉碎", "撕脱", "胫腓骨", "尺桡骨", "桡尺骨"}))
        return true;
    if (!matches(report, R"((?<!未)(?<!不)(?<!未见)(?:累及|延伸至|波及|涉及)[^,]{0,5}关节面)", 1).empty())
        return true;
    if (contains(report, "另见") &&
        !matches(report,
                 R"((?<![左右侧])((?:左侧?|右侧?)?(?:肱骨|桡骨|尺骨|股骨|胫骨|腓骨)[^,]{0,12}?骨折)[^,]*,另见\s*\1)",
                 1)
             .empty())
        return true;
    bool left = contains(report, "左"), right = contains(report, "右");
    if ((left && !right && contains(fact.side, "右")) || (right && !left && contains(fact.side, "左")))
        return false;
    if (!matches(
             report,
             R"((?:^|,)(?:后续|随后|再次)(?:复查|检查)(?:可见|发现)[^,]{0,20}(?:肱骨|桡骨|尺骨|股骨|胫骨|腓骨)[^,]{0,12}骨折)",
             1)
             .empty()) {
        for (const auto* bone : {"肱骨", "桡骨", "尺骨", "股骨", "胫骨", "腓骨"})
            if (contains(fact.side, bone) && contains(report, bone))
                return true;
    }
    if (contains(fact.side, "股骨") && hasAny(report, {"髋", "股骨头"}) && contains(report, "置换"))
        return true;
    if (matches(report, R"((?:未见|排除|否认)(?:明显|新的)?骨折)", 1).empty())
        return false;
    if (hasAny(report, {"头部", "颅脑", "肋骨", "胸部", "腰椎"}))
        return false;
    const std::pair<const char*, const char*> exams[] = {
        {"上臂", "肱骨"}, {"前臂", "桡骨尺骨"}, {"大腿", "股骨"}, {"小腿", "胫骨腓骨"}};
    for (const auto& [location, bones] : exams)
        if (contains(report, location)) {
            for (auto bone : {"肱骨", "桡骨", "尺骨", "股骨", "胫骨", "腓骨"})
                if (contains(bones, bone) && contains(fact.side, bone))
                    return true;
            return false;
        }
    return true;
}

bool counterexample(const Context& ctx, const Fact& fact) {
    // A model can omit a later negative examination. Retain its full source context.
    for (const auto& p : ctx.material.passages) {
        if (!ctx.material.inScope(p) || p.source != fact.source ||
            (!p.event.empty() && !fact.event.empty() && p.event != fact.event))
            continue;
        if (fact.field == "scoped_limb_bone_fracture" && limbCounterexample(p.text, fact))
            return true;
        if (p.text == fact.evidence || !contains(p.text, fact.evidence))
            continue;
        auto pos = p.text.find(fact.evidence);
        while (pos != std::string::npos) {
            auto comma = pos ? p.text.rfind(',', pos - 1) : std::string::npos;
            auto end = p.text.find(',', pos + fact.evidence.size());
            size_t start = comma == std::string::npos ? 0 : comma + 1;
            auto local = p.text.substr(start, end == std::string::npos ? end : end - start);
            if (hasAny(local, {"未见", "否认", "未发现", "排除", "未证实", "可疑", "待核", "已纠正"}))
                return true;
            pos = p.text.find(fact.evidence, pos + fact.evidence.size());
        }
    }
    return false;
}

bool explicitNegation(const Json& spec, const std::string& quote) {
    for (const auto& segment : matches(quote, "[^,。！？;、\\n]+")) {
        for (const char* key : {"values", "valueIncludes", "evidenceAliases"}) {
            if (!spec.contains(key))
                continue;
            for (const auto& term : spec.at(key)) {
                if (!term.is_string() || term.get_ref<const std::string&>().empty())
                    continue;
                auto at = segment.group[0].find(normalize(term));
                if (at != std::string::npos &&
                    !matches(segment.group[0].substr(0, at),
                             R"((?:未见|未发现|未提示|未查见|未检查出|没有|不存在|否认|排除|无).{0,18}$)",
                             1)
                         .empty())
                    return true;
            }
        }
    }
    return false;
}

Check leaf(const Json& node, const Context& ctx) {
    Check yes, no;
    const std::string field = node.contains("predicate") ? node["predicate"]["field"].get<std::string>() : "";
    const bool sided = field == "scoped_limb_bone_fracture" || field == "scoped_abdominal_bleeding_surgery";
    bool anyMeasurement =
        (field == "wound_length_cm" || field == "aggregate_wound_length_cm" || field == "dental_loss_count") &&
        node["predicate"]["operator"] == "gte";
    std::vector<const Fact*> readings;
    std::map<std::string, double> exact;
    std::set<std::string> excludedSides;
    bool ambiguous = false;
    bool measured = node.contains("predicate");
    std::map<std::string, std::vector<const Fact*>> unknownAgeReadings;
    for (const auto& f : ctx.evidence.facts) {
        if (f.source != "description")
            continue;
        if (measured && treatmentWound(node, f, ctx.material))
            continue;
        if (!measured && !f.eligible && !hasField(node.at("factMatch"), f))
            continue;
        if (measured ? !fitsMeasurement(node["predicate"], f, ctx.evidence.facts)
                     : !matchWords(node["factMatch"], f, node.value("sourceText", std::string{})))
            continue;
        const auto foundAge = ctx.ages.find(f.event);
        const auto age = foundAge == ctx.ages.end() ? EventAges{} : foundAge->second;
        auto target = measured ? threshold(node, age) : std::optional<double>{};
        if (measured && !target)
            continue;
        if (f.eligible && (f.side == "total" || field == "scoped_pleural_lung_collapse_percent")) {
            auto saved = exact.emplace(f.side, *f.number);
            if (!saved.second && saved.first->second != *f.number)
                ambiguous = true;
        }
        if (!f.eligible) {
            if (sided && f.certainty == "excluded")
                excludedSides.insert(f.side);
            else if (f.certainty == "excluded" && !measured && explicitNegation(node["factMatch"], f.evidence)) {
                no.met = false;
                no.proof.push_back(&f);
            } else if (f.number)
                ambiguous = true;
            continue;
        }
        if (counterexample(ctx, f)) {
            ambiguous = true;
            continue;
        }
        if (measured && node.value("ageAdjustment", "") == "injury_standard_6_18" && !age.injury &&
            node["predicate"]["operator"] == "gte" && f.field == field)
            unknownAgeReadings[f.event].push_back(&f);
        if (anyMeasurement)
            readings.push_back(&f);
        if (!measured || compare(*f.number, node["predicate"]["operator"], *target)) {
            yes.met = true;
            yes.proof.push_back(&f);
        } else if (f.field.rfind("scoped_", 0) != 0 && !(node.contains("ageAdjustment") && !age.injury)) {
            // A list of named sites is a lower bound, not an exhaustive negative finding.
            no.met = false;
            no.proof.push_back(&f);
        }
    }
    if (sided) {
        for (auto* f : yes.proof)
            for (const auto& side : excludedSides)
                if (contains(f->side, side) || contains(side, f->side))
                    ambiguous = true;
        if (field == "scoped_abdominal_bleeding_surgery" && excludedSides.size() == 2 && !yes.met) {
            no.met = false;
            for (const auto& f : ctx.evidence.facts)
                if (f.field == field && f.certainty == "excluded")
                    no.proof.push_back(&f);
        }
    }
    if (measured && yes.met && no.met && !ambiguous) {
        // A below-threshold measurement of another established injury does
        // not contradict a qualifying measurement of this injury.
        const bool separate = std::all_of(yes.proof.begin(), yes.proof.end(), [&](const Fact* positive) {
            return !positive->injuryEntity.empty() && !hasAny(positive->evidence, {"总长", "总面积", "合计", "累计", "共计"}) &&
                std::all_of(no.proof.begin(), no.proof.end(), [&](const Fact* negative) {
                    return !negative->injuryEntity.empty() && positive->injuryEntity != negative->injuryEntity &&
                           !hasAny(negative->evidence, {"总长", "总面积", "合计", "累计", "共计"}) &&
                           positive->event == negative->event;
                });
        });
        if (separate)
            no = {};
    }
    if (anyMeasurement && yes.met && !no.met && !ambiguous)
        return yes;
    // Below half of the adult threshold a complete surface measurement excludes the
    // condition even if the material does not establish the age at injury.
    if (!yes.met && !ambiguous && unknownAgeReadings.size() == 1) {
        const auto& group = unknownAgeReadings.begin()->second;
        const auto& f = *group.front();
        bool complete = field.rfind("burn_area_", 0) == 0 || field == "facial_skin_abnormality_area_cm2" ||
                        field == "surface_scar_area_cm2";
        if (group.size() == 1) {
            if (field == "aggregate_wound_length_cm")
                complete = f.aggregateRegion == "scalp" &&
                           hasAny(f.evidence, {"两处", "多处", "分别", "总长", "累计", "合计", "共计"});
            else if (field == "contusion_tbsa_percent" || field == "aggregate_surface_scar_area_cm2" ||
                     field.rfind("scalp_", 0) == 0 || field.rfind("skin_", 0) == 0)
                complete = hasAny(f.evidence, {"累计", "总面积", "合计", "共计"});
        }
        if (complete && std::all_of(group.begin(), group.end(), [&](const Fact* item) {
                return *item->number < node["predicate"]["value"].get<double>() * .5;
            })) {
            no.met = false;
            no.proof = anyMeasurement ? readings : group;
        }
    }
    if (ambiguous || (yes.met && no.met))
        return {};
    if (measured && no.met && !no.proof.empty() && std::all_of(no.proof.begin(), no.proof.end(), [](const Fact* f) {
            return f->number && !f->injuryEntity.empty() && !hasAny(f->evidence, {"总长", "总面积", "合计", "累计", "共计"});
        }))
        return {}; // One injury's measurement cannot exclude other injuries.
    if (yes.met && field == "scoped_limb_bone_fracture") {
        for (const auto& f : yes.proof)
            if (f->side != yes.proof.front()->side || f->number != yes.proof.front()->number)
                return {};
    }
    return yes.met ? yes : no;
}

bool requiresInjuryLink(const Json& node) {
    if (hasAny(node.value("sourceText", std::string{}),
               {"遗留", "后遗", "该损伤", "该骨折", "损伤致", "骨折致", "导致", "所致", "继发"}))
        return true;
    return node.contains("children") && std::any_of(node.at("children").begin(), node.at("children").end(),
        [](const Json& child) { return requiresInjuryLink(child); });
}

bool sameOrigin(const std::vector<Check>& checks, bool sharedFact, bool linkedInjury,
                const std::string& relationText = {}) {
    if (checks.empty())
        return false;
    const auto eventFact = [](const Fact* fact) {
        return fact->field == "age_at_injury_years" || fact->field == "age_at_assessment_years" ||
               fact->field == "injury_date";
    };
    // A reference such as 该眼 explicitly relates separate structures to the
    // same side and organ. A shared event alone is insufficient.
    std::string region;
    const auto references = matches(relationText, R"(该(眼|耳|手|足|膝|髋|肩|肘|腕|踝))", 1);
    if (!linkedInjury && !references.empty())
        region = references.front().group[1];
    auto side = [](const Fact* fact) -> std::string {
        if (fact->side == "left" || fact->side == "右侧" || fact->side == "右")
            return fact->side == "left" ? "left" : "right";
        if (fact->side == "right" || fact->side == "左侧" || fact->side == "左")
            return fact->side == "right" ? "right" : "left";
        const bool left = contains(fact->evidence, "左"), right = contains(fact->evidence, "右");
        return left == right ? std::string{} : left ? "left" : "right";
    };
    auto anchor = std::find_if(checks.begin(), checks.end(), [&](const Check& check) {
        return std::any_of(check.proof.begin(), check.proof.end(), [&](const Fact* f) { return !eventFact(f); });
    });
    if (anchor == checks.end())
        anchor = checks.begin();
    for (auto* first : anchor->proof) {
        if (eventFact(first) && std::any_of(anchor->proof.begin(), anchor->proof.end(),
                                           [&](const Fact* f) { return !eventFact(f); }))
            continue;
        bool common = std::all_of(checks.begin(), checks.end(), [&](const Check& c) {
            if (&c == &*anchor)
                return true;
            auto match = std::find_if(c.proof.begin(), c.proof.end(), [&](const Fact* f) {
                const bool sameEntity = !first->injuryEntity.empty() && first->injuryEntity == f->injuryEntity;
                std::set<std::string> bones;
                for (const auto& bone : matches(first->evidence, "肋骨|股骨|胫骨|腓骨|肱骨|桡骨|尺骨|锁骨|颅骨|椎骨|掌骨|指骨|跖骨|趾骨"))
                    bones.insert(bone.group[0]);
                const bool sameFractureCount = first->source == f->source && first->evidence == f->evidence &&
                    contains(first->evidence, "骨折") && bones.size() <= 1 &&
                    !hasAny(first->evidence, {"，", ",", "。", "；", ";", "另", "分别"}) &&
                    ((first->field == "fracture_site_count" &&
                      (f->field == "injury_type" || f->field == "clinical_finding")) ||
                     (f->field == "fracture_site_count" &&
                      (first->field == "injury_type" || first->field == "clinical_finding"))) &&
                    !matches(first->evidence, R"((?:共|累计|合计)?\s*[0-9一二两三四五六七八九十]+\s*处)", 1).empty();
                const bool sameRegion = !region.empty() && !first->injuryEntity.empty() && !f->injuryEntity.empty() &&
                    !first->event.empty() && first->event.front() != 'U' && first->event == f->event &&
                    !side(first).empty() && side(first) == side(f) && contains(first->evidence, region) && contains(f->evidence, region);
                if (!first->injuryEntity.empty() && !f->injuryEntity.empty() &&
                    first->injuryEntity != f->injuryEntity && !sameRegion)
                    return false;
                // Event membership alone cannot connect two injury findings.
                if (first != f && !sameEntity && !sameRegion && !sameFractureCount &&
                    !eventFact(first) && !eventFact(f))
                    return false;
                if (linkedInjury && first != f && !sameEntity && !eventFact(first) && !eventFact(f) &&
                    !hasAny(first->evidence, {"致", "所致", "遗留", "后遗", "继发"}))
                    return false;
                return (!first->event.empty() && first->event == f->event) ||
                       (first->event == f->event && first->source == f->source && first->evidence == f->evidence) ||
                       (sharedFact && first == f);
            });
            return match != c.proof.end();
        });
        if (common)
            return true;
    }
    return false;
}

std::vector<ProofPath> proofPaths(const Check& check) {
    if (!check.paths.empty())
        return check.paths;
    if (check.met != true)
        return {{check.proof, check.leaves}};
    std::vector<ProofPath> paths;
    for (const auto* fact : check.proof)
        paths.push_back({{fact}, check.leaves});
    return paths;
}

Check combineChecks(const Json& node, const std::vector<Check>& children, const std::string& relationText) {
    const bool all = node.at("op") == "all";
    auto decisive = std::find_if(children.begin(), children.end(), [&](const Check& c) { return c.met == !all; });
    if (decisive != children.end() && all)
        return *decisive;
    Check result;
    const bool complete = std::all_of(children.begin(), children.end(), [&](const Check& c) { return c.met == all; });
    if (!all) {
        for (const auto& child : children)
            if (child.met == true) {
                auto paths = proofPaths(child);
                result.paths.insert(result.paths.end(), paths.begin(), paths.end());
                if (result.paths.size() >= 256) {
                    result.paths.resize(256);
                    break;
                }
            }
        if (!result.paths.empty()) {
            result.met = true;
            result.proof = result.paths.front().facts;
            result.leaves = result.paths.front().leaves;
            return result;
        }
    }
    if (!complete) {
        for (const auto& child : children)
            result.proof.insert(result.proof.end(), child.proof.begin(), child.proof.end());
        return result;
    }
    if (!all) {
        result.met = false;
        for (const auto& child : children)
            result.proof.insert(result.proof.end(), child.proof.begin(), child.proof.end());
        return result;
    }
    std::vector<ProofPath> paths(1);
    for (const auto& child : children) {
        std::vector<ProofPath> next;
        std::set<std::pair<std::vector<std::string>, std::vector<size_t>>> seen;
        const auto alternatives = proofPaths(child);
        for (const auto& prefix : paths) {
            for (const auto& alternative : alternatives) {
                if (alternative.facts.empty())
                    continue;
                ProofPath path = prefix;
                bool ambiguousReuse = false;
                for (const auto* fact : alternative.facts)
                    if (std::find(path.facts.begin(), path.facts.end(), fact) == path.facts.end())
                        path.facts.push_back(fact);
                    else if (fact->injuryEntity.empty() && !node.value("allowSharedFact", false) &&
                             hasAny(fact->evidence, {"另有", "另见", "另一", "分别"}))
                        ambiguousReuse = true;
                if (ambiguousReuse)
                    continue;
                path.leaves.insert(path.leaves.end(), alternative.leaves.begin(), alternative.leaves.end());
                std::vector<Check> facts;
                for (const auto* fact : path.facts)
                    facts.push_back(Check{true, {fact}});
                if (facts.size() > 1 && !sameOrigin(facts, node.value("allowSharedFact", false),
                                                    requiresInjuryLink(node), relationText))
                    continue;
                std::vector<std::string> ids;
                for (const auto* fact : path.facts)
                    ids.push_back(fact->id);
                std::sort(ids.begin(), ids.end());
                if (!seen.emplace(std::move(ids), path.leaves).second)
                    continue;
                next.push_back(std::move(path));
                // Bound combinatorial growth. Discarded paths can cause a
                // review, but can never create an unsupported proof.
                if (next.size() >= 256)
                    break;
            }
            if (next.size() >= 256)
                break;
        }
        paths = std::move(next);
        if (paths.empty())
            return {};
    }
    if (!paths.empty()) {
        result.met = true;
        result.proof = paths.front().facts;
        result.leaves = paths.front().leaves;
        result.paths = std::move(paths);
    }
    return result;
}

Check tree(const Json& node, const Context& ctx, const std::string& relationText = {}) {
    auto op = node.at("op").get<std::string>();
    if (op == "condition")
        return leaf(node, ctx);
    if (op == "not") {
        if (node.contains("confirmedBy")) {
            auto confirmed = leaf({{"factMatch", node["confirmedBy"]}}, ctx);
            if (confirmed.met == true)
                return confirmed;
        }
        auto result = tree(node.at("children").at(0), ctx);
        if (result.met) {
            result.met = !*result.met;
            result.paths.clear();
            if (*result.met)
                result.paths.push_back({result.proof, {}});
        }
        return result;
    }
    std::vector<Check> children;
    for (const auto& child : node.at("children"))
        children.push_back(tree(child, ctx));
    return combineChecks(node, children, relationText.empty() ? node.value("sourceText", std::string{}) : relationText);
}

Json condition(const Json& node, const Check& check) {
    Strings ids, quotes;
    for (auto* f : check.proof) {
        appendUnique(ids, f->id);
        for (const auto& part : matches(f->evidence, "[^；]+"))
            appendUnique(quotes, trimInput(part.group[0]));
    }
    return {{"condition", node.value("conditionText", node.value("sourceText", "条款条件"))},
            {"met", check.met ? Json(*check.met) : Json(nullptr)},
            {"evidence", firstChars(join(quotes, "；"), 1000)},
            {"factIds", ids}};
}

std::optional<int> verifiedAge(const Evidence& evidence, const std::string& event, const std::string& field,
                               const std::string& when) {
    const Fact* anchor = nullptr;
    for (const auto& f : evidence.facts) {
        if (f.field != field || f.source != "description" || f.event != event)
            continue;
        if (!f.eligible || !f.value.is_number() || (anchor && (f.value != anchor->value)))
            return {};
        const auto m = matches(f.evidence, when + R"(时(?:年龄)?\s*(?:为|是|:)?\s*([0-9]{1,3})\s*(?:周岁|岁))", 1);
        if (m.empty() || f.value != std::stoi(m[0].group[1]) || f.value.get<double>() > 130)
            return {};
        anchor = &f;
    }
    return anchor ? std::optional<int>(anchor->value.get<int>()) : std::nullopt;
}
// Recheck the disputed facts against the same official conditions as the main decision.
bool conflictAffectsGrade(const Context& ctx, const Json& clauses, const Strings& grades) {
    auto highest = [&](const Evidence& evidence, int bound) {
        Context alternative{evidence, ctx.material, ctx.ages};
        for (const auto& clause : clauses) {
            const auto& annotation = clause.at("conditionLogic");
            if (annotation.at("annotation") != "explicit")
                continue;
            int rank =
                int(std::find(grades.begin(), grades.end(), clause.at("grade").get<std::string>()) - grades.begin());
            if (rank < bound && tree(annotation.at("logic"), alternative, clause.at("text").get<std::string>()).met == true)
                bound = rank;
        }
        return bound;
    };
    for (const auto& conflict : ctx.evidence.conflicts) {
        auto ids = conflict.at("factIds").get<std::set<std::string>>();
        if (ids.empty())
            return true;
        for (size_t previous = 0; previous != ids.size();) {
            previous = ids.size();
            for (const auto& f : ctx.evidence.facts)
                if (std::any_of(f.parents.begin(), f.parents.end(),
                                [&](const std::string& id) { return ids.count(id); }))
                    ids.insert(f.id);
        }
        Evidence independent;
        std::vector<Fact> disputed;
        for (auto f : ctx.evidence.facts) {
            if (!ids.count(f.id)) {
                independent.facts.push_back(std::move(f));
                continue;
            }
            if (f.source == "description") {
                f.certainty = "reported";
                f.eligible = true;
            }
            disputed.push_back(std::move(f));
        }
        int rank = highest(independent, int(grades.size()));
        auto count = independent.facts.size();
        independent.facts.insert(independent.facts.end(), disputed.begin(), disputed.end());
        if (highest(independent, rank) < rank)
            return true;
        independent.facts.resize(count);
        for (const auto& f : disputed) {
            independent.facts.push_back(f);
            if (highest(independent, rank) < rank)
                return true;
            independent.facts.pop_back();
        }
    }
    return false;
}
} // namespace

Json checkClauses(const Catalog& standard, const Strings& ids, const Material& material, const Evidence& evidence) {
    std::map<std::string, EventAges> ages;
    for (const auto& f : evidence.facts) {
        if (!f.event.empty() && f.event.front() != 'U' &&
            (f.field == "age_at_injury_years" || f.field == "age_at_assessment_years") && !ages.count(f.event))
            ages[f.event] = {
                verifiedAge(evidence, f.event, "age_at_injury_years", "(?:受伤|事故|损伤)"),
                verifiedAge(evidence, f.event, "age_at_assessment_years", "(?:评残|伤残评定|残疾评定|鉴定|评估)")};
    }
    Context ctx{evidence, material, ages};
    std::set<std::string> requested(ids.begin(), ids.end());
    Json result = Json::object();
    for (const auto& clause : standard.document.at("clauses")) {
        auto id = clause.at("id").get<std::string>();
        if (!requested.count(id) || clause.at("conditionLogic").at("annotation") != "explicit")
            continue;
        auto met = tree(clause.at("conditionLogic").at("logic"), ctx, clause.at("text").get<std::string>()).met;
        result[id] = met ? Json(*met) : Json(nullptr);
    }
    return result;
}

namespace {
std::map<std::string, EventAges> eventAges(const Evidence& evidence) {
    std::map<std::string, EventAges> ages;
    for (const auto& f : evidence.facts)
        if (!f.event.empty() && f.event.front() != 'U' &&
            (f.field == "age_at_injury_years" || f.field == "age_at_assessment_years") && !ages.count(f.event))
            ages[f.event] = {verifiedAge(evidence, f.event, "age_at_injury_years", "(?:受伤|事故|损伤)"),
                             verifiedAge(evidence, f.event, "age_at_assessment_years", "(?:评残|伤残评定|残疾评定|鉴定|评估)")};
    return ages;
}

bool lockedCondition(const Json& node) {
    const auto text = node.value("conditionText", node.value("sourceText", std::string{}));
    return node.contains("predicate") || node.value("op", "") == "not" || node.contains("ageAdjustment") ||
           hasAny(text, {"不含", "除外", "排除"});
}

Json modelLogic(const Json& node, const Context& ctx, size_t& index) {
    const auto op = node.at("op").get<std::string>();
    if (op == "all" || op == "any") {
        Json children = Json::array();
        for (const auto& child : node.at("children"))
            children.push_back(modelLogic(child, ctx, index));
        return {{"op", op}, {"children", children}};
    }
    auto result = tree(node, ctx);
    Strings proof;
    for (const auto* f : result.proof)
        if (f->eligible)
            appendUnique(proof, f->id);
    return {{"op", "condition"}, {"index", index++},
            {"text", node.value("conditionText", node.value("sourceText", std::string{}))},
            {"state", result.met ? Json(*result.met ? "satisfied" : "contradicted") : Json("unknown")},
            {"locked", lockedCondition(node)}, {"factIds", proof}};
}

Json evidenceLogic(const Json& node, const Context& ctx, size_t& index, const std::string& clauseId) {
    const auto op = node.at("op").get<std::string>();
    if (op == "all" || op == "any") {
        Json children = Json::array();
        for (const auto& child : node.at("children"))
            children.push_back(evidenceLogic(child, ctx, index, clauseId));
        return {{"op", op}, {"children", children}};
    }
    auto logic = modelLogic(node, ctx, index);
    logic["conditionId"] = clauseId + ":" + std::to_string(index - 1);
    auto checked = tree(node, ctx);
    if (checked.met)
        logic["locked"] = true;
    if (!checked.met) {
        if (node.contains("predicate"))
            logic["measurementPending"] = true;
        bool related = false;
        if (node.contains("factMatch"))
            for (const auto& fact : ctx.evidence.facts)
                related |= fact.eligible && hasField(node.at("factMatch"), fact);
        const bool materialPresent = std::any_of(ctx.material.passages.begin(), ctx.material.passages.end(),
            [&](const Passage& p) { return ctx.material.inScope(p) && !p.text.empty(); });
        logic["state"] = !materialPresent ? "material_missing" : related ? "semantic_pending" : "not_extracted";
    }
    return logic;
}

bool semanticSite(const std::string& condition, const std::string& quote) {
    // Explicit clinical severity must agree. When the quote has no named
    // severity, medical equivalence remains the model's responsibility.
    if (!severityCompatible(condition, quote, false))
        return false;
    if (contains(condition, "一侧") && !hasAny(quote, {"左", "右", "一侧", "单侧", "双侧", "两侧"}))
        return false;
    if (hasAny(condition, {"四肢长骨", "肢体长骨"}) &&
        !hasAny(quote, {"四肢长骨", "肢体长骨", "肱骨", "桡骨", "尺骨", "股骨", "胫骨", "腓骨"}))
        return false;
    if (hasAny(condition, {"双侧", "双眼", "双耳", "双下肢", "双上肢"}) &&
        !hasAny(quote, {"双", "两侧", "两眼", "两耳", "两下肢", "两上肢"}))
        return false;
    static const std::vector<Strings> sites = {
        {"脑", "颅内"},
        {"椎骨", "脊椎", "脊柱", "椎体", "椎弓", "横突", "棘突", "颈椎", "胸椎", "腰椎", "骶椎", "尾椎"},
        {"肩关节", "肩关节腔"}, {"肘关节", "肘关节腔"}, {"腕关节", "腕关节腔"},
        {"髋关节", "髋关节腔"}, {"膝关节", "膝关节腔"}, {"踝关节", "踝关节腔"},
        {"指骨", "手指骨"},
        {"拇指", "第1指", "第一指"}, {"食指", "第2指", "第二指"}, {"中指", "第3指", "第三指"},
        {"环指", "第4指", "第四指"}, {"小指", "第5指", "第五指"},
        {"趾骨", "足趾骨"}, {"掌骨", "手掌骨"}, {"跖骨", "足跖骨"},
        {"脾脏", "脾"}, {"胰腺", "胰"}, {"胆囊"}, {"胃壁", "胃"}, {"小肠"}, {"结肠"},
        {"眼球", "眼部", "眼挫", "眼钝挫"}, {"眼眶", "眶壁", "眶内壁", "眶底"},
        {"眼睑", "上睑", "下睑"}, {"鼓膜", "耳膜"}, {"耳廓", "耳郭"},
        {"颅骨", "颞骨", "额骨", "顶骨", "枕骨", "颅底"}, {"鼻骨", "鼻部"},
        {"上颌骨", "上颌"}, {"下颌骨", "下颌"}, {"肋骨"}, {"锁骨"}, {"肩胛骨"},
        {"胸腔"}, {"腹腔"}, {"盆腔"},
        {"肱骨"}, {"桡骨"}, {"尺骨"}, {"股骨"}, {"胫骨"}, {"腓骨"},
        {"颈椎"}, {"胸椎"}, {"腰椎"}, {"肝脏", "肝"}, {"脾脏", "脾"}, {"肾脏", "肾"}};
    for (const auto& group : sites) {
        auto has = [&](const std::string& text) {
            return std::any_of(group.begin(), group.end(), [&](const auto& term) { return contains(text, term); });
        };
        if (has(condition) && !has(quote))
            return false;
    }
    for (const auto& ordinal : matches(condition, R"(第\s*([0-9一二两三四五六七八九十]+)\s*(指|趾|肋|椎|掌骨|跖骨))")) {
        bool found = false;
        for (const auto& actual : matches(quote, R"(第\s*([0-9一二两三四五六七八九十]+)\s*(指|趾|肋|椎|掌骨|跖骨))"))
            found |= quantityValue(ordinal.group[1]) == quantityValue(actual.group[1]) && ordinal.group[2] == actual.group[2];
        if (ordinal.group[2] == "指") {
            const Strings fingers = {"拇指", "食指", "中指", "环指", "小指"};
            const auto n = quantityValue(ordinal.group[1]);
            if (n >= 1 && n <= fingers.size() && contains(quote, fingers[size_t(n) - 1]))
                found = true;
        }
        if (!found)
            return false;
    }
    if ((contains(condition, "左") && contains(quote, "右") && !contains(quote, "左")) ||
        (contains(condition, "右") && contains(quote, "左") && !contains(quote, "右")))
        return false;
    if ((contains(condition, "左") && !contains(condition, "右") &&
         (!contains(quote, "左") || contains(quote, "右"))) ||
        (contains(condition, "右") && !contains(condition, "左") &&
         (!contains(quote, "右") || contains(quote, "左"))))
        return false;
    // A quotation about a different injury type cannot establish this leaf.
    // These checks cover explicit terms only; other medical semantics remain
    // the model's responsibility.
    static const std::vector<Strings> injuryTypes = {
        {"骨折", "骨裂", "骨皮质连续性中断"}, {"脱位", "脱臼"}, {"穿孔", "穿破"}, {"挫伤"}, {"擦伤", "擦创"},
        {"刺伤", "刺创"}, {"砍伤", "砍创"}, {"断裂"}, {"异物", "碎片", "弹片"}};
    bool mentionsType = false, matchingType = false;
    for (const auto& group : injuryTypes) {
        auto mentions = [&](const std::string& text) {
            return std::any_of(group.begin(), group.end(), [&](const auto& term) { return contains(text, term); });
        };
        if (mentions(condition)) {
            mentionsType = true;
            matchingType |= mentions(quote);
        }
    }
    if (mentionsType && !matchingType)
        return false;
    return true;
}

bool semanticRelationSupported(const Json& node, const Json& check, const std::string& quote,
                               const std::string& clinicalContext) {
    const auto relation = check.value("relation", std::string{});
    if (check.value("rationale", std::string{}).empty())
        return false;
    if (requiresInjuryLink(node) || relation == "causal") {
        // A causal word elsewhere in the passage cannot establish the
        // relationship of the quoted finding to the injury.
        if (!localCausalSupport(quote, clinicalContext, requiresInjuryLink(node)))
            return false;
        if (relation == "causal")
            return true;
    }
    if (relation == "synonym" || relation == "subtype")
        return true; // Medical equivalence is the model's explicit judgment.
    if (relation != "direct")
        return false;
    const auto text = node.value("sourceText", std::string{});
    if (!text.empty() && contains(quote, normalize(text)))
        return true;
    if (node.contains("factMatch"))
        for (const char* key : {"values", "valueIncludes", "evidenceAliases"})
            if (anyPhrase(node.at("factMatch"), key, quote))
                return true;
    return false;
}

// A model can locate an omitted measurement. Only an exact, single reading
// with the predicate's own site/indicator groups and unit may be calculated.
std::optional<double> quotedMeasurement(const Json& node, const std::string& quote, const Passage& passage,
                                        const std::vector<Fact>& facts) {
    if (!node.contains("predicate"))
        return {};
    const auto& predicate = node.at("predicate");
    if (predicate.at("field") == "fracture_site_count" && predicate.at("unit") == "处") {
        if (!contains(quote, "骨折") || hasAny(quote, {"约", "左右", "可能", "疑似", "未见", "不超过", "不足", "以上", "以下", "。", "；", ";"}))
            return {};
        const auto counts = matches(quote, R"((?:共计|合计|累计|总计|共)\s*([0-9一二两三四五六七八九十]+)\s*处)");
        if (counts.size() != 1 || passage.text.find(quote) == std::string::npos)
            return {};
        return quantityValue(counts.front().group[1]);
    }
    if (!predicate.contains("evidenceGroups")) {
        // Without explicit indicator groups, require the clause's own
        // measurement descriptor in the quotation before assigning its field.
        const auto anchors = matches(node.value("sourceText", std::string{}),
            R"(^([^,，。;；0-9]{2,24}?)(?:面积|长度|直径|深度|宽度)\s*[0-9])", 1);
        if (anchors.empty() || !contains(quote, normalize(anchors.front().group[1])))
            return {};
    }
    if (predicate.value("sides", "") == "both" ||
        hasAny(quote, {"约", "余", "左右", "以上", "以下", "不足", "超过", "至", "~", "～", "±", "-", "×",
                       "。", "；", ";", "另见", "另有", "分别"}) ||
        (contains(quote, "左") && contains(quote, "右")))
        return {};
    auto readings = matches(quote, R"((?<![0-9.])([0-9]{1,6}(?:\.[0-9]{1,4})?)\s*(平方厘米|平方毫米|cm2|mm2|厘米|毫米|cm|mm|%|％|°)(?![A-Za-z0-9]))");
    const auto pos = passage.text.find(quote);
    if (readings.size() != 1 || pos == std::string::npos)
        return {};
    const auto surrounding = slice16(passage.text, std::max(0, length16(passage.text.substr(0, pos)) - 4),
                                     std::min(length16(passage.text), length16(passage.text.substr(0, pos + quote.size())) + 4));
    if (hasAny(surrounding, {"约", "左右", "以上", "以下", "不足", "超过", "至", "~", "～", "±", "×"}))
        return {};
    double value = std::stod(readings[0].group[1]);
    auto unit = readings[0].group[2];
    if (unit == "毫米" || unit == "mm") { value /= 10; unit = "cm"; }
    if (unit == "厘米") unit = "cm";
    if (unit == "平方毫米" || unit == "mm2") { value /= 100; unit = "cm2"; }
    if (unit == "平方厘米") unit = "cm2";
    if (unit == "％") unit = "%";
    const auto field = predicate.at("field").get<std::string>();
    if (node.value("ageAdjustment", "") == "injury_standard_6_18" && contains(field, "wound_length")) {
        const auto start = length16(passage.text.substr(0, pos));
        const auto end = start + length16(quote);
        if (surgicalWound(slice16(passage.text, std::max(0, start - 20), std::min(length16(passage.text), end + 20))))
            return {};
    }
    if ((contains(field, "length") && !hasAny(quote, {"长", "长度"})) ||
        (contains(field, "width") && !contains(quote, "宽")) ||
        (contains(field, "angulation") && !contains(quote, "成角")) ||
        (field.rfind("aggregate_", 0) == 0 && !hasAny(quote, {"累计", "合计", "总长", "共长", "总面积"})))
        return {};
    Fact measurement{};
    measurement.field = field;
    measurement.evidence = quote;
    measurement.number = value;
    measurement.unit = unit;
    if (!fitsMeasurement(predicate, measurement, facts))
        return {};
    return value;
}

bool possibleLogic(const Json& node, const Context& ctx, const std::vector<Match>& passages) {
    const auto op = node.value("op", "");
    if (op == "all" || op == "any") {
        auto possible = [&](const Json& child) { return possibleLogic(child, ctx, passages); };
        return op == "all" ? std::all_of(node.at("children").begin(), node.at("children").end(), possible)
                           : std::any_of(node.at("children").begin(), node.at("children").end(), possible);
    }
    auto checked = tree(node, ctx);
    if (checked.met == true)
        return true;
    if (checked.met == false)
        return false;
    const auto text = node.value("sourceText", std::string{});
    return !lockedCondition(node) && std::any_of(passages.begin(), passages.end(), [&](const Match& part) {
        return semanticSite(text, part.group[0]);
    });
}
} // namespace

Json modelCandidates(const Catalog& standard, const Material& material, const Evidence& evidence,
                     const std::string& text, Strings& ids) {
    Json proven = Json::array(), possible = Json::array();
    Strings provenIds, possibleIds;
    if (!material.reviewReason.empty() || !evidence.reviewReasons.empty())
        return proven;
    const auto ages = eventAges(evidence);
    Context ctx{evidence, material, ages};
    const auto& clauses = standard.document.at("clauses");
    const auto passages = matches(text, "[^。；;\\n,，]+");
    for (auto i : standard.search(text, 40, evidence.facts)) {
        const auto& clause = clauses[i];
        const auto& annotation = clause.at("conditionLogic");
        if (annotation.at("annotation") != "explicit")
            continue;
        const auto state = tree(annotation.at("logic"), ctx, clause.at("text").get<std::string>()).met;
        if (state == false ||
            !possibleLogic(annotation.at("logic"), ctx, passages))
            continue;
        size_t index = 0;
        auto logic = modelLogic(annotation.at("logic"), ctx, index);
        if (index > 32)
            continue;
        auto& group = state == true ? proven : possible;
        auto& groupIds = state == true ? provenIds : possibleIds;
        groupIds.push_back(clause.at("id").get<std::string>());
        group.push_back({{"clauseId", clause.at("id")}, {"grade", clause.at("grade")},
                         {"text", clause.at("text")}, {"logic", logic}});
    }
    // First ask the model to assess every fully supported clause. When none is
    // supported, ask it to resolve the feasible semantic conditions.
    ids = proven.empty() ? std::move(possibleIds) : std::move(provenIds);
    return proven.empty() ? possible : proven;
}

Json evidenceCandidates(const Catalog& standard, const Material& material, const Evidence& evidence, Strings& ids,
                        Json* stages, Json* deferred) {
    ids.clear();
    Json result = Json::array();
    std::map<size_t, double> scores;
    using QueryKey = std::tuple<std::string, size_t, Strings>;
    std::map<QueryKey, std::pair<double, std::vector<size_t>>> queries;
    auto addQuery = [&](const std::string& text, size_t limit, double weight,
                        const std::vector<Fact>& facts = std::vector<Fact>{}) {
        if (text.empty())
            return;
        Strings signature;
        for (const auto& fact : facts)
            signature.push_back(fact.id.empty() ? fact.field + ":" + fact.evidence + ":" + fact.value.dump() : fact.id);
        const QueryKey key{text, limit, signature};
        auto [entry, inserted] = queries.try_emplace(key);
        if (inserted)
            entry->second.second = standard.searchEvidence(text, limit, facts);
        const double increment = weight - entry->second.first;
        if (increment <= 0)
            return;
        entry->second.first = weight;
        const auto& hits = entry->second.second;
        for (size_t rank = 0; rank < hits.size(); ++rank)
            scores[hits[rank]] += increment / (1.0 + rank);
    };
    std::string whole;
    std::set<std::string> uniquePassages;
    for (const auto& passage : material.passages) {
        if (!material.inScope(passage))
            continue;
        // Repeated copies of the same report do not add retrieval votes.
        if (uniquePassages.insert(passage.text).second) {
            whole += passage.text + "\n";
            addQuery(passage.text, 8, 1.0);
        }
    }
    addQuery(whole, 60, 3.0);
    std::string facts;
    std::map<std::string, std::vector<Fact>> injuries;
    std::set<std::tuple<std::string, std::string, std::string, std::string, std::string, std::string>> indexedFacts;
    for (const auto& fact : evidence.facts)
        if (fact.eligible) {
            // Repeated reports of the same finding must not outweigh a distinct
            // injury. Unresolved events retain their source and quotation.
            const auto event = fact.event.empty() || fact.event.front() == 'U'
                ? fact.source + ":" + fact.evidence : fact.event;
            const auto entity = fact.injuryEntity.empty() ? fact.evidence : fact.injuryEntity;
            const auto value = fact.value.dump() + ":" + fact.unit + ":" + fact.attributes.dump() + ":" + fact.concepts.dump();
            const auto key = std::make_tuple(event, entity, fact.side, fact.field, value, fact.certainty);
            if (!indexedFacts.insert(key).second)
                continue;
            if (!fact.injuryEntity.empty())
                injuries[fact.injuryEntity].push_back(fact);
            facts += fact.evidence + "\n";
            std::string dimensionQuery = fact.value.is_string() ? fact.value.get<std::string>() : fact.evidence;
            auto dimensions = fact.dimensions();
            dimensions.erase("provenance");
            dimensionQuery += " " + dimensions.dump();
            addQuery(dimensionQuery, 20, 2.5, {fact});
            for (const auto& linkConcept : fact.concepts)
                if (linkConcept.contains("related") && linkConcept["related"].is_string())
                    addQuery(linkConcept["related"].get<std::string>(), 12,
                             linkConcept.value("relation", "") == "synonym" ? 1.5 : 0.7, {fact});
        } else if (fact.certainty == "excluded" || fact.certainty == "uncertain" || fact.certainty == "conflicted") {
            // Negative and uncertain observations can retrieve relevant clauses.
            // They remain ineligible as proof of a positive condition.
            addQuery(fact.evidence, 12, 0.7, {fact});
        }
    for (const auto& [entity, observations] : injuries) {
        if (observations.size() < 2)
            continue;
        std::string query;
        for (const auto& fact : observations) {
            auto dimensions = fact.dimensions();
            dimensions.erase("provenance");
            query += fact.evidence + " " + dimensions.dump() + "\n";
        }
        // Search the observations of one injury together without combining
        // findings from different entities into a medical assertion.
        addQuery(query, 20, 4.0, observations);
    }
    addQuery(facts, 40, 2.0);
    std::vector<std::pair<size_t, double>> ranked(scores.begin(), scores.end());
    std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
        return a.second > b.second;
    });
    const auto ages = eventAges(evidence);
    Context ctx{evidence, material, ages};
    const auto& clauses = standard.document.at("clauses");
    std::set<size_t> measurementCandidates;
    for (const auto& [anchor, indices] : standard.measurementAnchors)
        if (contains(whole, anchor))
            measurementCandidates.insert(indices.begin(), indices.end());
    std::set<std::string> relevantCategories;
    for (const auto& entry : ranked) {
        relevantCategories.insert(clauses[entry.first].at("category").get<std::string>());
        if (relevantCategories.size() == 4)
            break;
    }
    // A frequently mentioned injury must not suppress another injury's category.
    // Reserve a small number of structured matches for each established entity.
    for (const auto& [entity, observations] : injuries) {
        (void)entity;
        std::set<std::string> entityCategories;
        for (auto hit : standard.searchEvidence("", 8, observations)) {
            entityCategories.insert(clauses[hit].at("category").get<std::string>());
            if (entityCategories.size() == 2)
                break;
        }
        relevantCategories.insert(entityCategories.begin(), entityCategories.end());
    }
    std::function<bool(const Json&)> hasVerifiedCondition = [&](const Json& node) {
        if (node.contains("children"))
            return std::any_of(node.at("children").begin(), node.at("children").end(), hasVerifiedCondition);
        return node.value("state", "") == "satisfied" && node.contains("factIds") && !node.at("factIds").empty();
    };
    Json rawIds = Json::array(), retainedIds = Json::array(), filtered = Json::array();
    for (const auto& entry : ranked) {
        const auto& clause = clauses[entry.first];
        const auto id = clause.at("id").get<std::string>();
        rawIds.push_back(id);
        const auto& annotation = clause.at("conditionLogic");
        const bool opaque = annotation.at("annotation") != "explicit";
        if (!opaque) {
            const auto check = tree(annotation.at("logic"), ctx, clause.at("text").get<std::string>());
            if (check.met == false && !check.proof.empty()) {
                filtered.push_back({{"clauseId", id}, {"reason", "explicit_contradiction"}});
                continue;
            }
        }
        size_t index = 0;
        Json logic;
        if (opaque) {
            logic = {{"op", "condition"}, {"conditionId", id + ":0"}, {"index", 0},
                     {"text", clause.at("text")}, {"state", "semantic_pending"}, {"locked", true},
                     {"factIds", Json::array()}};
        } else {
            logic = evidenceLogic(annotation.at("logic"), ctx, index, id);
        }
        if (index > 32) {
            // Keep the official clause available for manual review.
            logic = {{"op", "condition"}, {"conditionId", id + ":0"}, {"index", 0},
                     {"text", clause.at("text")}, {"state", "semantic_pending"}, {"locked", true},
                     {"factIds", Json::array()}};
        }
        Json candidate = {{"clauseId", id}, {"grade", clause.at("grade")},
                          {"category", clause.at("category")}, {"text", clause.at("text")},
                          {"reviewOnly", opaque || index > 32}, {"logic", logic}};
        if (!relevantCategories.count(clause.at("category").get<std::string>()) && !hasVerifiedCondition(logic) &&
            !measurementCandidates.count(entry.first)) {
            if (deferred)
                deferred->push_back(std::move(candidate));
            continue;
        }
        ids.push_back(id);
        retainedIds.push_back(id);
        result.push_back(std::move(candidate));
    }
    if (stages) {
        (*stages)["candidateClauseIds"] = std::move(rawIds);
        (*stages)["retainedClauseIds"] = std::move(retainedIds);
        (*stages)["filteredClauses"] = std::move(filtered);
    }
    return result;
}

Json exclusionScope(const Json& candidates, const Json& checks) {
    Json scoped = Json::array();
    if (!checks.is_array() || checks.empty())
        return scoped;
    std::map<std::string, size_t> owners;
    std::set<size_t> selected;
    std::function<bool(const Json&)> proven = [&](const Json& node) {
        if (node.contains("children")) {
            const auto& children = node.at("children");
            auto test = [&](const Json& child) { return proven(child); };
            return node.at("op") == "any" ? std::any_of(children.begin(), children.end(), test)
                                          : !children.empty() && std::all_of(children.begin(), children.end(), test);
        }
        return node.value("locked", false) && node.value("state", "") == "satisfied" &&
               node.contains("factIds") && !node.at("factIds").empty();
    };
    for (size_t i = 0; i < candidates.size(); ++i) {
        const auto& logic = candidates[i].at("logic");
        if (proven(logic))
            return scoped;
        // A partially supported alternative remains relevant even if the model
        // omitted it from its proposed exclusions.
        std::function<bool(const Json&)> supported = [&](const Json& node) {
            if (node.contains("children"))
                return std::any_of(node.at("children").begin(), node.at("children").end(), supported);
            return node.value("locked", false) && node.value("state", "") == "satisfied" &&
                   node.contains("factIds") && !node.at("factIds").empty();
        };
        if (supported(logic))
            selected.insert(i);
        std::function<void(const Json&)> index = [&](const Json& node) {
            if (node.contains("children"))
                for (const auto& child : node.at("children"))
                    index(child);
            else if (node.contains("conditionId"))
                owners.emplace(node.at("conditionId").get<std::string>(), i);
        };
        index(logic);
    }
    for (const auto& check : checks) {
        if (!check.contains("conditionId") || !check.at("conditionId").is_string())
            return Json::array();
        const auto owner = owners.find(check.at("conditionId").get<std::string>());
        if (owner == owners.end())
            return Json::array();
        selected.insert(owner->second);
    }
    for (auto i : selected)
        scoped.push_back(candidates[i]);
    return scoped;
}

bool confirmExclusions(const Material& material, const Json& candidates, const Json& checks, const Evidence* evidence) {
    if (candidates.empty() || !checks.is_array())
        return false;
    std::map<std::string, Json> verdicts;
    for (const auto& check : checks) {
        if (!check.is_object() || !check.contains("conditionId") || !check["conditionId"].is_string() ||
            !verdicts.emplace(check["conditionId"].get<std::string>(), check).second)
            return false;
    }
    std::vector<const Fact*> negativeFacts;
    auto recordFacts = [&](const Json& ids) {
        if (evidence)
            for (const auto& id : ids)
                for (const auto& fact : evidence->facts)
                    if (fact.id == id)
                        negativeFacts.push_back(&fact);
    };
    std::function<bool(const Json&)> excluded = [&](const Json& node) {
        const auto op = node.at("op").get<std::string>();
        if (op == "all" || op == "any") {
            const auto& children = node.at("children");
            const auto start = negativeFacts.size();
            if (op == "all") {
                for (const auto& child : children) {
                    if (excluded(child)) return true;
                    negativeFacts.resize(start);
                }
                return false;
            }
            for (const auto& child : children)
                if (!excluded(child)) {
                    negativeFacts.resize(start);
                    return false;
                }
            return !children.empty();
        }
        if (node.value("locked", false) && node.value("state", "") == "contradicted" &&
            node.contains("factIds") && node.at("factIds").is_array() && !node.at("factIds").empty()) {
            recordFacts(node.at("factIds"));
            return true;
        }
        if (!node.contains("conditionId") || !node.at("conditionId").is_string())
            return false;
        auto found = verdicts.find(node.at("conditionId").get<std::string>());
        if (found == verdicts.end())
            return false;
        const auto& check = found->second;
        if (check.value("status", "") != "contradicted" || check.value("relation", "") != "contradiction" ||
            check.value("rationale", std::string{}).empty())
            return false;
        if (node.value("locked", false) && node.value("state", "") != "contradicted")
            return false;
        const auto quote = normalize(check.value("quote", std::string{}));
        const auto conditionText = node.value("text", std::string{});
        const auto negatives = matches(quote, R"((?:未见|未发现|未提示|未查见|未检出|否认|排除|不存在|没有|无明显|无)[^,。！？;、\n]{1,80})");
        if (std::none_of(negatives.begin(), negatives.end(), [&](const Match& part) {
                return semanticSite(conditionText, part.group[0]);
            }))
            return false;
        const auto passage = check.value("passageId", std::string{});
        const bool grounded = !quote.empty() && std::any_of(material.passages.begin(), material.passages.end(), [&](const Passage& p) {
            if (p.id() != passage || !material.inScope(p))
                return false;
            const auto at = p.text.find(quote);
            if (at == std::string::npos)
                return false;
            const auto start = length16(p.text.substr(0, at));
            const auto context = quotedClause(p.text, {{quote}, start, start + length16(quote)}).group[0];
            // A cropped quote such as 排除骨折 inside 不能排除骨折 is
            // uncertainty, even though the shorter quote exists verbatim.
            return !hasAny(context, {"不能排除", "不排除", "未排除", "无法排除", "难以排除", "不除外", "不能除外",
                                     "待排", "待查", "疑似", "可疑", "可能", "考虑", "未证实", "未记载", "未提及",
                                     "假设", "如果", "既往", "术前"});
        });
        if (grounded && evidence)
            for (const auto& fact : evidence->facts)
                if (fact.certainty == "excluded" && !fact.evidence.empty() &&
                    (contains(fact.evidence, quote) || contains(quote, fact.evidence)) &&
                    std::any_of(fact.refs.begin(), fact.refs.end(), [&](const Json& ref) {
                        return ref.value("passageId", std::string{}) == passage;
                    }))
                    negativeFacts.push_back(&fact);
        return grounded;
    };
    for (const auto& candidate : candidates) {
        negativeFacts.clear();
        if (candidate.value("reviewOnly", false) || !excluded(candidate.at("logic")))
            return false;
        if (!evidence)
            continue;
        std::vector<const Fact*> positiveFacts;
        std::function<void(const Json&)> positives = [&](const Json& node) {
            if (node.contains("children")) {
                for (const auto& child : node.at("children")) positives(child);
            } else if (node.value("state", "") == "satisfied" && node.contains("factIds")) {
                for (const auto& id : node.at("factIds"))
                    for (const auto& fact : evidence->facts)
                        if (fact.id == id && fact.eligible) positiveFacts.push_back(&fact);
            }
        };
        positives(candidate.at("logic"));
        for (const auto* positive : positiveFacts) {
            const bool linked = std::any_of(negativeFacts.begin(), negativeFacts.end(), [&](const Fact* negative) {
                return sameOrigin({Check{true, {positive}}, Check{true, {negative}}}, false, false,
                                  candidate.value("text", std::string{}));
            });
            if (!linked)
                return false;
        }
    }
    return true;
}

Decision confirmModelClause(const Catalog& standard, const Material& material, Evidence& evidence,
                            const std::string& id, const Json& checks, bool evidenceDriven) {
    Decision decision;
    Json trace = Json::array();
    if (evidenceDriven)
        decision.diagnostics["conditionValidation"] = trace;
    evidence.facts.reserve(200);
    const auto* found = standard.findClause(id);
    if (!found || found->at("conditionLogic").at("annotation") != "explicit" || !checks.is_array())
        return decision;
    std::map<size_t, Json> indexed;
    for (const auto& check : checks) {
        if (!check.is_object())
            return decision;
        size_t index = 0;
        if (evidenceDriven) {
            if (!check.contains("conditionId") || !check.at("conditionId").is_string())
                return decision;
            const auto key = check.at("conditionId").get<std::string>();
            const auto prefix = id + ":";
            if (key.rfind(prefix, 0) != 0)
                return decision;
            auto parsed = std::from_chars(key.data() + prefix.size(), key.data() + key.size(), index);
            if (parsed.ec != std::errc{} || parsed.ptr != key.data() + key.size())
                return decision;
        } else {
            if (!check.contains("index") || !check.at("index").is_number_unsigned())
                return decision;
            index = check.at("index").get<size_t>();
        }
        if (!indexed.emplace(index, check).second)
            return decision;
    }
    const auto ages = eventAges(evidence);
    Context ctx{evidence, material, ages};
    size_t index = 0;
    Json conditions = Json::array();
    const auto& root = found->at("conditionLogic").at("logic");
    std::function<Check(const Json&)> evaluateModel = [&](const Json& node) -> Check {
        auto op = node.at("op").get<std::string>();
        if (op == "all" || op == "any") {
            std::vector<Check> children;
            for (const auto& child : node.at("children"))
                children.push_back(evaluateModel(child));
            return combineChecks(node, children, &node == &root ? found->at("text").get<std::string>()
                                                                : node.value("sourceText", std::string{}));
        }
        const size_t at = index++;
        auto known = tree(node, ctx);
        Check resolved;
        if (known.met.has_value())
            resolved = known;
        auto verdict = indexed.find(at);
        std::string reason = known.met == true ? "objective_satisfied" :
                             known.met == false ? "objective_contradicted" : "semantic_unresolved";
        auto finish = [&](Check result) {
            result.paths.clear();
            result.leaves.clear();
            if (result.met == true) {
                result.leaves.push_back(at);
                if (op == "not")
                    result.paths.push_back({result.proof, {at}});
            }
            auto detail = condition(node, result);
            if (evidenceDriven) {
                detail["conditionId"] = id + ":" + std::to_string(at);
                if (verdict != indexed.end())
                    for (const char* key : {"status", "quote", "passageId", "factIds", "rationale", "relation"})
                        if (verdict->second.contains(key))
                            detail["model"][key] = verdict->second.at(key);
            }
            conditions.push_back(std::move(detail));
            if (evidenceDriven)
                trace.push_back({{"conditionId", id + ":" + std::to_string(at)}, {"reason", reason}});
            return result;
        };
        if (verdict != indexed.end() && verdict->second.value("status", "") == "satisfied") {
            const auto& check = verdict->second;
            const auto quote = check.value("quote", std::string{});
            const auto passageId = check.value("passageId", std::string{});
            if (evidenceDriven) {
                if (check.value("conditionId", std::string{}) != id + ":" + std::to_string(at) ||
                    passageId.empty() || quote.empty() || check.value("rationale", std::string{}).empty() ||
                    !hasAny(check.value("relation", std::string{}), {"direct", "synonym", "subtype", "causal"}) ||
                    !check.contains("factIds") || !check.at("factIds").is_array()) {
                    reason = "incomplete_semantic_evidence";
                    return finish(resolved);
                }
                const auto passage = std::find_if(material.passages.begin(), material.passages.end(),
                    [&](const Passage& p) { return p.id() == passageId && material.inScope(p) &&
                                                   contains(p.text, normalize(quote)); });
                if (passage == material.passages.end()) {
                    reason = "quote_not_in_passage";
                    return finish(resolved);
                }
                for (const auto& factId : check.at("factIds")) {
                    if (!factId.is_string()) {
                        reason = "invalid_fact_id";
                        return finish(resolved);
                    }
                    if (!linkedFactForPassage(evidence, factId.get<std::string>(), passageId, quote)) {
                        reason = "fact_not_linked_to_passage";
                        return finish(resolved);
                    }
                }
            }
            if (known.met == true) {
                resolved = known;
            } else if (evidenceDriven && !known.met && node.contains("predicate")) {
                const auto passage = std::find_if(material.passages.begin(), material.passages.end(), [&](const Passage& p) {
                    return p.id() == passageId && p.source == "description" && material.inScope(p);
                });
                if (passage != material.passages.end()) {
                    const auto value = quotedMeasurement(node, normalize(quote), *passage, evidence.facts);
                    if (value) {
                        const auto factId = recordSemanticQuote(evidence, material, quote, passageId);
                        auto fact = std::find_if(evidence.facts.begin(), evidence.facts.end(),
                                                 [&](const Fact& f) { return f.id == factId && f.eligible; });
                        if (fact != evidence.facts.end()) {
                            const auto age = ages.find(fact->event);
                            const bool ageKnown = !node.contains("ageAdjustment") ||
                                (age != ages.end() && age->second.injury.has_value());
                            const auto target = threshold(node, age == ages.end() ? EventAges{} : age->second);
                            const auto& predicate = node.at("predicate");
                            const bool conflicting = target && std::any_of(evidence.facts.begin(), evidence.facts.end(),
                                [&](const Fact& other) {
                                    return other.eligible && other.event == fact->event &&
                                           (other.side.empty() || fact->side.empty() || other.side == fact->side) &&
                                           (other.injuryEntity.empty() || fact->injuryEntity.empty() ||
                                            other.injuryEntity == fact->injuryEntity) &&
                                           fitsMeasurement(predicate, other, evidence.facts) &&
                                           !compare(*other.number, predicate.at("operator"), *target);
                                });
                            if (ageKnown && target && !conflicting && compare(*value, predicate.at("operator"), *target)) {
                                const auto measuredId = recordVerifiedMeasurement(evidence, *passage, predicate,
                                    normalize(quote), *value, factId);
                                auto measured = std::find_if(evidence.facts.begin(), evidence.facts.end(),
                                    [&](const Fact& f) { return f.id == measuredId && f.eligible; });
                                if (measured != evidence.facts.end()) {
                                    resolved.met = true;
                                    resolved.proof.push_back(&*measured);
                                    reason = "measurement_verified";
                                } else
                                    reason = "measurement_not_verified";
                            } else
                                reason = "measurement_threshold_unconfirmed";
                        }
                    } else
                        reason = "measurement_not_verified";
                }
            } else if (!known.met && !lockedCondition(node)) {
                const auto quote = verdict->second.value("quote", std::string{});
                const auto text = node.value("conditionText", node.value("sourceText", std::string{}));
                std::string clinicalContext = quote;
                if (evidenceDriven)
                    for (const auto& p : material.passages)
                        if (p.id() == passageId && material.inScope(p)) {
                            clinicalContext = p.text;
                            break;
                        }
                const bool traumaSupported = !hasAny(text, {"外伤性", "创伤性"}) ||
                    traumaCausationSupported(quote, clinicalContext);
                const bool quantitySupported = !hasQuantifiedRequirement(text) ||
                    (!hasAny(quote, {",", "，", "。", ";", "；", "\n"}) && quantifiedSupport(text, quote));
                const bool grounded = !evidenceDriven || semanticRelationSupported(node, verdict->second, quote, clinicalContext);
                if (traumaSupported && quantitySupported && grounded && semanticSite(text, quote)) {
                    auto factId = recordSemanticQuote(evidence, material, quote, evidenceDriven ? passageId : "");
                    auto fact = std::find_if(evidence.facts.begin(), evidence.facts.end(),
                                             [&](const Fact& f) { return f.id == factId && f.eligible; });
                    if (fact != evidence.facts.end()) {
                        resolved.met = true;
                        resolved.proof.push_back(&*fact);
                        reason = "semantic_supported";
                    }
                } else
                    reason = !traumaSupported ? "trauma_causation_unconfirmed" :
                             !quantitySupported ? "quantity_unconfirmed" :
                             !grounded ? "semantic_grounding_missing" : "site_unconfirmed";
            }
        }
        return finish(resolved);
    };
    auto met = evaluateModel(root);
    if (evidenceDriven)
        decision.diagnostics["conditionValidation"] = std::move(trace);
    if ((!indexed.empty() && indexed.rbegin()->first >= index) || met.met != true)
        return decision;
    // Alternatives are evaluated for diagnostics, but only the branch used
    // by the proof belongs in the reference passed to global comparison.
    Json selectedConditions = Json::array();
    for (auto index : met.leaves) {
        if (index >= conditions.size())
            continue;
        auto detail = conditions.at(index);
        Check selected{true};
        for (const auto* fact : met.proof)
            if (std::find(detail.at("factIds").begin(), detail.at("factIds").end(), Json(fact->id)) !=
                detail.at("factIds").end())
                selected.proof.push_back(fact);
        auto grounded = condition({{"conditionText", detail.at("condition")}}, selected);
        detail["factIds"] = grounded.at("factIds");
        detail["evidence"] = grounded.at("evidence");
        selectedConditions.push_back(std::move(detail));
    }
    conditions = std::move(selectedConditions);
    if (evidenceDriven && !evidence.conflicts.empty()) {
        std::set<std::string> proofIds;
        for (const auto* fact : met.proof)
            proofIds.insert(fact->id);
        for (size_t previous = 0; previous != proofIds.size();) {
            previous = proofIds.size();
            for (const auto& fact : evidence.facts)
                if (proofIds.count(fact.id))
                    proofIds.insert(fact.parents.begin(), fact.parents.end());
        }
        for (const auto& conflict : evidence.conflicts)
            if (conflict.contains("factIds"))
                for (const auto& disputed : conflict.at("factIds"))
                    if (disputed.is_string() && proofIds.count(disputed.get<std::string>())) {
                        decision.diagnostics["conditionValidation"].push_back(
                            {{"conditionId", id}, {"reason", "conflicting_evidence"}});
                        return decision;
                    }
    }
    decision.grade = found->at("grade");
    decision.status = "preliminary";
    decision.refs.push_back({{"id", id}, {"grade", found->at("grade")}, {"text", found->at("text")},
                             {"category", found->at("category")}, {"sourceUrl", standard.document.at("standard").at("sourceUrl")},
                             {"relation", "supports"}, {"conditions", conditions},
                             {"evidence", ""}, {"reasoning", "模型逐条件核对并通过原文与明确条件校验。"}});
    return decision;
}

std::optional<bool> checkClause(const Catalog& standard, const std::string& id, const Material& material,
                                const Evidence& evidence) {
    auto checks = checkClauses(standard, {id}, material, evidence);
    if (!checks.contains(id) || checks.at(id).is_null())
        return std::nullopt;
    return checks.at(id).get<bool>();
}

Decision evaluate(const Catalog& standard, const Material& material, const Evidence& evidence, const Input& input,
                  const Json& review) {
    if (!material.selectedEvent.empty()) {
        auto outside = [&](const Fact& f) { return !f.event.empty() && f.event != material.selectedEvent; };
        if (std::any_of(evidence.facts.begin(), evidence.facts.end(), outside)) {
            Evidence scoped = evidence;
            scoped.facts.erase(std::remove_if(scoped.facts.begin(), scoped.facts.end(), outside), scoped.facts.end());
            std::set<std::string> ids;
            for (const auto& f : scoped.facts)
                ids.insert(f.id);
            auto& conflicts = scoped.conflicts;
            conflicts.erase(std::remove_if(conflicts.begin(), conflicts.end(),
                                           [&](const Json& c) {
                                               return std::any_of(
                                                   c["factIds"].begin(), c["factIds"].end(),
                                                   [&](const Json& id) { return !ids.count(id.get<std::string>()); });
                                           }),
                            conflicts.end());
            return evaluate(standard, material, scoped, input, review);
        }
    }
    Decision d;
    d.missing = evidence.missing;
    if (!evidence.reviewReasons.empty()) {
        d.warnings = evidence.reviewReasons;
        d.status = "needs_review";
        appendUnique(d.warnings, "关键事实存在矛盾或待核实内容，当前结果不用于等级判断。");
        d.missing = {evidence.conflicts.empty() ? "核实关键事实的原始资料。" : "核对冲突事实所涉及的原始资料。"};
        return d;
    }
    std::map<std::string, EventAges> ages;
    for (const auto& f : evidence.facts) {
        if (!f.event.empty() && f.event.front() != 'U' &&
            (f.field == "age_at_injury_years" || f.field == "age_at_assessment_years") && !ages.count(f.event))
            ages[f.event] = {
                verifiedAge(evidence, f.event, "age_at_injury_years", "(?:受伤|事故|损伤)"),
                verifiedAge(evidence, f.event, "age_at_assessment_years", "(?:评残|伤残评定|残疾评定|鉴定|评估)")};
    }
    Context ctx{evidence, material, ages};
    const auto& clauses = standard.document.at("clauses");
    std::string scopedText;
    std::string lastSource;
    for (const auto& p : material.passages) {
        if (!material.selectedEvent.empty() && !p.event.empty() && p.event != material.selectedEvent)
            continue;
        if (p.source != "description" && p.source != lastSource)
            scopedText += "【图片" + p.source.substr(6) + "】\n";
        scopedText += p.text + "\n";
        lastSource = p.source;
    }
    auto ranked = standard.search(scopedText, 40, evidence.facts);
    std::set<size_t> candidates(ranked.begin(), ranked.end());
    d.diagnostics["candidateClauseIds"] = Json::array();
    d.diagnostics["retainedClauseIds"] = Json::array();
    for (auto i : ranked)
        d.diagnostics["candidateClauseIds"].push_back(clauses[i]["id"]);
    const Strings grades = input.type == "injury"
                               ? Strings{"重伤一级", "重伤二级", "轻伤一级", "轻伤二级", "轻微伤"}
                               : Strings{"一级伤残", "二级伤残", "三级伤残", "四级伤残", "五级伤残",
                                         "六级伤残", "七级伤残", "八级伤残", "九级伤残", "十级伤残"};
    if (!evidence.conflicts.empty() && conflictAffectsGrade(ctx, clauses, grades)) {
        d.status = "needs_review";
        d.warnings.emplace_back("关键事实存在矛盾或待核实内容，当前结果不用于等级判断。");
        d.missing = {"核对冲突事实所涉及的原始资料。"};
        return d;
    }
    auto rank = [&](size_t i) {
        return std::find(grades.begin(), grades.end(), clauses[i]["grade"].get<std::string>());
    };
    std::optional<size_t> best;
    std::map<std::string, Check> ribResults;
    const bool ribAssessment =
        input.type == "injury" && std::any_of(evidence.facts.begin(), evidence.facts.end(), [](const Fact& f) {
            return f.eligible && f.field == "injury_type" && f.value == "rib_fracture";
        });
    std::vector<size_t> partial;
    std::vector<size_t> semantic;
    std::set<std::string> availableFields;
    // The JS review stage uses the public fact list, including negative and uncertain observations.
    for (const auto& fact : evidence.facts)
        availableFields.insert(fact.field);
    std::set<std::string> reviewed;
    if (review.is_object())
        for (const auto& item : review.at("references")) {
            auto hasQuote = [&](const Json& condition) {
                auto quote = condition.value("evidence", std::string());
                auto ids = condition.value("factIds", Strings{});
                return !quote.empty() &&
                       std::any_of(evidence.facts.begin(), evidence.facts.end(), [&](const Fact& f) {
                           return f.eligible && std::find(ids.begin(), ids.end(), f.id) != ids.end() &&
                                  contains(f.evidence, quote);
                       });
            };
            bool linked = item.contains("conditions")
                              ? std::any_of(item["conditions"].begin(), item["conditions"].end(), hasQuote)
                              : hasQuote(item);
            if (linked)
                reviewed.insert(item.at("clauseId"));
        }
    // Evaluate every official clause. Retrieval limits the prompt, never the rule engine.
    for (size_t i = 0; i < clauses.size(); ++i) {
        const auto& clause = clauses[i];
        const auto& annotation = clause.at("conditionLogic");
        const auto& root = annotation.at("logic");
        const bool explicitRule = annotation["annotation"] == "explicit";
        auto result = explicitRule ? tree(root, ctx, clause.at("text").get<std::string>()) : Check{};
        if (candidates.count(i) && result.met != false)
            d.diagnostics["retainedClauseIds"].push_back(clause.at("id"));
        bool reviewable = false;
        if (explicitRule && result.met != false && candidates.count(i) && !availableFields.empty()) {
            auto fields = logicFields(root);
            reviewable =
                std::any_of(fields.begin(), fields.end(), [&](const auto& f) { return availableFields.count(f); });
            if (review.is_null() && reviewable)
                semantic.push_back(i);
        }
        const bool ribClause = explicitRule && contains(clause["text"].get_ref<const std::string&>(), "肋骨骨折");
        if (ribClause)
            ribResults.emplace(clause["id"].get<std::string>(), result);
        if (result.met != true && result.proof.empty() && !(ribAssessment && ribClause) &&
            !(candidates.count(i) && !explicitRule))
            continue;
        Json conditions = Json::array();
        bool anyMet = false;
        if (explicitRule && root["op"] == "all") {
            for (const auto& child : root.at("children")) {
                auto evaluated = tree(child, ctx);
                anyMet |= evaluated.met == true;
                conditions.push_back(condition(child, evaluated));
            }
        } else
            conditions.push_back(condition(root, result));
        std::string id = clause.at("id");
        if (!result.met && anyMet && reviewable)
            partial.push_back(i);
        if (result.met == true && (!best || rank(i) < rank(*best)))
            best = i;
        auto relation = result.met == true ? "supports" : result.met == false ? "differential" : "incomplete";
        auto reasoning = result.met == true    ? "经来源核验的材料事实满足本地明确标注的条款逻辑条件。"
                         : result.met == false ? "引文未达到该条件。"
                         : reviewed.count(id)  ? "已复核所引事实，必要条件仍未齐全。"
                                               : "仍需核实条款的必要条件。";
        d.refs.push_back({{"id", id},
                          {"grade", clause["grade"]},
                          {"text", clause["text"]},
                          {"category", clause["category"]},
                          {"sourceUrl", standard.document["standard"]["sourceUrl"]},
                          {"conditions", conditions},
                          {"relation", relation},
                          {"reasoning", reasoning},
                          {"evidence", condition(root, result)["evidence"]}});
    }
    if (best) {
        d.grade = clauses[*best]["grade"];
        d.status = "preliminary";
    }
    for (auto i : partial) {
        if (best && rank(i) >= rank(*best))
            continue;
        d.pending.push_back(clauses[i]["id"]);
    }
    // Unknown higher clauses remain pending. They cannot invalidate independently supported conditions.
    if (input.type == "disability" && input.treatment != "stable") {
        d.grade = nullptr;
        d.status = "insufficient";
    }
    d.reviewClauses = d.pending;
    for (auto i : semantic) {
        if (d.grade.is_null() || !best || rank(i) < rank(*best))
            appendUnique(d.reviewClauses, clauses[i]["id"]);
    }
    if (!best && review.is_object() && review.value("status", "") == "not_applicable" &&
        hasAny(scopedText, {"工伤", "劳动能力鉴定", "保险合同", "保险条款"})) {
        d.grade = nullptr;
        d.status = "not_applicable";
        d.pending.clear();
        d.warnings.emplace_back("材料明确要求工伤或劳动能力鉴定，请选择对应标准。");
    }
    {
        Json retained = Json::array();
        for (auto& ref : d.refs) {
            auto ribCheck = ribResults.find(ref["id"].get<std::string>());
            bool unresolvedRib = ribAssessment && d.status == "insufficient" && ribCheck != ribResults.end();
            if (unresolvedRib) {
                bool higher = std::any_of(clauses.begin(), clauses.end(), [&](const Json& other) {
                    auto result = ribResults.find(other["id"].get<std::string>());
                    return result != ribResults.end() && !result->second.met &&
                           std::find(grades.begin(), grades.end(), other["grade"].get<std::string>()) <
                               std::find(grades.begin(), grades.end(), ref["grade"].get<std::string>());
                });
                ref["relation"] = ribCheck->second.met == true ? (higher ? "differential" : "supports") : "incomplete";
            } else if (best && ref["relation"] == "supports") {
                if (!review.is_null() && !d.pending.empty())
                    ref["relation"] = "differential";
            } else if ((review.is_null() || !best ||
                        std::find(d.pending.begin(), d.pending.end(), ref["id"]) == d.pending.end()) &&
                       !reviewed.count(ref["id"].get<std::string>())) {
                continue;
            }
            const bool rib = ribAssessment && contains(ref["text"].get_ref<const std::string&>(), "肋骨骨折");
            const bool pending = std::find(d.pending.begin(), d.pending.end(), ref["id"]) != d.pending.end();
            if (rib) {
                ref["reasoning"] = ref["relation"] == "supports" ? "可回查事实与本地条文条件相符。"
                                   : ref["relation"] == "differential"
                                       ? "较重条款所需条件尚未确认，本条仅作对照。"
                                       : "材料原文尚不能完整支持本条条件，需补充或核对。";
                if (ref["relation"] == "incomplete" && ribCheck != ribResults.end() && !ribCheck->second.met &&
                    !evidence.facts.empty())
                    ref["evidence"] = evidence.facts.front().evidence;
            } else if (ref["relation"] == "differential" && best && ref["grade"] == clauses[*best]["grade"]) {
                ref["reasoning"] = "该条款条件有来源支持，但有可能影响等级比较的较高条款尚未核实。";
            } else if (ref["relation"] == "incomplete" && pending) {
                ref["reasoning"] = "该较高等级候选条款仍有必要条件未核实，不用于当前定级。";
                Strings groups;
                for (const auto& cond : ref["conditions"]) {
                    auto quote = cond["evidence"].get<std::string>();
                    if (!quote.empty())
                        groups.push_back(quote);
                }
                ref["evidence"] = firstChars(join(groups, "；"), 1000);
            }
            retained.push_back(std::move(ref));
        }
        d.refs = std::move(retained);
    }
    std::sort(d.refs.begin(), d.refs.end(), [](const Json& a, const Json& b) {
        return a["id"].get_ref<const std::string&>() < b["id"].get_ref<const std::string&>();
    });
    if (d.status == "preliminary")
        d.missing.clear();
    if (d.status == "insufficient") {
        auto hasReliable = [&](const std::string& field, const Json& value = nullptr) {
            return std::any_of(evidence.facts.begin(), evidence.facts.end(), [&](const Fact& f) {
                return f.eligible && f.field == field && (value.is_null() || value == f.value);
            });
        };
        bool ribThreshold = false, otherSupported = false;
        for (const auto& r : d.refs) {
            const auto& text = r["text"].get_ref<const std::string&>();
            if (contains(text, "肋骨骨折") && contains(text, "处以上"))
                ribThreshold = true;
            else if (r["relation"] == "differential" && !contains(text, "肋骨骨折"))
                otherSupported = true;
        }
        if (ribThreshold && hasReliable("injury_type", "rib_fracture") && !hasReliable("fracture_site_count"))
            appendUnique(d.missing, "骨折处数未在原文中明确记载，需核实");
        if (!evidence.facts.empty() && std::all_of(evidence.facts.begin(), evidence.facts.end(),
                                                   [](const Fact& f) { return f.certainty == "excluded"; }))
            d.missing.clear();
        if (d.missing.empty())
            d.missing.emplace_back("补充与适用条款相关的客观材料。");
        if (!d.pending.empty() && otherSupported)
            appendUnique(d.warnings, "较高等级候选条款仍有必要条件未核实，暂不输出较低等级。");
        if (review.is_object() && review.value("status", "") == "preliminary" &&
            !review.value("grade", Json(nullptr)).is_null())
            appendUnique(d.warnings, "当前材料或条款依据不足，未保留模型给出的等级。");
    }
    return d;
}
} // namespace appraisal
