#include "appraisal.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>

namespace appraisal {
namespace {
bool semanticSite(const std::string& condition, const std::string& quote);
const std::vector<Strings>& anatomicalGroups();
std::string semanticSiteQuote(const Json& node, const Json& check, const std::string& quote, bool retrievalOnly = false);
bool requiresInjuryLink(const Json& node);
}
static bool medicalFact(const Fact& fact) {
    return fact.eligible && fact.certainty != "excluded" && fact.certainty != "uncertain" &&
           fact.certainty != "conflicted" && fact.field.rfind("age_at_", 0) != 0 && fact.field != "injury_date" &&
           fact.field != "assessment_date" && fact.field != "prior_injury" && fact.field != "other";
}
static int explicitSide(const std::string& text) {
    const bool left = contains(text, "左"), right = contains(text, "右");
    return left == right ? 0 : left ? -1 : 1;
}
static int factSide(const Fact& fact) {
    if (fact.side == "left" || fact.side == "左" || fact.side == "左侧") return -1;
    if (fact.side == "right" || fact.side == "右" || fact.side == "右侧") return 1;
    if (fact.side == "both" || fact.side == "双" || fact.side == "双侧" || fact.side == "两侧" || fact.side == "total")
        return 0;
    return explicitSide(fact.evidence);
}

bool unresolvedGradeProposal(const Json& validation, bool unverifiedPrimary) {
    if (!validation.is_array())
        return false;
    return std::any_of(validation.begin(), validation.end(), [&](const Json& item) {
        const auto reason = item.value("reason", std::string{});
        return reason == "objective_satisfied" || reason == "semantic_supported" || reason == "measurement_verified" ||
               reason == "conflicting_condition_evidence" ||
               reason == "quote_conflicted" || reason == "site_unconfirmed" || reason == "semantic_grounding_missing" ||
               reason == "trauma_causation_unconfirmed" || reason == "measurement_not_verified" ||
               reason == "measurement_threshold_unconfirmed" || reason == "quantity_unconfirmed" || (unverifiedPrimary &&
               (reason == "semantic_unresolved" || reason == "citation_outside_input" ||
                reason == "duplicate_condition_id" || reason == "invalid_condition_id"));
    });
}

bool medicalPendingSupport(const Json& candidate, const Json& validation, const Json& checks,
                           const Material& material, const Evidence& evidence) {
    if (!candidate.contains("logic") || !validation.is_array() || !checks.is_array()) return false;
    std::map<std::string, const Json*> leaves;
    std::function<bool(const Json&)> possible = [&](const Json& node) {
        if (!node.contains("children"))
            return !(node.value("locked", false) && node.value("state", "") == "contradicted");
        const auto& children = node.at("children");
        if (node.value("op", "") == "any") return std::any_of(children.begin(), children.end(), possible);
        return !children.empty() && std::all_of(children.begin(), children.end(), possible);
    };
    std::set<std::string> viable;
    std::function<void(const Json&, bool)> collect = [&](const Json& node, bool open) {
        // Evidence on a disproved alternative cannot support a different,
        // still unknown path through the same clause.
        open &= possible(node);
        if (node.contains("children")) {
            for (const auto& child : node.at("children")) collect(child, open);
        } else if (node.contains("conditionId")) {
            leaves.emplace(node.at("conditionId").get<std::string>(), &node);
            if (open) viable.insert(node.at("conditionId").get<std::string>());
        }
    };
    collect(candidate.at("logic"), true);
    // In an explicitly associated finding, evidence of the accompanying
    // symptom alone cannot establish the primary injury as a competitor.
    // Only apply this distinction when the primary text maps to a leaf.
    const auto clause = normalize(candidate.value("text", std::string{}));
    size_t association = std::string::npos;
    for (const char* marker : {",伴", ",合并", ",并发"}) {
        const auto at = clause.find(marker);
        if (at != std::string::npos) association = std::min(association, at);
    }
    std::set<std::string> primary;
    if (association != std::string::npos) {
        const auto prefix = clause.substr(0, association);
        for (const auto& [id, node] : leaves) {
            const auto text = normalize(node->value("text", std::string{}));
            if (!text.empty() && (text == prefix || contains(text, prefix))) primary.insert(id);
        }
    }
    std::set<std::string> supported;
    for (const auto& item : validation) {
        const auto id = item.value("conditionId", std::string{});
        const auto leaf = leaves.find(id);
        if (leaf == leaves.end() || !viable.count(id)) continue;
        const auto reason = item.value("reason", std::string{});
        if (reason == "objective_satisfied" && leaf->second->contains("factIds")) {
            for (const auto& fid : leaf->second->at("factIds"))
                for (const auto& fact : evidence.facts)
                    if (fact.id == fid && medicalFact(fact)) supported.insert(id);
        }
        if (reason != "semantic_supported" && reason != "measurement_verified" &&
            reason != "conflicting_condition_evidence" &&
            reason != "measurement_not_verified" && reason != "measurement_threshold_unconfirmed" &&
            reason != "quote_conflicted" && reason != "semantic_unresolved" && reason != "site_unconfirmed" &&
            reason != "semantic_grounding_missing" && reason != "trauma_causation_unconfirmed" &&
            reason != "quantity_unconfirmed") continue;
        for (const auto& check : checks) {
            if (check.value("conditionId", std::string{}) != id) continue;
            const auto relation = check.value("relation", std::string{});
            if (relation != "direct" && relation != "synonym" && relation != "subtype" && relation != "causal") continue;
            if (reason == "trauma_causation_unconfirmed" && relation != "causal") continue;
            const auto quote = normalize(check.value("quote", std::string{}));
            const auto passage = check.value("passageId", std::string{});
            const auto text = leaf->second->value("text", std::string{});
            // An unverified anatomical mapping may locate a pending task.
            // It never establishes the condition itself.
            const auto siteQuote = reason == "site_unconfirmed" || reason == "semantic_grounding_missing"
                ? semanticSiteQuote({{"conditionText", text}}, check, quote, true) : quote;
            if (reason == "site_unconfirmed" && siteQuote == quote) continue;
            if (quote.empty() || !clauseEvidenceSiteCompatible(candidate.value("text", std::string{}), siteQuote) ||
                (!text.empty() && !clauseEvidenceSiteCompatible(text, siteQuote))) continue;
            if (std::none_of(material.passages.begin(), material.passages.end(), [&](const Passage& p) {
                    return p.id() == passage && material.inScope(p) && contains(p.text, quote);
                })) continue;
            if (leaf->second->contains("measurementPredicate")) {
                const auto& predicate = leaf->second->at("measurementPredicate");
                if (predicate.contains("evidenceGroups") &&
                    (predicate.value("field", "") == "wound_length_cm" ||
                     predicate.value("field", "") == "aggregate_wound_length_cm")) {
                    bool foundReading = false, matchingReading = false;
                    for (const auto& fact : evidence.facts)
                        if (fact.eligible && fact.field == "wound_length_cm" &&
                            linkedFactForPassage(evidence, fact.id, passage, quote)) {
                            foundReading = true;
                            matchingReading |= woundMatchesPredicate(fact, predicate.at("evidenceGroups"));
                        }
                    if (foundReading && !matchingReading) continue;
                }
            }
            // Reuse the ordinary source-context check so a cropped denial,
            // historical finding or another person's finding cannot hold a grade.
            const bool absence = hasAny(text, {"无功能障碍", "无明显功能障碍", "无活动受限"});
            auto trial = evidence;
            if (!recordSemanticQuote(trial, material, quote, passage, nullptr, absence).empty()) supported.insert(id);
        }
    }
    if (!primary.empty() && std::none_of(primary.begin(), primary.end(), [&](const auto& id) { return viable.count(id) != 0; })) return false;
    if (std::any_of(primary.begin(), primary.end(), [&](const std::string& id) { return supported.count(id) != 0; }))
        return true;
    auto sourceSearch = primary;
    // A proposed quantity can be unconfirmed while another alternative in
    // the same clause has an explicit source finding. Search viable leaves
    // for review only; the quantity is still required for a proof.
    const bool quantityPending = std::any_of(validation.begin(), validation.end(), [&](const Json& item) {
        return item.value("reason", std::string{}) == "quantity_unconfirmed" &&
               viable.count(item.value("conditionId", std::string{}));
    });
    const bool searchAlternatives = quantityPending && std::any_of(checks.begin(), checks.end(), [&](const Json& check) {
            return viable.count(check.value("conditionId", std::string{})) &&
                   hasAny(check.value("relation", std::string{}), {"direct", "synonym", "subtype", "causal"});
        });
    if (primary.empty() && !searchAlternatives) return !supported.empty();
    if (searchAlternatives && primary.empty())
        sourceSearch.insert(viable.begin(), viable.end());
    if (supported.empty() && !searchAlternatives) return false;
    // A model can omit the primary finding even when it is explicitly in the
    // source. Keep that candidate for review if the original confirms it.
    for (const auto& id : sourceSearch) {
        if (!viable.count(id)) continue;
        auto text = normalize(leaves.at(id)->value("text", std::string{}));
        for (const std::string qualifier : {"外伤性", "创伤性"})
            if (text.rfind(qualifier, 0) == 0) text.erase(0, qualifier.size());
        if (length16(text) < 2) continue;
        for (const auto& passage : material.passages) {
            if (!material.inScope(passage)) continue;
            for (const auto& part : matches(passage.text, R"([^,，。;；\n]+)")) {
                const auto& quote = part.group[0];
                auto sharedGroup = [&](const std::vector<Strings>& groups) {
                    return std::any_of(groups.begin(), groups.end(), [&](const Strings& group) {
                        auto has = [&](const std::string& value) {
                            return std::any_of(group.begin(), group.end(), [&](const auto& term) { return contains(value, term); });
                        };
                        return has(text) && has(quote);
                    });
                };
                // A paraphrase needs both anatomical and injury-type anchors.
                // This retains a candidate for review without proving its grade.
                if (!contains(quote, text) && !(sharedGroup(anatomicalGroups()) &&
                    sharedGroup(injuryTypeGroups()) && semanticSite(text, quote))) continue;
                auto trial = evidence;
                if (!recordSemanticQuote(trial, material, quote, passage.id()).empty()) return true;
            }
        }
    }
    return false;
}

bool gradeSelectionConsistent(const Strings& order, const std::string& selected, const Strings& validated) {
    const auto rank = std::find(order.begin(), order.end(), selected);
    if (rank == order.end() || std::find(validated.begin(), validated.end(), selected) == validated.end())
        return false;
    for (const auto& grade : validated) {
        const auto other = std::find(order.begin(), order.end(), grade);
        if (other == order.end() || other < rank)
            return false;
    }
    return true;
}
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
using LeafCache = std::map<const Json*, Check>;

std::set<std::string> disputedFactIds(const Evidence& evidence) {
    std::set<std::string> ids;
    for (const auto& conflict : evidence.conflicts)
        if (conflict.contains("factIds"))
            for (const auto& id : conflict.at("factIds"))
                if (id.is_string()) ids.insert(id.get<std::string>());
    if (ids.empty()) return ids;
    for (size_t previous = 0; previous != ids.size();) {
        previous = ids.size();
        for (const auto& fact : evidence.facts)
            if (std::any_of(fact.parents.begin(), fact.parents.end(), [&](const std::string& id) { return ids.count(id); }))
                ids.insert(fact.id);
    }
    return ids;
}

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

constexpr char fractionPattern[] = R"((?<![0-9.])([0-9]{1,6})\s*/\s*([0-9]{1,6})(?![0-9]))";
constexpr char decimalPattern[] = R"((?<![0-9.])([0-9]{1,6}\.[0-9]{1,6})(?![0-9.]))";

bool hasQuantifiedRequirement(const std::string& text) {
    if (!matches(text, fractionPattern, 2).empty() || !matches(text, decimalPattern, 1).empty()) return true;
    return !matches(text, R"((?:[0-9一二两三四五六七八九十]+(?:\.[0-9]+)?|[ⅠⅡⅢⅣⅤⅥ]+|[IVX]+)\s*(?:周|天|日|个月|月|年|级|度|平方厘米|厘米|cm2|cm|mm|dBHL|%|％|分|处|根|枚|节|只))", 1).empty();
}

bool localCausalSupport(const std::string& quote, const std::string& context, bool injuryRequired);
bool traumaCausationSupported(const std::string& quote, const std::string& context, std::string finding = {}) {
    const auto position = context.find(quote);
    if (quote.empty() || position == std::string::npos)
        return false;
    const int start = length16(context.substr(0, position));
    const auto local = slice16(context, std::max(0, start - 24),
                               std::min(length16(context), start + length16(quote) + 16));
    static const std::string cause = R"((?:外伤|创伤|受伤|撞击|击打|摔伤|车祸)(?:导致|引起|造成|致)(?:了)?)";
    for (const auto& part : matches(local, R"([^,，。;；\n]+)")) {
        const auto at = part.group[0].find(quote);
        if (at == std::string::npos)
            continue;
        const auto before = part.group[0].substr(0, at);
        const auto after = part.group[0].substr(at + quote.size());
        bool completeCause = false;
        for (const std::string qualifier : {"外伤性", "创伤性"})
            if (finding.rfind(qualifier, 0) == 0) finding.erase(0, qualifier.size());
        if (!finding.empty() && !hasAny(quote, {"伴", "合并", "另见", "另有", "分别"}))
            for (const auto& link : matches(quote, cause, 1)) {
                const auto pos = quote.find(link.group[0]);
                const auto prefix = pos == std::string::npos ? std::string{} : quote.substr(0, pos);
                completeCause |= pos != std::string::npos && (prefix.empty() || prefix == "本次" || prefix == "此次") &&
                    normalize(quote.substr(pos + link.group[0].size())) == normalize(finding) &&
                    localCausalSupport(quote, context, true);
            }
        if (hasAny(quote, {"外伤性", "创伤性"}) || completeCause ||
            !matches(before, "(?:外伤性|创伤性|" + cause + ")$", 1).empty() ||
            !matches(after, R"(^(?:系|由|因)(?:本次)?(?:外伤|创伤)(?:所致|导致|引起)?)", 1).empty())
            return true;
    }
    return false;
}

constexpr char quantityPattern[] = R"((?<![0-9.第])([0-9]{1,6}(?:\.[0-9]{1,4})?|[一二两三四五六七八九十]+)\s*(dBHL|平方厘米|厘米|cm2|cm|mm|个月|周|天|日|月|年|级|度|%|％|分|处|根|枚|节|只))";

std::vector<Match> quantities(const std::string& text) {
    auto result = matches(text, quantityPattern);
    for (auto decimal : matches(text, decimalPattern, 1)) {
        if (std::any_of(result.begin(), result.end(), [&](const Match& item) {
                return decimal.start < item.end && item.start < decimal.end;
            })) continue;
        decimal.group.push_back(""); // Unitless readings, such as visual acuity.
        result.push_back(std::move(decimal));
    }
    std::sort(result.begin(), result.end(), [](const Match& a, const Match& b) { return a.start < b.start; });
    return result;
}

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

bool qualifierCompatible(const std::string& condition, const std::string& quote, bool requireExplicit) {
    // Naming an organ does not establish damage to its parenchyma. Accept
    // an explicit tissue injury or a directly localized structural lesion.
    size_t parenchyma = condition.find("实质性损伤");
    if (parenchyma == std::string::npos) parenchyma = condition.find("实质损伤");
    if (parenchyma != std::string::npos && parenchyma > 0) {
        const auto site = condition.substr(0, parenchyma);
        const auto at = quote.find(site);
        const bool supported = at != std::string::npos && !matches(quote.substr(at + site.size()),
            R"(^(?:实质(?:性)?(?:损伤|挫伤|挫裂伤|裂伤|破裂|撕裂)|组织(?:损伤|挫伤|挫裂伤|裂伤|破裂|撕裂)|挫裂伤|裂伤|破裂|撕裂))", 1).empty();
        if (requireExplicit && !supported) return false;
    }
    for (const auto* qualifier : {"开放性", "闭合性", "粉碎性", "凹陷性", "完全性", "不完全性"})
        if (contains(condition, qualifier) && !contains(quote, qualifier) && requireExplicit)
            return false;
    if ((contains(condition, "开放性") && contains(quote, "闭合性")) ||
        (contains(condition, "开放性") && contains(quote, "非开放性")) ||
        (contains(condition, "闭合性") && contains(quote, "开放性")) ||
        (contains(condition, "完全性") && !contains(condition, "不完全性") && contains(quote, "非完全性")) ||
        (contains(condition, "不完全性") && contains(quote, "完全性") && !contains(quote, "不完全性")) ||
        (contains(condition, "完全性") && !contains(condition, "不完全性") && contains(quote, "不完全性")))
        return false;
    return true;
}

bool semanticQualifierCompatible(const std::string& condition, const std::string& quote) {
    // Deformity or abnormal mobility alone does not establish ankylosis.
    if (contains(condition, "强直") &&
        !hasAny(quote, {"强直", "关节僵直", "关节僵硬固定", "关节固定不能活动"}))
        return false;
    if (contains(condition, "撕脱") && !contains(quote, "撕脱"))
        return false;
    const bool corticalCut = contains(condition, "骨皮质") && hasAny(condition, {"砍", "刺", "切割"});
    if (corticalCut && hasAny(quote, {"骨折", "骨裂"}) &&
        !hasAny(quote, {"砍痕", "刺痕", "砍（刺）痕", "砍(刺)痕", "切割痕", "刀痕", "切迹"}))
        return false;
    if (hasAny(condition, {"无功能障碍", "无明显功能障碍", "无活动受限"}) &&
        !hasAny(quote, {"无功能障碍", "无明显功能障碍", "无活动受限", "未见功能障碍", "未见明显功能障碍",
                        "未发现功能障碍", "未提示功能障碍", "未见活动受限", "功能正常", "活动正常", "活动度正常", "功能无异常"}))
        return false;
    // Structural injury alone does not establish functional impairment.
    // Require an explicit functional observation, including common clinical
    // descriptions, before accepting a model's semantic equivalence.
    const bool structuralOnly = hasAny(quote, {"骨折", "脱位", "断裂", "破裂", "挫伤"}) &&
        !hasAny(quote, {"功能", "活动", "屈曲", "伸展", "屈伸", "僵硬", "困难", "不能", "无法",
                        "肌力", "听力", "视力", "瘫痪"});
    const bool impairment = hasAny(condition, {"功能障碍", "功能受损", "功能不全", "功能减退", "功能丧失", "功能完全丧失",
                                               "活动受限", "活动障碍", "活动度受限"});
    if (impairment && !hasAny(condition, {"无功能障碍", "无明显功能障碍", "无活动受限"}) &&
        (structuralOnly || hasAny(quote, {"活动正常", "功能正常", "活动度正常", "功能无异常"})))
        return false;
    if (hasAny(condition, {"功能丧失", "功能完全丧失", "完全丧失功能"}) &&
        hasAny(quote, {"活动受限", "屈曲受限", "功能下降", "功能减退"}) &&
        !hasAny(quote, {"功能丧失", "功能完全丧失", "完全丧失功能", "完全不能", "完全丧失", "不能活动"}))
        return false;
    // A fracture does not establish its complications. Require the particular
    // complication in the source even when the model labels it direct or
    // synonymous. Risk of a future complication is not an observed outcome.
    static const std::vector<Strings> complications = {
        {"不愈合", "骨不连", "骨折不连"},
        {"假关节形成", "形成假关节", "假关节"},
        {"慢性骨髓炎"},
        {"延迟愈合", "愈合延迟", "迟缓愈合"},
        {"畸形愈合", "愈合畸形"},
        {"骨坏死", "骨组织坏死"}};
    for (const auto& group : complications) {
        auto mentions = [&](const std::string& text) {
            return std::any_of(group.begin(), group.end(), [&](const auto& term) { return contains(text, term); });
        };
        if (mentions(condition) && (!mentions(quote) ||
            hasAny(quote, {"风险", "可能", "疑似", "尚未", "预防", "避免"})))
            return false;
    }
    if (qualifierCompatible(condition, quote, true))
        return true;
    // An open fracture may be described by communication with the exterior.
    // A nearby skin wound alone does not establish that communication.
    if (!contains(condition, "开放性") || !contains(condition, "骨折") ||
        !contains(quote, "骨折") || hasAny(quote, {"未与", "不与", "不相通", "不能", "疑似", "闭合性"}) ||
        matches(quote, R"(骨折(?:端|断端)(?:直接)?与外界相通|伤口(?:直接)?与骨折(?:端|断端|部位)相通)", 1).empty() ||
        !qualifierCompatible(condition, quote, false))
        return false;
    auto remaining = condition;
    const auto at = remaining.find("开放性");
    remaining.erase(at, std::string("开放性").size());
    return qualifierCompatible(remaining, quote, true);
}

bool localCausalSupport(const std::string& quote, const std::string& context, bool injuryRequired) {
    if (quote.empty())
        return false;
    for (const auto& part : matches(context, R"([^,，。;；\n]+)")) {
        if (!contains(part.group[0], quote))
            continue;
        if (hasAny(part.group[0], {"并非", "不是", "并非由", "不能归因", "无关", "排除"}))
            continue;
        const bool cue = hasAny(part.group[0], {"导致", "引起", "造成", "所致", "遗留", "后遗", "继发",
            "损伤致", "骨折致", "外伤致", "创伤致", "受伤致", "摔伤致", "事故致", "车祸致"});
        const bool injury = hasAny(part.group[0], {"外伤", "创伤", "损伤", "受伤", "伤后", "摔伤", "车祸致", "事故致", "骨折", "挫伤", "断裂", "破裂", "穿孔",
                                                 "遗留", "后遗"});
        if (cue && (!injuryRequired || injury))
            return true;
    }
    return false;
}

bool surgeryNecessitySupported(const std::string& condition, const std::string& quote) {
    constexpr const char* indication = R"((?:必须|需要|须|需)(?:行|接受|予以|进行)?(?:急诊)?手术|手术(?:指征|适应证|适应症))";
    if (matches(condition, indication, 1).empty())
        return true;
    return !matches(quote, indication, 1).empty() &&
           !hasAny(quote, {"无需", "不需", "不须", "无手术指征", "无手术适应证", "无手术适应症",
                           "未见手术指征", "未发现手术指征", "未明确手术指征", "无明显手术指征", "手术指征不明"});
}

bool semanticSite(const std::string& condition, const std::string& quote);
Strings injuryStatements(const std::string& quote);
const std::vector<Strings>& anatomicalGroups();
bool quantifiedSupport(const std::string& condition, const std::string& quote);

bool surgicalInjurySupported(const std::string& condition, const std::string& quote) {
    if (!contains(condition, "手术") || !hasAny(condition, {"破裂后", "断裂后", "骨折后", "穿孔后", "损伤后"}))
        return true;
    // A named organ's operation must be linked to that organ's injury.
    // A broad quote containing a different injury and operation cannot
    // establish this branch of the standard.
    const auto injury = hasAny(condition, {"破裂后"}) ? "破裂" : hasAny(condition, {"断裂后"}) ? "断裂" :
                        hasAny(condition, {"骨折后"}) ? "骨折" : hasAny(condition, {"穿孔后"}) ? "穿孔" : "损伤";
    for (const auto& statement : injuryStatements(quote)) {
        const auto at = statement.find(injury);
        if (at == std::string::npos || !hasAny(statement, {"手术", "修补", "切除", "缝合"}) ||
            hasAny(statement, {"未行", "无需", "不需", "不行", "保守", "可能", "疑似"})) continue;
        const auto injuryEnd = at + std::string(injury).size();
        const auto injuryStatement = statement.substr(0, injuryEnd);
        const auto treatment = statement.substr(injuryEnd);
        if (!explicitInjurySite(injuryStatement) || !semanticSite(condition, injuryStatement) ||
            !hasAny(treatment, {"手术", "修补", "切除", "缝合"})) continue;
        bool otherSite = false;
        for (const auto& group : anatomicalGroups()) {
            const auto mentions = [&](const std::string& value) {
                return std::any_of(group.begin(), group.end(), [&](const auto& site) { return contains(value, site); });
            };
            if (mentions(treatment) && !mentions(condition)) otherSite = true;
        }
        if (!otherSite) return true;
    }
    return false;
}

bool matchWords(const Json& spec, const Fact& fact, const std::string& finding) {
    if (spec.at("field") == "clinical_finding" && woundSupportsFinding(fact, finding))
        return true;
    if (fact.field.rfind("scoped_", 0) == 0 || fact.field == "measurement" || fact.field == "prior_injury" ||
        fact.field == "functional_absence")
        return false;
    if (historicalFinding(fact.evidence, finding))
        return false;
    if (!surgeryNecessitySupported(finding, fact.evidence))
        return false;
    if (!surgicalInjurySupported(finding, fact.evidence))
        return false;
    // Known facts require explicit qualifiers. semanticSite below also
    // checks severity and permits model-supported semantic equivalents.
    if (!qualifierCompatible(finding, fact.evidence, true))
        return false;
    // The source parser already resolved numbered rib shorthand to the
    // canonical injury type. Match the standard's unqualified finding using
    // that typed result, while leaving side and other qualifiers to the tree.
    if (fact.origin == FactOrigin::Parser && fact.field == "injury_type" && fact.value == "rib_fracture" &&
        finding == "肋骨骨折" && spec.at("field") == "injury_type" && spec.contains("values") &&
        std::find(spec.at("values").begin(), spec.at("values").end(), fact.value) != spec.at("values").end())
        return true;
    // Exact aliases can omit the anatomical site. Apply the same scope
    // checks to extracted facts as to model-proposed semantic evidence.
    const auto coordinated = coordinatedFractureFindings(fact.evidence);
    const bool expandedFracture = fact.origin == FactOrigin::Parser && fact.certainty == "derived" &&
        fact.value.is_string() && std::find(coordinated.begin(), coordinated.end(), fact.value.get<std::string>()) != coordinated.end();
    if (!semanticSite(finding, expandedFracture ? fact.value.get<std::string>() : fact.evidence))
        return false;
    const bool verifiedDerived = fact.origin == FactOrigin::Parser && fact.certainty == "derived" && fact.value.is_string() &&
                                 normalize(fact.value.get<std::string>()) == normalize(finding);
    if (hasAny(finding, {"外伤性", "创伤性"}) && !verifiedDerived) {
        auto diagnosis = normalize(finding);
        for (const std::string prefix : {"外伤性", "创伤性"}) {
            const auto at = diagnosis.find(prefix);
            if (at != std::string::npos)
                diagnosis.erase(at, prefix.size());
        }
        if (!traumaCausationSupported(diagnosis, fact.evidence))
            return false;
    }
    auto quantityValid = [&](const std::string& quote) {
        return !hasQuantifiedRequirement(finding) || contains(quote, normalize(finding)) ||
               quantifiedSupport(finding, quote);
    };
    if (!quantityValid(fact.evidence))
        return false;
    if (hasAny(finding, {"遗留", "后遗", "该损伤", "该骨折", "损伤致", "骨折致", "导致", "所致", "继发"}) &&
        !localCausalSupport(fact.evidence, fact.evidence, true))
        return false;
    auto localScope = [&](size_t pos, size_t length) {
        size_t left = 0, right = fact.evidence.size();
        for (const std::string delimiter : {",", "。", "；", ";", "伴", "合并", "另有", "另见", "并有", "同时"}) {
            const auto before = fact.evidence.rfind(delimiter, pos);
            if (before != std::string::npos && before + delimiter.size() <= pos)
                left = std::max(left, before + delimiter.size());
            const auto after = fact.evidence.find(delimiter, pos + length);
            if (after != std::string::npos)
                right = std::min(right, after);
        }
        return fact.evidence.substr(left, right - left);
    };
    bool foundAlias = false;
    // A specific, verbatim finding identifies which observation this fact
    // represents. A broader quotation is context, not an additional finding.
    std::string findingValue;
    if (fact.value.is_string() && (fact.field == "clinical_finding" || fact.field == "diagnosis" ||
        fact.field == "imaging_finding" || fact.field == "injury_type")) {
        const auto value = normalize(fact.value.get<std::string>());
        if (length16(value) >= 4 && contains(fact.evidence, value)) findingValue = value;
    }
    // A literal alias must belong to the same local injury statement.
    for (const char* key : {"values", "valueIncludes", "evidenceAliases"}) {
        auto terms = spec.find(key);
        if (terms == spec.end())
            continue;
        for (const auto& term : *terms) {
            if (!term.is_string())
                continue;
            const auto alias = normalize(term.get_ref<const std::string&>());
            if (alias.empty()) continue;
            if (!findingValue.empty() && !contains(findingValue, alias)) continue;
            for (auto pos = fact.evidence.find(alias); pos != std::string::npos;
                 pos = fact.evidence.find(alias, pos + alias.size())) {
                foundAlias = true;
                const auto local = localScope(pos, alias.size());
                if (semanticSite(finding, local) && quantityValid(local) && matches(
                    local.substr(0, local.find(alias)),
                    R"((?:未见|未发现|未提示|未查见|未检查出|未提及|未记载|未注明|未提供|未出现|没有|不存在|否认|排除|无(?!名))[^,。!?;、\n]{0,18}$)",
                    1)
                    .empty())
                    return true;
            }
        }
    }
    if (foundAlias)
        return false;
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
    if (!std::isfinite(actual) || !std::isfinite(target)) return false;
    // Absorb only floating-point representation error from unit conversion
    // and age scaling. Clinical measurements retain their stated precision.
    const double tolerance = 8 * std::numeric_limits<double>::epsilon() *
                             std::max({1.0, std::abs(actual), std::abs(target)});
    const bool equal = std::abs(actual - target) <= tolerance;
    if (op == "gte")
        return actual > target || equal;
    if (op == "gt")
        return actual > target && !equal;
    if (op == "lte")
        return actual < target || equal;
    if (op == "lt")
        return actual < target && !equal;
    return op == "eq" && equal;
}

bool quantifiedSupport(const std::string& condition, const std::string& quote) {
    const auto fractions = matches(condition, fractionPattern, 2);
    if (!fractions.empty()) {
        if (hasAny(condition, {"缺失", "缺损"}) &&
            !hasAny(quote, {"缺失", "缺损", "缺如", "丧失", "脱落", "脱失"})) return false;
        const auto readings = matches(quote, fractionPattern, 2);
        if (fractions.size() != 1 || readings.size() != 1) return false;
        const auto& required = fractions.front();
        const auto& actual = readings.front();
        const double denominator = quantityValue(required.group[2]);
        const double actualDenominator = quantityValue(actual.group[2]);
        if (denominator <= 0 || actualDenominator <= 0) return false;
        const auto before = slice16(quote, std::max(0, actual.start - 3), actual.start);
        const auto after = slice16(quote, actual.end, std::min(length16(quote), actual.end + 3));
        if (hasAny(before, {"约", "近", "不足", "超过", "大于", "小于", "未达"}) ||
            hasAny(after, {"左右", "以上", "以下", "上下"})) return false;
        const auto suffix = slice16(condition, required.end, std::min(length16(condition), required.end + 3));
        const double target = quantityValue(required.group[1]) / denominator;
        const double value = quantityValue(actual.group[1]) / actualDenominator;
        if (hasAny(suffix, {"以上"}) ? value < target : hasAny(suffix, {"以下"}) ? value > target : value != target)
            return false;
        // Other numeric requirements in the same condition still need proof.
        auto remainder = condition;
        remainder.erase(remainder.find(required.group[0]), required.group[0].size());
        if (!quantities(remainder).empty())
            return quantifiedSupport(remainder, quote);
        return true;
    }
    const auto required = quantities(condition);
    const auto measured = quantities(quote);
    if (required.empty() || measured.empty())
        return false;
    // A unitless reading must have one unambiguous value in the cited scope.
    if (std::any_of(required.begin(), required.end(), [](const Match& m) { return m.group[2].empty(); }) &&
        std::count_if(measured.begin(), measured.end(), [](const Match& m) { return m.group[2].empty(); }) != 1)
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
std::map<std::string, EventAges> eventAges(const Evidence& evidence);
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

bool measurementDescriptor(const std::string& field, const std::string& quote) {
    std::string descriptor;
    if (contains(field, "width")) descriptor = "宽度|宽";
    else if (contains(field, "length")) descriptor = "长度|长";
    else if (contains(field, "diameter")) descriptor = "直径";
    else if (contains(field, "depth")) descriptor = "深度|深";
    else return true;
    const auto readings = matches(quote, quantityPattern, 2);
    if (readings.size() != 1) return false;
    const auto& reading = readings.front();
    const auto before = slice16(quote, std::max(0, reading.start - 12), reading.start);
    const auto after = slice16(quote, reading.end, std::min(length16(quote), reading.end + 5));
    if (!matches(before, "(?:" + descriptor + R"()\s*(?:为|达|:)?\s*$)", 1).empty())
        return true;
    if (!matches(before, R"((?:长度|长|宽度|宽|直径|深度|深)\s*(?:为|达|:)?\s*$)", 1).empty())
        return false;
    return !matches(after, "^\\s*(?:" + descriptor + ")(?:的|[，,。;；]|$)", 1).empty();
}

bool fitsMeasurement(const Json& predicate, const Fact& fact, const std::vector<Fact>& facts) {
    const auto field = predicate.at("field").get<std::string>();
    // A generic percentage does not establish a scoped joint measurement.
    if (field == "joint_function_loss_percent" && fact.field != field) return false;
    if (fact.aggregateRegion == "limb_long_bone" && predicate.value("operator", "") != "gte")
        return false;
    if (predicate.contains("scope"))
        return field == "fracture_site_count" && predicate.value("operator", "") == "gte" &&
               fact.field == field && fact.unit == "处" && fact.number &&
               fact.aggregateRegion == predicate.at("scope").get<std::string>() &&
               (!fact.parents.empty() || (fact.certainty == "reported" &&
                hasAny(fact.evidence, {"四肢长骨", "肢体长骨", "肱骨", "桡骨", "尺骨", "股骨", "胫骨", "腓骨"}) &&
                contains(fact.evidence, "骨折")));
    // Distinct fractured ribs establish a lower bound on fracture sites.
    // One rib can have multiple fracture sites, so this is only useful for
    // satisfying a minimum, never for disproving it or asserting an exact count.
    if (field == "fracture_site_count" && predicate.value("operator", "") == "gte" &&
        fact.field == "fractured_rib_count" && fact.unit == "根" && fact.number &&
        *fact.number > 0 && std::floor(*fact.number) == *fact.number && contains(fact.evidence, "肋骨"))
        return true;
    bool scalp = false;
    if (field == "aggregate_wound_length_cm" && predicate.contains("evidenceGroups"))
        for (const auto& group : predicate.at("evidenceGroups"))
            scalp |= std::find(group.begin(), group.end(), "头皮") != group.end();
    // A scoped measurement must identify its subject and reading in the
    // same source statement. Broad extracted quotations can span unrelated
    // examinations or injuries. Aggregates and parser-linked joint readings
    // have separate scope validation below.
    if (predicate.contains("evidenceGroups") && predicate.at("evidenceGroups").size() > 1 &&
        !(field.rfind("aggregate_", 0) == 0 && fact.field == field &&
          fact.origin == FactOrigin::Parser && fact.parents.size() > 1) &&
        !(field == "joint_function_loss_percent" && fact.origin == FactOrigin::Parser && fact.refs.size() > 1) &&
        hasAny(fact.evidence, {",", "，", "、", ";", "；"})) {
        bool scoped = false;
        const auto parts = matches(fact.evidence, R"([^,，、;；。\n]+)");
        const auto& groups = predicate.at("evidenceGroups");
        auto hasIndicators = [&](const std::string& statement) {
            return std::all_of(groups.begin(), groups.end(), [&](const Json& group) {
                return std::any_of(group.begin(), group.end(), [&](const Json& term) {
                    return term.is_string() && contains(statement, normalize(term.get<std::string>()));
                });
            });
        };
        for (size_t i = 0; i < parts.size(); ++i) {
            const auto& statement = parts[i].group[0];
            const bool indicators = hasIndicators(statement);
            if (!fact.number) continue;
            for (const auto& reading : quantities(statement)) {
                // A following pure measurement can continue the immediately
                // preceding complete finding without introducing a new subject.
                const bool continuation = i > 0 && hasIndicators(parts[i - 1].group[0]) &&
                    !matches(slice16(statement, 0, reading.start),
                             R"(^(?:长(?:度)?|宽(?:度)?|面积|深(?:度)?)(?:为|达)?\s*$)", 1).empty() &&
                    slice16(statement, reading.end, length16(statement)).empty();
                if (!indicators && !continuation) continue;
                double value = quantityValue(reading.group[1]);
                auto unit = reading.group[2];
                if (unit == "厘米") unit = "cm";
                if (unit == "平方厘米") unit = "cm2";
                if (unit == "％") unit = "%";
                if (unit == "mm") { unit = "cm"; value /= 10; }
                if (unit == fact.unit && compare(value, "eq", *fact.number)) scoped = true;
            }
        }
        if (!scoped) return false;
    }
    const bool singleWound = fact.field == "wound_length_cm" && (field == "wound_length_cm" || scalp);
    if (!fact.number || (fact.unit != predicate.value("unit", "") && !(singleWound && fact.unit == "cross_region")))
        return false;
    if (fact.field == "measurement" && !measurementDescriptor(field, fact.evidence))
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
        if (field == "aggregate_wound_length_cm" && fact.aggregateRegion == "face" && !fact.parents.empty()) {
            if (!facialParentsSupportTotal(fact, facts)) return false;
            Json findingGroups = Json::array();
            for (const auto& group : predicate.at("evidenceGroups")) {
                // A computed total need not contain the words used to report
                // a total. Anatomical and lesion constraints still apply to
                // every contributing wound.
                const bool totalMarker = !group.empty() && std::all_of(group.begin(), group.end(), [](const Json& term) {
                    return term.is_string() && hasAny(term.get<std::string>(), {"累计", "合计", "总计", "总长", "共长"});
                });
                if (!totalMarker) findingGroups.push_back(group);
            }
            for (const auto& id : fact.parents) {
                const auto parent = std::find_if(facts.begin(), facts.end(), [&](const Fact& f) { return f.id == id; });
                if (parent == facts.end() || !woundMatchesPredicate(*parent, findingGroups)) return false;
            }
            return true;
        }
        // Region-specific wound lengths must name a concrete location in the measured quote.
        if (field == "wound_length_cm" && predicate["evidenceGroups"][0][0] == "肢体" &&
            !hasAny(fact.evidence, {"上肢", "上臂", "前臂", "肘", "腕", "手", "肩", "下肢", "髋", "大腿", "股", "膝",
                                    "小腿", "踝", "足", "趾"}))
            return false;
        for (const auto& group : predicate["evidenceGroups"])
            if (std::none_of(group.begin(), group.end(), [&](const Json& term) {
                    const auto text = normalize(term.get<std::string>());
                    return contains(fact.evidence, text) ||
                        (field == "joint_function_loss_percent" && fact.field == field &&
                         fact.origin == FactOrigin::Parser && fact.refs.size() > 1 &&
                         fact.attributes.contains("anatomy") &&
                         contains(fact.attributes.at("anatomy").get<std::string>(), text));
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

bool limbCounterexampleInScope(const std::string& report, const Fact& fact) {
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

bool limbCounterexample(const std::string& report, const Fact& fact) {
    const Strings bones = {"肱骨", "桡骨", "尺骨", "股骨", "胫骨", "腓骨", "肋骨", "颅骨", "椎骨"};
    std::string target;
    for (const auto& bone : bones)
        if (contains(fact.side, bone)) {
            if (!target.empty()) return limbCounterexampleInScope(report, fact);
            target = bone;
        }
    if (target.empty() || hasAny(report, {"胫腓骨", "尺桡骨", "桡尺骨"}))
        return limbCounterexampleInScope(report, fact);
    std::set<std::string> sites;
    std::string scope, current;
    for (const auto& part : matches(report, R"([^,，。;；\n]+)")) {
        std::string site;
        for (const auto& bone : bones)
            if (contains(part.group[0], bone)) {
                if (!site.empty()) return limbCounterexampleInScope(report, fact);
                site = bone;
            }
        if (!site.empty()) {
            current = site;
            sites.insert(site);
        } else if (!current.empty() && current != target) {
            // An unanchored follow-up may qualify an earlier injury.
            return limbCounterexampleInScope(report, fact);
        }
        if (current == target) {
            if (!scope.empty()) scope += ",";
            scope += part.group[0];
        }
    }
    // Only separate explicitly named sites. Ambiguous reports retain the full check.
    if (sites.size() < 2 || !sites.count(target) || scope.empty())
        return limbCounterexampleInScope(report, fact);
    return limbCounterexampleInScope(scope, fact);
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
            // A coordinated finding may have its own negative qualifier.
            // Bound the surrounding context without cutting the quoted fact.
            size_t start = 0, end = p.text.size();
            for (const std::string boundary : {",", "。", "；", ";", "伴有", "合并", "另见", "另有", "并见", "伴"}) {
                const auto left = pos ? p.text.rfind(boundary, pos - 1) : std::string::npos;
                bool negatedBoundary = false;
                for (const std::string negation : {"未", "不", "无"})
                    if (left != std::string::npos && left >= negation.size() &&
                        p.text.compare(left - negation.size(), negation.size(), negation) == 0)
                        negatedBoundary = true;
                if (left != std::string::npos) {
                    const auto comma = left ? p.text.rfind(',', left - 1) : std::string::npos;
                    const auto prefix = p.text.substr(comma == std::string::npos ? 0 : comma + 1,
                        left - (comma == std::string::npos ? 0 : comma + 1));
                    if (hasAny(prefix, {"未见", "未发现", "否认", "排除", "未证实", "可疑", "待核"})) {
                        // A negative statement about an explicitly different
                        // organ does not extend across the comma to this fact.
                        const auto finding = fact.value.is_string() ? fact.value.get<std::string>() : fact.evidence;
                        bool targetSite = false, prefixSite = false, sharedSite = false;
                        for (const auto& group : anatomicalGroups()) {
                            const auto mentions = [&](const std::string& text) {
                                return std::any_of(group.begin(), group.end(), [&](const auto& site) { return contains(text, site); });
                            };
                            const bool target = mentions(finding), prior = mentions(prefix);
                            targetSite |= target;
                            prefixSite |= prior;
                            sharedSite |= target && prior;
                        }
                        const int targetSide = factSide(fact);
                        const int priorSide = explicitSide(prefix);
                        const bool opposite = targetSide && priorSide && targetSide != priorSide &&
                            !hasAny(prefix, {"除", "双侧", "两侧", "左右", "不排除"});
                        negatedBoundary |= !opposite && (!targetSite || !prefixSite || sharedSite);
                    }
                }
                if (left != std::string::npos && !negatedBoundary && left + boundary.size() <= pos)
                    start = std::max(start, left + boundary.size());
                const auto right = p.text.find(boundary, pos + fact.evidence.size());
                if (right != std::string::npos) end = std::min(end, right);
            }
            auto local = p.text.substr(start, end - start);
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
                             R"((?:未见|未发现|未提示|未查见|未检查出|没有|不存在|否认|排除|无(?!名)).{0,18}$)",
                             1)
                         .empty())
                    return true;
            }
        }
    }
    return false;
}

Check leaf(const Json& node, const Context& ctx, bool compactDistinct = false) {
    // Opaque conditions have no objective matcher. Newly discovered facts
    // cannot establish them through the structured leaf evaluator.
    if (!node.contains("predicate") && !node.contains("factMatch")) return {};
    Check yes, no;
    const std::string field = node.contains("predicate") ? node["predicate"]["field"].get<std::string>() : "";
    if (node.contains("predicate") && node.at("predicate").contains("distinctMinimum")) {
        const auto& predicate = node.at("predicate");
        const auto minimum = predicate.at("distinctMinimum").get<size_t>();
        const auto disputed = disputedFactIds(ctx.evidence);
        struct Reading { const Fact* fact; bool conflict = false; };
        std::map<std::string, std::map<std::string, Reading>> events;
        for (const auto& fact : ctx.evidence.facts) {
            if (!fact.eligible || disputed.count(fact.id) || fact.event.empty() || fact.event.front() == 'U' || !fact.number ||
                !fact.attributes.contains("anatomy") || !fact.attributes.at("anatomy").is_string() ||
                !fitsMeasurement(predicate, fact, ctx.evidence.facts)) continue;
            auto anatomy = fact.attributes.at("anatomy").get<std::string>();
            std::string side;
            for (const std::string prefix : {"左侧", "右侧", "左", "右"})
                if (anatomy.rfind(prefix, 0) == 0) {
                    side = contains(prefix, "左") ? "left" : "right";
                    anatomy.erase(0, prefix.size());
                    break;
                }
            if (side.empty() || anatomy.empty() || !predicate.contains("evidenceGroups")) continue;
            std::string joint;
            for (const auto& term : predicate.at("evidenceGroups").at(0))
                if (term.is_string() && contains(anatomy, term.get<std::string>())) {
                    if (!joint.empty()) { joint.clear(); break; }
                    joint = term.get<std::string>();
                }
            if (joint.empty()) continue;
            anatomy = joint;
            std::string scope = fact.event;
            if (predicate.contains("limbGroups")) {
                size_t group = 0, matched = 0;
                for (size_t i = 0; i < predicate.at("limbGroups").size(); ++i)
                    for (const auto& joint : predicate.at("limbGroups").at(i))
                        if (joint.is_string() && anatomy == joint.get<std::string>()) { group = i; ++matched; }
                if (matched != 1) continue;
                scope += ":" + side + ":" + std::to_string(group);
            }
            auto [entry, inserted] = events[scope].emplace(side + ":" + anatomy, Reading{&fact});
            if (!inserted && entry->second.fact->number != fact.number) entry->second.conflict = true;
        }
        for (const auto& [event, joints] : events) {
            (void)event;
            std::vector<const Fact*> qualifying;
            for (const auto& [joint, reading] : joints) {
                (void)joint;
                if (!reading.conflict && compare(*reading.fact->number, predicate.at("operator"),
                                                 predicate.at("value").get<double>())) qualifying.push_back(reading.fact);
            }
            // A root count has no parent requiring a particular subset.
            // Keep its complete witness group and lower bound in one path.
            if (compactDistinct && minimum && qualifying.size() >= minimum) {
                yes.met = true;
                if (yes.proof.empty()) yes.proof = qualifying;
                yes.paths.push_back({std::move(qualifying), {}});
                continue;
            }
            std::vector<const Fact*> proof;
            std::function<void(size_t)> search = [&](size_t start) {
                if (proof.size() == minimum) {
                    yes.met = true;
                    if (yes.proof.empty()) yes.proof = proof;
                    yes.paths.push_back({proof, {}});
                    return;
                }
                for (size_t i = start; i < qualifying.size() && qualifying.size() - i >= minimum - proof.size(); ++i) {
                    proof.push_back(qualifying[i]);
                    search(i + 1);
                    proof.pop_back();
                }
            };
            if (minimum && qualifying.size() >= minimum) search(0);
        }
        return yes;
    }
    const bool sided = field == "scoped_limb_bone_fracture" || field == "scoped_abdominal_bleeding_surgery";
    bool anyMeasurement =
        (field == "wound_length_cm" || field == "aggregate_wound_length_cm" || field == "dental_loss_count" ||
         field == "joint_function_loss_percent") &&
        node["predicate"]["operator"] == "gte";
    std::vector<const Fact*> readings;
    std::vector<const Fact*> localNegatives;
    std::vector<const Fact*> uncertainReadings;
    bool disputedRelevant = false;
    const auto disputed = disputedFactIds(ctx.evidence);
    std::map<std::string, double> exact;
    std::map<std::string, double> jointValues;
    std::set<std::string> conflictingJoints;
    auto jointKey = [&](const Fact& f) {
        if (field != "joint_function_loss_percent" || !node.at("predicate").contains("evidenceGroups")) return std::string{};
        const auto anatomy = f.attributes.value("anatomy", Json(f.evidence));
        if (!anatomy.is_string()) return std::string{};
        const auto text = anatomy.get<std::string>();
        std::string joint;
        for (const auto& term : node.at("predicate").at("evidenceGroups").at(0))
            if (term.is_string() && contains(text, term.get<std::string>())) {
                if (!joint.empty()) return std::string{};
                joint = term.get<std::string>();
            }
        if (joint.empty()) return std::string{};
        const bool left = contains(text, "左") || contains(f.evidence, "左") || f.side == "left";
        const bool right = contains(text, "右") || contains(f.evidence, "右") || f.side == "right";
        const auto side = left == right ? "?" : left ? "L" : "R";
        return f.event + ":" + side + ":" + joint;
    };
    std::set<std::string> excludedSides;
    bool ambiguous = false;
    bool measured = node.contains("predicate");
    auto matchesFinding = [&](const Fact& fact) {
        const auto finding = node.value("conditionText", node.value("sourceText", std::string{}));
        if (requiresInjuryLink(node)) {
            const bool linked = std::any_of(ctx.material.passages.begin(), ctx.material.passages.end(), [&](const Passage& p) {
                if (p.source != fact.source || !ctx.material.inScope(p)) return false;
                const auto value = fact.value.is_string() ? fact.value.get<std::string>() : std::string{};
                const auto& quote = !value.empty() && contains(p.text, value) ? value : fact.evidence;
                return localCausalSupport(quote, p.text, true);
            });
            if (!linked) return false;
        }
        if (matchWords(node.at("factMatch"), fact, finding)) return true;
        // An independently eligible, verbatim complete finding can be indexed
        // under another field. Do not infer quantities or causal relations.
        return medicalFact(fact) && length16(finding) >= 4 && normalize(fact.evidence) == normalize(finding) &&
               !hasQuantifiedRequirement(finding) && !requiresInjuryLink(node) &&
               surgeryNecessitySupported(finding, fact.evidence) && surgicalInjurySupported(finding, fact.evidence);
    };
    std::map<std::string, std::vector<const Fact*>> unknownAgeReadings;
    for (const auto& f : ctx.evidence.facts) {
        if (f.source != "description")
            continue;
        if (disputed.count(f.id)) {
            const auto finding = node.value("conditionText", node.value("sourceText", std::string{}));
            const bool relevant = measured ? fitsMeasurement(node.at("predicate"), f, ctx.evidence.facts) :
                (f.certainty == "excluded" ? semanticSite(finding, f.evidence) && explicitNegation(node.at("factMatch"), f.evidence)
                                           : matchesFinding(f));
            disputedRelevant |= relevant;
            continue;
        }
        if (measured && treatmentWound(node, f, ctx.material))
            continue;
        if (!measured && !f.eligible && !hasField(node.at("factMatch"), f))
            continue;
        // Negative observations cannot pass the positive alias matcher.
        // A negative finding on one side cannot exclude an unsided injury.
        if (!measured && !f.eligible && f.certainty == "excluded") {
            const auto finding = node.value("conditionText", node.value("sourceText", std::string{}));
            const bool sidedNegative = hasAny(f.evidence, {"左", "右"}) && !hasAny(f.evidence, {"双侧", "两侧", "双眼", "双耳"});
            const bool sidedCondition = hasAny(finding, {"左", "右"});
            if (semanticSite(finding, f.evidence) && explicitNegation(node.at("factMatch"), f.evidence)) {
                if (sidedNegative && !sidedCondition)
                    localNegatives.push_back(&f);
                else {
                    no.met = false;
                    no.proof.push_back(&f);
                }
            }
            continue;
        }
        if (measured ? !fitsMeasurement(node["predicate"], f, ctx.evidence.facts)
                     : !matchesFinding(f))
            continue;
        const auto foundAge = ctx.ages.find(f.event);
        const auto age = foundAge == ctx.ages.end() ? EventAges{} : foundAge->second;
        auto target = measured ? threshold(node, age) : std::optional<double>{};
        if (measured && !target)
            continue;
        if (measured && f.eligible && f.number && (f.side == "total" || field == "scoped_pleural_lung_collapse_percent")) {
            auto saved = exact.emplace(f.side, *f.number);
            if (!saved.second && !compare(saved.first->second, "eq", *f.number))
                ambiguous = true;
        }
        if (field == "joint_function_loss_percent" && f.eligible && f.number) {
            const auto key = jointKey(f);
            if (!key.empty()) {
                auto [entry, inserted] = jointValues.emplace(key, *f.number);
                if (!inserted && entry->second != *f.number) conflictingJoints.insert(key);
                const auto separator = key.rfind(':');
                const auto prefix = key.substr(0, separator - 1);
                const auto suffix = key.substr(separator);
                const auto side = key[separator - 1];
                for (const char otherSide : {'L', 'R', '?'}) {
                    if (otherSide == side || (side != '?' && otherSide != '?')) continue;
                    const auto otherKey = prefix + otherSide + suffix;
                    const auto other = jointValues.find(otherKey);
                    if (other != jointValues.end() && other->second != *f.number) {
                        conflictingJoints.insert(key);
                        conflictingJoints.insert(otherKey);
                    }
                }
            }
        }
        if (!f.eligible) {
            if (sided && f.certainty == "excluded")
                excludedSides.insert(f.side);
            else if (f.number)
                uncertainReadings.push_back(&f);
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
        } else if (field != "joint_function_loss_percent" && f.field.rfind("scoped_", 0) != 0 &&
                   !(field == "fracture_site_count" && f.field == "fractured_rib_count") &&
                   !(node.contains("ageAdjustment") && !age.injury)) {
            // A list of named sites is a lower bound, not an exhaustive negative finding.
            no.met = false;
            no.proof.push_back(&f);
        }
    }
    if (!conflictingJoints.empty()) {
        yes.proof.erase(std::remove_if(yes.proof.begin(), yes.proof.end(), [&](const Fact* f) {
            return conflictingJoints.count(jointKey(*f)) != 0;
        }), yes.proof.end());
        if (yes.proof.empty()) yes = {};
    }
    for (const auto* positive : yes.proof)
        for (const auto* negative : localNegatives)
            if (positive->event == negative->event &&
                (!factSide(*positive) || !factSide(*negative) || factSide(*positive) == factSide(*negative)))
                ambiguous = true;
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
    // An uncertain reading for a separately identified injury cannot negate
    // a qualifying measurement of another injury. Totals remain in scope.
    for (const auto* reading : uncertainReadings) {
        auto separate = [&](const Fact* other) {
            if (field == "joint_function_loss_percent") {
                const auto a = jointKey(*reading), b = jointKey(*other);
                if (!a.empty() && !b.empty() && a.substr(a.rfind(':')) == b.substr(b.rfind(':')) &&
                    (contains(a, ":?:") || contains(b, ":?:"))) return false;
                if (!a.empty() && !b.empty() && a != b && !reading->event.empty() && reading->event.front() != 'U' &&
                    reading->event == other->event) return true;
            }
            const bool aggregate = field.rfind("aggregate_", 0) == 0 || field.rfind("burn_area_", 0) == 0 ||
                field == "contusion_tbsa_percent" || field == "surface_scar_area_cm2" ||
                field == "facial_skin_abnormality_area_cm2" || field == "facial_skin_abnormality_area_percent";
            return !aggregate && !reading->injuryEntity.empty() && !other->injuryEntity.empty() &&
                reading->injuryEntity != other->injuryEntity && !reading->event.empty() && reading->event.front() != 'U' &&
                reading->event == other->event &&
                !hasAny(reading->evidence, {"总长", "总面积", "合计", "累计", "共计"}) &&
                !hasAny(other->evidence, {"总长", "总面积", "合计", "累计", "共计"});
        };
        if (yes.proof.empty() || !std::all_of(yes.proof.begin(), yes.proof.end(), separate) ||
            !std::all_of(no.proof.begin(), no.proof.end(), separate)) ambiguous = true;
    }
    // A disputed witness cannot establish or exclude this condition. An
    // independent injury can still provide a complete positive witness.
    if (disputedRelevant && !yes.met && no.met == false) return {};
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
                return compare(*item->number, "lt", node["predicate"]["value"].get<double>() * .5);
            })) {
            no.met = false;
            no.proof = anyMeasurement ? readings : group;
        }
    }
    if (ambiguous || (yes.met && no.met))
        return {};
    if (measured && no.met && !no.proof.empty()) {
        // A low reading is not a negative for every possible injury. Only
        // whole-scope measurements can exclude the condition. Missing entity
        // attribution does not make a reading whole-scope.
        const bool completeScope = std::all_of(no.proof.begin(), no.proof.end(), [&](const Fact* f) {
            if (!f->number) return false;
            if (field == "gcs_score") return true;
            const bool aggregate = field.rfind("aggregate_", 0) == 0 || field == "contusion_tbsa_percent" ||
                field.rfind("burn_area_", 0) == 0 || field == "surface_scar_area_cm2" ||
                field == "facial_skin_abnormality_area_cm2";
            return aggregate && hasAny(f->evidence, {"总长", "总面积", "合计", "累计", "共计", "全身", "体表"});
        });
        if (!completeScope)
            return {};
    }
    if (yes.met && field == "scoped_limb_bone_fracture") {
        for (const auto& f : yes.proof)
            if (f->side != yes.proof.front()->side || f->number != yes.proof.front()->number)
                return {};
    }
    if (!measured && no.met == false && !no.proof.empty()) {
        const auto condition = node.value("conditionText", node.value("sourceText", std::string{}));
        for (const auto& fact : ctx.evidence.facts) {
            if (!medicalFact(fact) || fact.source != "description" || fact.injuryEntity.empty()) continue;
            const bool separate = std::all_of(no.proof.begin(), no.proof.end(), [&](const Fact* negative) {
                return negative->injuryEntity.empty() || negative->injuryEntity != fact.injuryEntity;
            });
            if (!separate) continue;
            // A negative scoped to one injury cannot exclude another injury
            // at the same anatomical site. Leave that condition unresolved.
            for (const auto& group : anatomicalGroups()) {
                const auto mentions = [&](const std::string& text) {
                    return std::any_of(group.begin(), group.end(), [&](const auto& site) { return contains(text, site); });
                };
                if (mentions(condition) && mentions(fact.evidence)) return {};
            }
        }
    }
    return yes.met ? yes : no;
}

bool requiresInjuryLink(const Json& node) {
    for (const char* key : {"sourceText", "conditionText"}) {
        const auto text = normalize(node.value(key, std::string{}));
        if (text.rfind("致", 0) == 0 || hasAny(text,
            {"遗留", "后遗", "该损伤", "该骨折", "损伤致", "骨折致", "导致", "所致", "继发"}))
            return true;
    }
    return node.contains("children") && std::any_of(node.at("children").begin(), node.at("children").end(),
        [](const Json& child) { return requiresInjuryLink(child); });
}

bool eventFact(const Fact* fact) {
    return fact->field == "age_at_injury_years" || fact->field == "age_at_assessment_years" ||
           fact->field == "injury_date";
}

bool sameOrigin(const std::vector<Check>& checks, bool sharedFact, bool linkedInjury,
                const std::string& relationText = {}) {
    if (checks.empty())
        return false;
    // A reference such as 该眼 explicitly relates separate structures to the
    // same side and organ. A shared event alone is insufficient.
    std::string region;
    const auto references = matches(relationText, R"(该(眼|耳|手|足|膝|髋|肩|肘|腕|踝))", 1);
    if (!linkedInjury && !references.empty())
        region = references.front().group[1];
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
                const bool sameEvent = !first->event.empty() && first->event == f->event;
                const bool sameSourceQuote = first->event == f->event && first->source == f->source &&
                                             first->evidence == f->evidence;
                // These cases already satisfy every injury-link constraint below.
                if (sameEntity || first == f)
                    return sameEvent || sameSourceQuote || (sharedFact && first == f);
                bool explicitCoordination = false;
                if (!linkedInjury && first->source == f->source && first->event == f->event &&
                    first->evidence == f->evidence) {
                    const auto coordinated = coordinatedFractureFindings(first->evidence);
                    const auto expanded = [&](const Fact* fact) {
                        return fact->origin == FactOrigin::Parser && fact->certainty == "derived" &&
                            fact->field == "diagnosis" && fact->value.is_string() &&
                            std::find(coordinated.begin(), coordinated.end(), fact->value.get<std::string>()) != coordinated.end();
                    };
                    explicitCoordination = expanded(first) && expanded(f);
                }
                auto explicitLink = [](const Fact* effect, const Fact* cause) {
                    return !cause->id.empty() && !cause->evidence.empty() &&
                        std::find(effect->parents.begin(), effect->parents.end(), cause->id) != effect->parents.end() &&
                        contains(effect->evidence, cause->evidence) &&
                        !hasAny(effect->evidence, {"另见", "另有", "分别"}) &&
                        localCausalSupport(effect->evidence, effect->evidence, true);
                };
                const bool causalLink = linkedInjury && (first->event.empty() || first->event.front() != 'U') &&
                    first->event == f->event && first->source == f->source &&
                    (explicitLink(first, f) || explicitLink(f, first));
                const auto singleBone = [&]() {
                    std::set<std::string> bones;
                    for (const auto& bone : matches(first->evidence, "肋骨|股骨|胫骨|腓骨|肱骨|桡骨|尺骨|锁骨|颅骨|椎骨|掌骨|指骨|跖骨|趾骨"))
                        bones.insert(bone.group[0]);
                    return bones.size() <= 1;
                };
                const bool sameFractureCount = first->source == f->source && first->evidence == f->evidence &&
                    contains(first->evidence, "骨折") && singleBone() &&
                    !hasAny(first->evidence, {"，", ",", "。", "；", ";", "另", "分别"}) &&
                    (((first->field == "fracture_site_count" || first->field == "fractured_rib_count") &&
                      (f->field == "injury_type" || f->field == "clinical_finding")) ||
                     ((f->field == "fracture_site_count" || f->field == "fractured_rib_count") &&
                      (first->field == "injury_type" || first->field == "clinical_finding"))) &&
                    (first->field == "fractured_rib_count" || f->field == "fractured_rib_count" ||
                     !matches(first->evidence, R"((?:共|累计|合计)?\s*[0-9一二两三四五六七八九十]+\s*处)", 1).empty());
                const bool sameRegion = !region.empty() && !first->injuryEntity.empty() && !f->injuryEntity.empty() &&
                    !first->event.empty() && first->event.front() != 'U' && first->event == f->event &&
                    factSide(*first) != 0 && factSide(*first) == factSide(*f) && contains(first->evidence, region) && contains(f->evidence, region);
                if (!first->injuryEntity.empty() && !f->injuryEntity.empty() &&
                    first->injuryEntity != f->injuryEntity && !sameRegion && !causalLink && !explicitCoordination)
                    return false;
                // Event membership alone cannot connect two injury findings.
                if (first != f && !sameEntity && !sameRegion && !sameFractureCount && !causalLink && !explicitCoordination &&
                    !eventFact(first) && !eventFact(f))
                    return false;
                if (linkedInjury && first != f && !sameEntity && !causalLink && !eventFact(first) && !eventFact(f) &&
                    !hasAny(first->evidence, {"致", "所致", "遗留", "后遗", "继发"}))
                    return false;
                return sameEvent || sameSourceQuote || causalLink ||
                       (sharedFact && first == f);
            });
            return match != c.proof.end();
        });
        if (common)
            return true;
    }
    return false;
}

const std::vector<ProofPath>& proofPaths(const Check& check, std::vector<ProofPath>& scratch) {
    if (!check.paths.empty())
        return check.paths;
    scratch.clear();
    if (check.met != true)
        scratch.push_back({check.proof, check.leaves});
    else
        for (const auto* fact : check.proof)
            scratch.push_back({{fact}, check.leaves});
    return scratch;
}

Strings injuryStatements(const std::string& quote) {
    auto separated = quote;
    for (const std::string delimiter : {"伴有", "合并", "另见", "另有", "并见", "同时见", "伴", "及"})
        for (auto at = separated.find(delimiter); at != std::string::npos; at = separated.find(delimiter, at + 1))
            separated.replace(at, delimiter.size(), ",");
    Strings statements;
    for (const auto& part : matches(separated, R"([^,，、。;；\n]+)")) {
        statements.push_back(part.group[0]);
    }
    return statements;
}

bool multipleUnboundInjuries(const std::string& quote) {
    if (!hasAny(quote, {"伴", "合并", "另见", "另有", "并见", "同时见", "及", ",", "，", "、", "。", ";", "；", "\n"}))
        return false;
    std::set<std::string> injuries;
    for (const auto& statement : injuryStatements(quote)) {
        const auto site = explicitInjurySite(statement);
        if (!site) continue;
        const auto side = contains(statement, "左") ? "左" : contains(statement, "右") ? "右" : "";
        injuries.insert(site->first + ":" + site->second + ":" + side);
        if (injuries.size() > 1) return true;
    }
    return false;
}

Check combineChecks(const Json& node, const std::vector<Check>& children, const std::string& relationText,
                    bool firstProofOnly = false, bool collectAlternatives = false) {
    if (node.value("fallbackOnUnknown", false) && children.size() == 2)
        return children.front().met.has_value() ? children.front() : children.back();
    using Signature = std::pair<std::vector<std::string>, std::vector<size_t>>;
    auto signature = [](const ProofPath& path) -> Signature {
        // Compatibility is evaluated against the first non-event witness.
        // Paths with the same facts can therefore have different continuations.
        auto anchor = std::find_if(path.facts.begin(), path.facts.end(),
                                   [](const Fact* fact) { return !eventFact(fact); });
        if (anchor == path.facts.end()) anchor = path.facts.begin();
        std::vector<std::string> ids;
        for (auto it = path.facts.begin(); it != path.facts.end(); ++it)
            if (it != anchor) ids.push_back((*it)->id);
        std::sort(ids.begin(), ids.end());
        if (anchor != path.facts.end()) ids.insert(ids.begin(), (*anchor)->id);
        return {std::move(ids), path.leaves};
    };
    const bool all = node.at("op") == "all";
    auto decisive = std::find_if(children.begin(), children.end(), [&](const Check& c) { return c.met == !all; });
    if (decisive != children.end() && all)
        return *decisive;
    Check result;
    const bool complete = std::all_of(children.begin(), children.end(), [&](const Check& c) { return c.met == all; });
    if (!all) {
        std::set<Signature> seen;
        for (const auto& child : children)
            if (child.met == true) {
                std::vector<ProofPath> scratch;
                for (const auto& path : proofPaths(child, scratch)) {
                    if (seen.insert(signature(path)).second)
                        result.paths.push_back(path);
                    if (firstProofOnly && !collectAlternatives && !result.paths.empty()) {
                        result.met = true;
                        result.proof = result.paths.front().facts;
                        result.leaves = result.paths.front().leaves;
                        return result;
                    }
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
    std::map<const Fact*, bool> multipleInjuries;
    std::map<const Fact*, std::map<const Fact*, bool>> originPairs;
    const bool sharedFact = node.value("allowSharedFact", false);
    const bool linkedInjury = requiresInjuryLink(node);
    auto compatible = [&](const Fact* anchor, const Fact* fact) {
        if (anchor == fact) return true;
        auto [entry, inserted] = originPairs[anchor].try_emplace(fact, false);
        if (inserted)
            entry->second = sameOrigin({Check{true, {anchor}, {}, {}}, Check{true, {fact}, {}, {}}},
                                       sharedFact, linkedInjury, relationText);
        return entry->second;
    };
    auto isMultiple = [&](const Fact* fact) {
        auto [entry, inserted] = multipleInjuries.emplace(fact, false);
        if (inserted) entry->second = multipleUnboundInjuries(fact->evidence);
        return entry->second;
    };
    std::vector<const Check*> orderedChildren;
    orderedChildren.reserve(children.size());
    for (const auto& child : children)
        orderedChildren.push_back(&child);
    std::stable_sort(orderedChildren.begin(), orderedChildren.end(), [](const Check* left, const Check* right) {
        const auto count = [](const Check* check) { return check->paths.empty() ? check->proof.size() : check->paths.size(); };
        return count(left) < count(right);
    });
    auto extend = [&](const ProofPath& prefix, const ProofPath& alternative) -> std::optional<ProofPath> {
            if (alternative.facts.empty()) return {};
            const auto anchor = std::find_if(prefix.facts.begin(), prefix.facts.end(),
                [](const Fact* fact) { return !eventFact(fact); });
                // Appending facts cannot change an existing non-event anchor.
                // Reject incompatible alternatives before copying the path.
                if (anchor != prefix.facts.end() && std::any_of(alternative.facts.begin(), alternative.facts.end(),
                    [&](const Fact* fact) { return !compatible(*anchor, fact); }))
                    return {};
                ProofPath path = prefix;
                bool ambiguousReuse = false;
                for (const auto* fact : alternative.facts)
                    if (std::find(path.facts.begin(), path.facts.end(), fact) == path.facts.end())
                        path.facts.push_back(fact);
                    else if (isMultiple(fact) ||
                             (fact->injuryEntity.empty() && !node.value("allowSharedFact", false) &&
                              hasAny(fact->evidence, {"另有", "另见", "另一", "分别"})))
                        ambiguousReuse = true;
                if (ambiguousReuse)
                    return {};
                path.leaves.insert(path.leaves.end(), alternative.leaves.begin(), alternative.leaves.end());
                std::sort(path.leaves.begin(), path.leaves.end());
                if (path.facts.size() > 1) {
                    // sameOrigin uses the first non-event fact as its anchor.
                    // Reuse that exact pairwise check across alternative paths.
                    const auto anchor = std::find_if(path.facts.begin(), path.facts.end(),
                        [](const Fact* fact) { return !eventFact(fact); });
                    const auto* first = anchor == path.facts.end() ? path.facts.front() : *anchor;
                    if (std::any_of(path.facts.begin(), path.facts.end(),
                                    [&](const Fact* fact) { return !compatible(first, fact); })) return {};
                }
            return path;
    };
    if (firstProofOnly) {
        // At the root, without disputed facts, no parent needs the alternative
        // paths. Search depth first and stop at the first complete proof.
        std::vector<std::vector<ProofPath>> scratch(orderedChildren.size());
        std::vector<const std::vector<ProofPath>*> alternatives;
        for (size_t i = 0; i < orderedChildren.size(); ++i)
            alternatives.push_back(&proofPaths(*orderedChildren[i], scratch[i]));
        std::vector<std::set<Signature>> visited(alternatives.size());
        std::set<Signature> completed;
        std::function<bool(size_t, const ProofPath&)> search = [&](size_t depth, const ProofPath& prefix) {
            if (depth == alternatives.size()) {
                result.met = true;
                if (result.paths.empty()) {
                    result.proof = prefix.facts;
                    result.leaves = prefix.leaves;
                }
                if (completed.insert(signature(prefix)).second) result.paths.push_back(prefix);
                return !collectAlternatives;
            }
            for (const auto& alternative : *alternatives[depth]) {
                auto path = extend(prefix, alternative);
                if (!path) continue;
                if (depth + 1 < visited.size() && !visited[depth].insert(signature(*path)).second)
                    continue;
                if (search(depth + 1, *path)) return true;
            }
            return false;
        };
        if (!orderedChildren.empty()) search(0, ProofPath{});
        return result;
    }
    for (const auto* child : orderedChildren) {
        std::vector<ProofPath> next;
        std::set<Signature> seen;
        std::vector<ProofPath> scratch;
        const auto& alternatives = proofPaths(*child, scratch);
        for (const auto& prefix : paths)
            for (const auto& alternative : alternatives) {
                auto path = extend(prefix, alternative);
                if (!path) continue;
                if (seen.insert(signature(*path)).second)
                    next.push_back(std::move(*path));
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

Check tree(const Json& node, const Context& ctx, const std::string& relationText = {}, LeafCache* cache = nullptr,
           bool compactDistinct = false) {
    auto op = node.at("op").get<std::string>();
    if (op == "condition") {
        compactDistinct |= !relationText.empty();
        if (!cache) return leaf(node, ctx, compactDistinct);
        const auto found = cache->find(&node);
        if (found != cache->end()) return found->second;
        return cache->emplace(&node, leaf(node, ctx, compactDistinct)).first->second;
    }
    if (op == "not") {
        auto result = tree(node.at("children").at(0), ctx, {}, cache);
        // An explicit excluded finding takes precedence over a broader
        // confirmation. The latter can resolve an unknown child only.
        if (node.contains("confirmedBy")) {
            if (!result.met.has_value()) {
                auto confirmed = leaf({{"factMatch", node["confirmedBy"]}}, ctx);
                if (confirmed.met == true)
                    return confirmed;
            }
        }
        if (result.met) {
            result.met = !*result.met;
            result.paths.clear();
            if (*result.met)
                result.paths.push_back({result.proof, {}});
        }
        return result;
    }
    std::vector<Check> children;
    const bool firstProofOnly = !relationText.empty() && ctx.evidence.conflicts.empty();
    for (const auto& child : node.at("children")) {
        children.push_back(tree(child, ctx, {}, cache));
        const auto& result = children.back();
        // Boolean retrieval needs only the first root proof. The model
        // validator separately retains independent root alternatives.
        if ((op == "all" && result.met == false) ||
            (op == "any" && firstProofOnly && result.met == true &&
             (!result.proof.empty() || !result.paths.empty())))
            break;
    }
    return combineChecks(node, children, relationText.empty() ? node.value("sourceText", std::string{}) : relationText,
                         firstProofOnly);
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
    const auto ages = eventAges(evidence);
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

Json modelLogic(const Json& node, const Context& ctx, size_t& index, LeafCache* cache = nullptr,
                const std::string& clauseId = {}) {
    const auto op = node.at("op").get<std::string>();
    if (op == "all" || op == "any") {
        Json children = Json::array();
        for (const auto& child : node.at("children"))
            children.push_back(modelLogic(child, ctx, index, cache, clauseId));
        Json logic = {{"op", op}, {"children", children}};
        if (node.value("fallbackOnUnknown", false)) logic["fallbackOnUnknown"] = true;
        return logic;
    }
    auto result = tree(node, ctx, {}, cache);
    Strings proof;
    for (const auto* f : result.proof)
        if (f->eligible || (!clauseId.empty() && result.met.has_value() && f->certainty == "excluded"))
            appendUnique(proof, f->id);
    Json logic = {{"op", "condition"}, {"index", index++},
                  {"text", node.value("conditionText", node.value("sourceText", std::string{}))},
                  {"state", result.met ? Json(*result.met ? "satisfied" : "contradicted") : Json("unknown")},
                  {"locked", lockedCondition(node)}, {"factIds", proof}};
    if (clauseId.empty()) return logic;
    logic["conditionId"] = clauseId + ":" + std::to_string(index - 1);
    const bool resolved = logic.at("state") != "unknown";
    if (resolved)
        logic["locked"] = true;
    if (!resolved) {
        if (node.contains("predicate")) {
            logic["measurementPending"] = true;
            // Internal evidence scope, omitted from the compact model input.
            logic["measurementPredicate"] = node.at("predicate");
            if (node.contains("ageAdjustment")) logic["measurementAgeAdjustment"] = node.at("ageAdjustment");
        }
        bool related = false;
        if (node.contains("factMatch"))
            for (const auto& fact : ctx.evidence.facts)
                related |= fact.eligible && hasField(node.at("factMatch"), fact);
        const bool materialPresent = std::any_of(ctx.material.passages.begin(), ctx.material.passages.end(),
            [&](const Passage& p) { return ctx.material.inScope(p) && !p.text.empty(); });
        logic["executionState"] = !materialPresent ? "material_missing" : related ? "semantic_pending" : "not_extracted";
    }
    return logic;
}

const std::vector<Strings>& anatomicalGroups() {
    static const Strings brainSites = {"脑组织", "脑实质", "脑皮质", "脑挫", "脑裂伤", "脑脓肿", "脑出血",
        "脑水肿", "脑疝", "脑损伤", "脑受压", "脑功能", "脑梗", "脑软化", "脑萎缩"};
    static const auto intracranialSites = [] {
        auto result = brainSites;
        result.push_back("颅内");
        return result;
    }();
    static const std::vector<Strings> sites = {
        brainSites, intracranialSites,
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
        {"颅骨", "颞骨", "额骨", "顶骨", "枕骨", "颅底"},
        {"颞骨"}, {"额骨"}, {"顶骨"}, {"枕骨"}, {"鼻骨", "鼻部"},
        {"颌骨", "上颌骨", "下颌骨", "上颌", "下颌"}, {"上颌骨", "上颌"}, {"下颌骨", "下颌"},
        {"听骨", "听小骨"}, {"硬脑膜"}, {"肋骨"}, {"锁骨"}, {"肩胛骨"},
        {"胸腔"}, {"腹腔"}, {"盆腔"},
        {"四肢长骨", "肢体长骨", "肱骨", "桡骨", "尺骨", "股骨", "胫骨", "腓骨"},
        {"肱骨"}, {"桡骨"}, {"尺骨"}, {"股骨"}, {"胫骨"}, {"腓骨"},
        {"颈椎"}, {"胸椎"}, {"腰椎"}, {"肝脏", "肝"}, {"脾脏", "脾"}, {"肾脏", "肾"}};
    return sites;
}

const Strings& skullBaseSites() {
    static const Strings sites = {"颅底", "颅骨底部", "颞骨岩部", "前颅窝", "中颅窝", "后颅窝"};
    return sites;
}

bool semanticSite(const std::string& condition, const std::string& quote) {
    // A single condition needs a coherent statement. Site and injury type
    // from different coordinated injuries cannot establish it together.
    auto mentionsGroup = [&](const std::vector<Strings>& groups) {
        return std::any_of(groups.begin(), groups.end(), [&](const Strings& group) {
            return std::any_of(group.begin(), group.end(), [&](const auto& term) { return contains(condition, term); });
        });
    };
    // A conjunctive injury condition requires every named injury type.
    // Keep alternatives as alternatives and leave unrecognized semantics
    // to the model. A shared site may be omitted in the second statement.
    std::vector<const Strings*> requiredTypes;
    if (hasAny(condition, {"伴", "合并", "并发", "且", "并有", "及"}) &&
        !hasAny(condition, {"或", "不伴", "未伴", "不合并", "未合并", "不及"})) {
        for (const auto& group : injuryTypeGroups())
            if (std::any_of(group.begin(), group.end(), [&](const auto& term) { return contains(condition, term); }))
                requiredTypes.push_back(&group);
    }
    const bool conjunctive = requiredTypes.size() > 1;
    if (conjunctive) {
        if (hasAny(quote, {"。", "；", ";", "\n"})) {
            for (const auto& part : matches(quote, R"([^。；;\n]+)"))
                if (semanticSite(condition, part.group[0]))
                    return true;
            return false;
        }
        if (hasAny(quote, {"另见", "另有", "分别"}))
            return false;
        for (const auto* group : requiredTypes)
            if (std::none_of(group->begin(), group->end(), [&](const auto& term) { return contains(quote, term); }))
                return false;
        if (hasAny(quote, {",", "，", "、"}) && !hasAny(quote, {"伴", "合并", "并发", "并有", "及"}))
            return false;
        for (const auto& statement : injuryStatements(quote)) {
            bool hasType = false, hasSite = false, compatibleSite = false;
            for (const auto* group : requiredTypes)
                for (const auto& term : *group) hasType |= contains(statement, term);
            for (const auto& group : anatomicalGroups()) {
                bool inStatement = false, inCondition = false;
                for (const auto& term : group) {
                    inStatement |= contains(statement, term);
                    inCondition |= contains(condition, term);
                }
                hasSite |= inStatement;
                compatibleSite |= inStatement && inCondition;
            }
            if (hasType && hasSite && !compatibleSite)
                return false;
        }
    }
    const bool coordinated = hasAny(quote, {"伴", "合并", "另见", "另有", "并见", "同时见", "及", ",", "，", "、", "。", ";", "；", "\n"});
    if (!conjunctive && coordinated && (multipleUnboundInjuries(quote) ||
        (mentionsGroup(anatomicalGroups()) && mentionsGroup(injuryTypeGroups())))) {
        const auto statements = injuryStatements(quote);
        if (statements.size() > 1)
            return std::any_of(statements.begin(), statements.end(), [&](const std::string& statement) {
                return semanticSite(condition, statement);
            });
    }
    // A model's synonym judgment cannot supply a missing explicit severity or
    // fracture qualifier. Other wording can still establish the injury type.
    if (!severityCompatible(condition, quote, true) || !semanticQualifierCompatible(condition, quote))
        return false;
    // Skull injury and intracranial findings do not establish a brain contusion.
    if (hasAny(condition, {"挫(裂)伤", "挫（裂）伤", "挫裂伤"}) &&
        !hasAny(quote, {"挫伤", "挫裂伤", "挫(裂)伤", "挫（裂）伤"}))
        return false;
    // A temporal bone fracture alone does not locate the fracture at the base.
    if (contains(condition, "颅底") && std::none_of(skullBaseSites().begin(), skullBaseSites().end(),
        [&](const auto& site) { return contains(quote, site); }))
        return false;
    if (contains(condition, "一侧") && !hasAny(quote, {"左", "右", "一侧", "单侧", "双侧", "两侧"}))
        return false;
    if (hasAny(condition, {"四肢长骨", "肢体长骨"}) &&
        !hasAny(quote, {"四肢长骨", "肢体长骨", "肱骨", "桡骨", "尺骨", "股骨", "胫骨", "腓骨"}))
        return false;
    if (hasAny(condition, {"双侧", "双眼", "双耳", "双下肢", "双上肢"}) &&
        !hasAny(quote, {"双", "两侧", "两眼", "两耳", "两下肢", "两上肢"}))
        return false;
    for (const auto& group : anatomicalGroups()) {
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
    bool mentionsType = false, matchingType = false;
    for (const auto& group : injuryTypeGroups()) {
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

std::string semanticSiteQuote(const Json& node, const Json& check, const std::string& quote, bool retrievalOnly) {
    // A proposed mapping may retain a retrieval candidate. Repeating it
    // cannot establish an anatomical fact for a grade proof.
    if (!retrievalOnly || !check.contains("siteMapping") || !check.at("siteMapping").is_object() ||
        !hasAny(check.value("relation", std::string{}), {"synonym", "subtype"})) return quote;
    const auto& mapping = check.at("siteMapping");
    const auto source = normalize(mapping.value("source", std::string{}));
    const auto standard = normalize(mapping.value("standard", std::string{}));
    const auto condition = node.value("conditionText", node.value("sourceText", std::string{}));
    if (length16(source) < 2 || length16(source) > 16 || standard.empty() || !contains(condition, standard) ||
        !contains(quote, source) || contains(condition, source) || hasAny(source, {"左", "右", "双", "两", "未", "无", "非"}) ||
        !matches(source, R"([0-9，。；、,;\n])", 1).empty()) return quote;
    bool standardSite = false;
    for (const auto& group : anatomicalGroups())
        for (const auto& site : group) {
            standardSite |= standard == site;
            // An explicitly named anatomical site cannot be relabeled.
            if (contains(quote, site)) return quote;
        }
    for (const auto& group : injuryTypeGroups())
        for (const auto& injury : group)
            if (contains(source, injury)) return quote;
    if (!standardSite) return quote;
    auto result = quote;
    result.replace(result.find(source), source.size(), standard);
    return result;
}

bool semanticRelationSupported(const Json& node, const Json& check, const std::string& quote,
                               const std::string& clinicalContext) {
    const auto relation = check.value("relation", std::string{});
    const auto rationale = normalize(check.value("rationale", std::string{}));
    if (rationale.empty() && relation != "direct")
        return false;
    auto text = node.value("conditionText", node.value("sourceText", std::string{}));
    const auto sourceText = node.value("sourceText", std::string{});
    if (!sourceText.empty() && text == sourceText + "临床事实") text = sourceText;
    // A semantic equivalence must still locate the explicit boundary or both
    // sides of an occurrence relation in the cited text.
    if (const auto at = text.find("超过"); at != std::string::npos) {
        const auto boundary = text.substr(at);
        if (!contains(quote, boundary) && !hasQuantifiedRequirement(text)) return false;
    }
    if (const auto at = text.find("出现"); at != std::string::npos && at > 0) {
        const auto subject = text.substr(0, at);
        const auto located = quote.find(subject);
        if (located == std::string::npos || length16(quote.substr(located + subject.size())) < 2) return false;
    }
    // A positive verdict cannot use a rationale that explicitly denies or
    // leaves unconfirmed the very condition it claims to satisfy.
    if (!hasAny(text, {"无功能障碍", "无活动受限", "未见", "不伴", "无明显"})) {
        const int size = length16(text);
        for (const auto& part : matches(rationale, R"([^，,。；;但\n]+)")) {
            for (const char* prefix : {"非", "不属于", "不符合", "不支持", "不提示", "不等同于",
                                       "不能", "无法确认", "未证实", "未见", "需确认是否"}) {
                const auto at = part.group[0].find(prefix);
                if (at == std::string::npos) continue;
                const auto scope = part.group[0].substr(at + std::string(prefix).size());
                for (int start = 0; start + 4 <= size; ++start)
                    if (contains(scope, slice16(text, start, start + 4))) return false;
            }
        }
    }
    // A performed procedure alone does not establish that this injury
    // required surgery. Locate the indication in the source.
    if (!surgeryNecessitySupported(node.value("conditionText", text), quote))
        return false;
    if (!surgicalInjurySupported(text, quote))
        return false;
    if (requiresInjuryLink(node) || relation == "causal") {
        // A causal word elsewhere in the passage cannot establish the
        // relationship of the quoted finding to the injury.
        if (!localCausalSupport(quote, clinicalContext, requiresInjuryLink(node)))
            return false;
        if (relation == "causal") {
            auto finding = normalize(text);
            for (const std::string qualifier : {"外伤性", "创伤性"})
                if (finding.rfind(qualifier, 0) == 0 &&
                    traumaCausationSupported(quote, clinicalContext, text))
                    finding.erase(0, qualifier.size());
            if (!finding.empty() && contains(quote, finding)) return true;
            if (node.contains("factMatch"))
                for (const char* key : {"values", "valueIncludes", "evidenceAliases"})
                    if (anyPhrase(node.at("factMatch"), key, quote)) return true;
            return false;
        }
    }
    if (relation != "direct" && relation != "synonym" && relation != "subtype")
        return false;
    if (!semanticQualifierCompatible(node.value("conditionText", text), quote))
        return false;
    if (hasAny(text, {"无功能障碍", "无明显功能障碍", "无活动受限"}) &&
        (hasAny(quote, {"功能正常", "活动正常", "活动度正常", "功能无异常"}) ||
         !matches(quote, R"((?:未见|未发现|未提示|无明显|无)(?:关节)?(?:功能障碍|功能受损|活动受限|活动障碍))", 1).empty()))
        return true;
    // A proportional requirement can be verified from the explicit finding
    // and the independently calculated fraction.
    if (const auto at = text.find("相当于"); at != std::string::npos && at > 0 &&
        contains(quote, text.substr(0, at)) && hasQuantifiedRequirement(text) &&
        quantifiedSupport(text, quote))
        return true;
    // A numeric requirement still needs its own finding, not merely a
    // matching number elsewhere in the quotation.
    const auto normalizedCondition = normalize(text);
    if (hasQuantifiedRequirement(normalizedCondition) && quantifiedSupport(normalizedCondition, quote)) {
        const auto required = quantities(normalizedCondition);
        if (required.size() == 1 && quantities(quote).size() == 1) {
            auto subject = slice16(normalizedCondition, 0, required.front().start);
            // Separate the measured subject from the threshold expression.
            for (const std::string suffix : {"面积", "减退至", "降低至", "下降至"})
                if (subject.size() >= suffix.size() &&
                    subject.compare(subject.size() - suffix.size(), suffix.size(), suffix) == 0) {
                    subject.erase(subject.size() - suffix.size());
                    break;
                }
            for (const std::string marker : {"≥", "≤", ">", "<", "=", "(", "["}) {
                const auto at = subject.find(marker);
                if (at != std::string::npos) subject.erase(at);
            }
            if (length16(subject) >= 4 && contains(quote, subject)) return true;
            for (const std::string scope : {"一手", "一足", "一眼", "一耳", "一侧"}) {
                if (subject.rfind(scope, 0) != 0) continue;
                const auto rest = subject.substr(scope.size());
                const auto region = scope.substr(std::string("一").size());
                for (const std::string side : {"左", "右"})
                    if (length16(rest) >= 4 && (contains(quote, side + region + rest) ||
                        contains(quote, side + rest))) return true;
            }
        }
    }
    if (!text.empty() && contains(quote, normalize(text)))
        return true;
    // A single-side scope is satisfied by a specifically named side.
    // The remaining finding must be quoted in full.
    for (const std::string scope : {"一手", "一足", "一眼", "一耳", "一侧"}) {
        if (text.rfind(scope, 0) != 0) continue;
        const auto finding = text.substr(scope.size());
        if (length16(finding) < 4) continue;
        for (const std::string side : {"左", "右"}) {
            const auto region = scope.substr(std::string("一").size());
            if (contains(quote, side + finding) || contains(quote, side + region + finding) ||
                contains(quote, side + "侧" + finding)) return true;
        }
    }
    // The existing functional checks distinguish limitation from complete
    // loss. An explicit limitation supports only the generic impairment.
    if (contains(text, "功能障碍") && !hasQuantifiedRequirement(text) &&
        !hasAny(text, {"无功能障碍", "无明显功能障碍", "完全", "重度", "中度", "轻度"})) {
        for (const std::string& finding : {"活动受限", "屈曲受限", "功能下降", "功能减退"}) {
            auto expected = text;
            expected.replace(expected.find("功能障碍"), std::string("功能障碍").size(), finding);
            if (contains(quote, expected)) return true;
        }
    }
    // Reuse the existing tissue-injury verifier when the condition
    // explicitly requires parenchymal injury.
    if ((contains(text, "实质性损伤") || contains(text, "实质损伤")) &&
        qualifierCompatible(text, quote, true)) return true;
    // Severity may be written in parentheses or before the finding.
    // Compare the remaining finding only after verifying the same severity.
    const auto severity = matches(text, "极重度|中重度|轻中度|重度|中度|轻度");
    if (severity.size() == 1 && severityCompatible(text, quote, true)) {
        auto withoutSeverity = [&](std::string value) {
            value = normalize(value);
            const auto terms = matches(value, "极重度|中重度|轻中度|重度|中度|轻度");
            for (const auto& term : terms) {
                const auto at = value.find(term.group[0]);
                if (at != std::string::npos) value.erase(at, term.group[0].size());
            }
            for (const std::string marker : {"()", "（", "）"}) {
                const auto at = value.find(marker);
                if (at != std::string::npos) value.erase(at, marker.size());
            }
            return value;
        };
        const auto finding = withoutSeverity(text);
        for (const auto& local : injuryStatements(quote))
            if (length16(finding) >= 4 && severityCompatible(text, local, true) &&
                contains(withoutSeverity(local), finding)) return true;
    }
    // An explicit causal statement can spell out the traumatic qualifier.
    for (const std::string prefix : {"外伤性", "创伤性"}) {
        if (text.rfind(prefix, 0) != 0 || !traumaCausationSupported(quote, clinicalContext, text)) continue;
        const auto finding = text.substr(prefix.size());
        if (!finding.empty() && contains(quote, finding)) return true;
    }
    // Standards may use a universal location and parenthesized alternatives.
    // Expand that notation before comparing the complete clinical finding.
    auto literal = normalize(text);
    const std::string universal = "身体各部位";
    if (literal.rfind(universal, 0) == 0) literal.erase(0, universal.size());
    for (auto at = literal.find("("); at != std::string::npos; at = literal.find("(", at + 1)) {
        const auto end = literal.find(")", at + 1);
        if (end == std::string::npos) break;
        const auto alternative = literal.substr(at + 1, end - at - 1);
        if (length16(alternative) != 1) continue;
        auto primary = literal;
        primary.erase(at, end - at + 1);
        auto secondary = literal;
        secondary.replace(at, end - at + 1, alternative);
        auto omit = [](std::string value, const std::string& part) {
            for (auto pos = value.find(part); pos != std::string::npos; pos = value.find(part))
                value.erase(pos, part.size());
            return value;
        };
        const auto local = omit(quote, "见");
        if (contains(local, omit(primary, "的")) || contains(local, omit(secondary, "的"))) return true;
    }
    if (contains(text, "颅底")) {
        for (const auto& site : skullBaseSites()) {
            const auto at = quote.find(site);
            if (at == std::string::npos) continue;
            auto canonical = quote;
            canonical.replace(at, site.size(), "颅底");
            if (contains(canonical, normalize(text))) return true;
        }
    }
    // Resolve a named anatomical subtype through the existing site groups.
    // The rest of the condition must still be present verbatim.
    for (const auto& group : anatomicalGroups()) {
        if (group.empty() || !contains(text, group.front())) continue;
        for (size_t i = 1; i < group.size(); ++i) {
            const auto at = quote.find(group[i]);
            if (at == std::string::npos) continue;
            auto canonical = quote;
            canonical.replace(at, group[i].size(), group.front());
            if (contains(canonical, normalize(text))) return true;
        }
    }
    // The existing qualifier verifier also recognizes an explicitly
    // communicating open fracture. Require the same named bone and injury.
    if (contains(text, "开放性") && semanticQualifierCompatible(text, quote)) {
        const auto target = explicitInjurySite(text);
        const auto actual = explicitInjurySite(quote);
        if (target && actual && *target == *actual) {
            auto remainder = text;
            for (const auto& part : Strings{"开放性", target->first, target->second}) {
                const auto at = remainder.find(part);
                if (at != std::string::npos) remainder.erase(at, part.size());
            }
            if (remainder.empty()) return true;
        }
    }
    // A source may add a subsite between an explicitly named injury and
    // its type. Compare the same site/type and retain every condition
    // qualifier within a single clinical statement.
    if (const auto target = explicitInjurySite(text)) {
        for (const auto& part : matches(quote, R"([^,，。；;\n]+)")) {
            const auto& local = part.group[0];
            const auto actual = explicitInjurySite(local);
            if (!actual || *actual != *target || !semanticSite(text, local)) continue;
            auto remainder = text;
            const auto siteAt = remainder.find(target->first);
            if (siteAt == std::string::npos) continue;
            remainder.erase(siteAt, target->first.size());
            bool removedType = false;
            for (const auto& group : injuryTypeGroups()) {
                if (group.empty() || group.front() != target->second) continue;
                for (const auto& term : group) {
                    const auto at = remainder.find(term);
                    if (at == std::string::npos) continue;
                    remainder.erase(at, term.size());
                    removedType = true;
                    break;
                }
            }
            if (removedType && (remainder.empty() || contains(local, remainder))) return true;
        }
    }
    // The catalog's matcher can independently establish an explicitly
    // recognized finding, including its anatomical and clinical qualifiers.
    if (node.contains("factMatch")) {
        Fact finding{};
        finding.field = "clinical_finding";
        finding.value = quote;
        finding.evidence = quote;
        finding.certainty = "reported";
        finding.eligible = true;
        finding.origin = FactOrigin::Model;
        if (matchWords(node.at("factMatch"), finding, text)) return true;
    }
    // Unrecognized relations remain unknown.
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
        if (predicate.value("scope", std::string{}) == "limb_long_bone") {
            const auto counts = matches(quote,
                R"((?:四肢长骨|肢体长骨|肱骨|桡骨|尺骨|股骨|胫骨|腓骨)\s*(?:共|累计)?\s*([0-9]+|[一二两三四五六七八九十]+)\s*处(?:以上)?骨折)", 1);
            if (counts.size() != 1 || passage.text.find(quote) == std::string::npos ||
                hasAny(quote, {"未见", "疑似", "可能", "排除", "既往"})) return {};
            return quantityValue(counts.front().group[1]);
        }
        if (!contains(quote, "骨折") || hasAny(quote, {"约", "左右", "可能", "疑似", "未见", "不超过", "不足", "以上", "以下", "。", "；", ";"}))
            return {};
        const auto counts = matches(quote, R"((?:共计|合计|累计|总计|共)\s*([0-9一二两三四五六七八九十]+)\s*处)");
        if (counts.size() != 1 || passage.text.find(quote) == std::string::npos)
            return {};
        return quantityValue(counts.front().group[1]);
    }
    if (!predicate.contains("evidenceGroups")) {
        const auto field = predicate.at("field").get<std::string>();
        static const std::map<std::string, std::vector<Strings>> countAnchors = {
            {"fractured_rib_count", {{"肋骨"}, {"骨折"}}},
            {"scoped_tooth_loss_count", {{"牙"}, {"脱落", "脱失", "缺失"}}},
            {"scoped_tooth_fracture_count", {{"牙"}, {"折断", "折裂", "牙折"}}},
            {"scoped_pelvic_fracture_count", {{"骨盆"}, {"骨折"}}},
            {"scoped_vertebral_body_fracture_count", {{"椎体"}, {"骨折"}}},
            {"scoped_vertebral_process_fracture_count", {{"横突", "棘突", "椎弓"}, {"骨折"}}},
            {"gcs_score", {{"GCS", "格拉斯哥"}}}};
        const auto count = countAnchors.find(field);
        if (count != countAnchors.end()) {
            for (const auto& group : count->second)
                if (std::none_of(group.begin(), group.end(), [&](const auto& term) { return contains(quote, term); }))
                    return {};
        } else {
        // Without explicit indicator groups, require the clause's own
        // measurement descriptor in the quotation before assigning its field.
            const auto anchors = matches(node.value("sourceText", std::string{}),
                R"(^([^,，。;；0-9]{2,24}?)(?:面积|长度|直径|深度|宽度)\s*[0-9])", 1);
            if (anchors.empty() || !contains(quote, normalize(anchors.front().group[1])))
                return {};
        }
    }
    if (predicate.value("sides", "") == "both" ||
        hasAny(quote, {"约", "余", "左右", "以上", "以下", "不足", "超过", "至", "~", "～", "±", "-", "×",
                       "未", "否认", "排除", "无明显", "疑似", "可能", "考虑", "。", "；", ";", "另见", "另有", "分别"}) ||
        (contains(quote, "左") && contains(quote, "右")))
        return {};
    auto readings = matches(quote, R"((?<![0-9.第零〇一二两三四五六七八九十])([0-9]{1,6}(?:\.[0-9]{1,4})?|[一二两三四五六七八九十]+)\s*(平方厘米|平方毫米|cm2|mm2|厘米|毫米|cm|mm|%|％|°|枚|根|节|处|分)(?![A-Za-z0-9]))");
    const auto pos = passage.text.find(quote);
    if (readings.size() != 1 || pos == std::string::npos)
        return {};
    const auto surrounding = slice16(passage.text, std::max(0, length16(passage.text.substr(0, pos)) - 4),
                                     std::min(length16(passage.text), length16(passage.text.substr(0, pos + quote.size())) + 4));
    if (hasAny(surrounding, {"约", "左右", "以上", "以下", "不足", "超过", "至", "~", "～", "±", "×"}))
        return {};
    double value = quantityValue(readings[0].group[1]);
    auto unit = readings[0].group[2];
    if (unit == "毫米" || unit == "mm") { value /= 10; unit = "cm"; }
    if (unit == "厘米") unit = "cm";
    if (unit == "平方毫米" || unit == "mm2") { value /= 100; unit = "cm2"; }
    if (unit == "平方厘米") unit = "cm2";
    if (unit == "％") unit = "%";
    const auto field = predicate.at("field").get<std::string>();
    if (!measurementDescriptor(field, quote))
        return {};
    if (field == "gcs_score" && (value < 3 || value > 15))
        return {};
    if (node.value("ageAdjustment", "") == "injury_standard_6_18" && contains(field, "wound_length")) {
        const auto start = length16(passage.text.substr(0, pos));
        const auto end = start + length16(quote);
        if (surgicalWound(slice16(passage.text, std::max(0, start - 20), std::min(length16(passage.text), end + 20))))
            return {};
    }
    if ((contains(field, "length") && !hasAny(quote, {"长", "长度"})) ||
        (contains(field, "width") && !contains(quote, "宽")) ||
        (contains(field, "angulation") && !contains(quote, "成角")) ||
        (field.rfind("aggregate_", 0) == 0 &&
         !hasAny(quote, {"累计", "合计", "总长", "共长", "总面积"})))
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

bool measurementCanExclude(const Json& predicate) {
    const auto field = predicate.value("field", std::string{});
    return !field.empty() && !predicate.contains("distinctMinimum") && field != "joint_function_loss_percent" &&
           field != "fracture_site_count" && field != "fractured_rib_count" && field.rfind("scoped_", 0) != 0;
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
    const auto text = node.value("conditionText", node.value("sourceText", std::string{}));
    return !lockedCondition(node) && std::any_of(passages.begin(), passages.end(), [&](const Match& part) {
        return semanticSite(text, part.group[0]);
    });
}
} // namespace

bool clauseEvidenceSiteCompatible(const std::string& clause, const std::string& quote) {
    if (clause.empty() || quote.empty()) return false;
    // A full opaque clause may contain alternatives for different injuries.
    // Apply the same site checks used for ordinary model evidence to each
    // alternative, without treating compatibility as proof of the clause.
    for (const auto& part : matches(clause, R"([^；;。或]+)"))
        if (semanticSite(part.group[0], quote)) return true;
    return false;
}

bool literalAliasComplete(const Json& node, const std::string& alias) {
    const auto condition = node.value("conditionText", node.value("sourceText", std::string{}));
    if (length16(alias) < 4 || hasQuantifiedRequirement(condition) || requiresInjuryLink(node) ||
        hasAny(condition, {"外伤性", "创伤性", "致", "由", "因"}) ||
        !qualifierCompatible(condition, alias, true) || !semanticSite(condition, alias))
        return false;
    for (const auto& group : injuryTypeGroups()) {
        const auto mentions = [&](const std::string& text) {
            return std::any_of(group.begin(), group.end(), [&](const auto& term) { return contains(text, term); });
        };
        if (mentions(condition) && mentions(alias))
            return true;
    }
    return false;
}

std::optional<std::pair<std::string, std::string>> explicitInjurySite(const std::string& finding) {
    if (hasAny(finding, {",", "，", "、", "。", ";", "；", "伴", "合并", "另", "及", "双侧", "左右",
                         "非", "未", "疑", "可能", "考虑", "待", "排除", "既往", "陈旧"}) ||
        (contains(finding, "左") && contains(finding, "右")))
        return {};
    std::set<std::string> sites, types;
    std::string typeTerm;
    for (const auto& group : anatomicalGroups())
        for (const auto& term : group)
            if (contains(finding, term))
                sites.insert(term);
    // Regional descriptions can localize a skin injury without implying
    // involvement of the underlying joint or organ.
    for (const std::string term : {"头皮", "面部", "颈部", "胸部", "腹部", "肩部", "肘部",
                                   "腕部", "腕掌侧", "腕背侧", "手掌", "大腿", "小腿", "足背", "膝部", "踝部"})
        if (contains(finding, term))
            sites.insert(term);
    for (auto it = sites.begin(); it != sites.end();) {
        const bool nested = std::any_of(sites.begin(), sites.end(), [&](const auto& other) {
            return other != *it && contains(other, *it);
        });
        if (nested) it = sites.erase(it);
        else ++it;
    }
    for (const auto& group : injuryTypeGroups())
        for (const auto& term : group)
            if (contains(finding, term)) {
                types.insert(group.front());
                typeTerm = term;
            }
    if (types.empty())
        for (const std::string term : {"挫裂伤", "创口", "伤口", "裂伤"})
            if (contains(finding, term)) {
                types.insert(term == "伤口" ? "创口" : term);
                typeTerm = term;
                break;
            }
    if (sites.size() != 1 || types.size() != 1)
        return {};
    const auto siteAt = finding.find(*sites.begin()), typeAt = finding.find(typeTerm);
    if (finding.find(*sites.begin(), siteAt + sites.begin()->size()) != std::string::npos ||
        finding.find(typeTerm, typeAt + typeTerm.size()) != std::string::npos ||
        siteAt >= typeAt || length16(finding.substr(siteAt, typeAt - siteAt)) > 16)
        return {};
    return std::make_pair(*sites.begin(), *types.begin());
}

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
    std::map<QueryKey, std::vector<size_t>> queries;
    std::map<std::string, std::map<size_t, double>> injuryVotes;
    auto addQuery = [&](const std::string& text, size_t limit, double weight,
                        const std::vector<Fact>& facts = std::vector<Fact>{}, const std::string& injury = "") {
        if (text.empty())
            return;
        Strings signature;
        for (const auto& fact : facts)
            signature.push_back(fact.id.empty() ? fact.field + ":" + fact.evidence + ":" + fact.value.dump() : fact.id);
        const QueryKey key{text, limit, signature};
        auto [entry, inserted] = queries.try_emplace(key);
        if (inserted)
            entry->second = standard.searchEvidence(text, limit, facts);
        const auto& hits = entry->second;
        for (size_t rank = 0; rank < hits.size(); ++rank) {
            const double vote = weight / (1.0 + rank);
            if (injury.empty())
                scores[hits[rank]] += vote;
            else
                injuryVotes[injury][hits[rank]] = std::max(injuryVotes[injury][hits[rank]], vote);
        }
    };
    std::string whole;
    std::set<std::string> uniquePassages;
    for (const auto& passage : material.passages) {
        if (!material.inScope(passage))
            continue;
        // Repeated copies of the same report do not add retrieval votes.
        if (uniquePassages.insert(passage.text).second) {
            whole += passage.text + "\n";
            std::set<std::string> entities;
            for (const auto& fact : evidence.facts)
                if (!fact.injuryEntity.empty() && fact.source == passage.source && !fact.evidence.empty() &&
                    contains(passage.text, fact.evidence))
                    entities.insert(fact.injuryEntity);
            addQuery(passage.text, 8, 1.0, {}, entities.size() == 1 ? *entities.begin() : "");
        }
    }
    addQuery(whole, 60, 3.0);
    std::string facts;
    std::set<std::string> factQuotes;
    std::map<std::string, std::vector<Fact>> injuries;
    std::set<std::tuple<std::string, std::string, std::string, std::string, std::string, std::string>> indexedFacts;
    for (const auto& fact : evidence.facts)
        if (fact.eligible) {
            // Repeated reports of the same finding must not outweigh a distinct
            // injury. Unresolved events retain their source and quotation.
            const auto event = fact.event.empty() || fact.event.front() == 'U'
                ? fact.source + ":" + fact.evidence : fact.event;
            const auto entity = fact.injuryEntity.empty() ? fact.evidence : fact.injuryEntity;
            const auto value = fact.value.dump() + ":" + fact.unit + ":" + fact.attributes.dump();
            const auto key = std::make_tuple(event, entity, fact.side, fact.field, value, fact.certainty);
            if (!indexedFacts.insert(key).second)
                continue;
            if (!fact.injuryEntity.empty())
                injuries[fact.injuryEntity].push_back(fact);
            if (factQuotes.insert(fact.evidence).second)
                facts += fact.evidence + "\n";
            const auto injury = fact.injuryEntity.empty() ? "quote:" + fact.source + ":" + fact.evidence
                                                          : fact.injuryEntity;
            std::string dimensionQuery = fact.value.is_string() ? fact.value.get<std::string>() : fact.evidence;
            auto dimensions = fact.dimensions();
            dimensions.erase("provenance");
            dimensionQuery += " " + dimensions.dump();
            addQuery(dimensionQuery, 20, 2.5, {fact}, injury);
        } else if (fact.certainty == "excluded" || fact.certainty == "uncertain" || fact.certainty == "conflicted") {
            // Negative and uncertain observations can retrieve relevant clauses.
            // They remain ineligible as proof of a positive condition.
            const auto injury = fact.injuryEntity.empty() ? "quote:" + fact.source + ":" + fact.evidence
                                                          : fact.injuryEntity;
            addQuery(fact.evidence, 12, 0.7, {fact}, injury);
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
        addQuery(query, 20, 4.0, observations, entity);
    }
    addQuery(facts, 40, 2.0);
    // Multiple reports, synonyms and fields of one injury share a retrieval
    // vote. Distinct injuries remain independent channels.
    for (const auto& [injury, votes] : injuryVotes)
        for (const auto& [clause, vote] : votes)
            scores[clause] += vote;
    std::vector<std::pair<size_t, double>> ranked(scores.begin(), scores.end());
    std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
        return a.second > b.second;
    });
    const auto ages = eventAges(evidence);
    Context ctx{evidence, material, ages};
    const auto& clauses = standard.document.at("clauses");
    // Ranking is a retrieval hint. A complete medical proof must remain
    // reachable even when it falls outside every lexical shortlist.
    std::set<size_t> rankedIds;
    std::map<size_t, LeafCache> verifiedCaches;
    for (const auto& entry : ranked) rankedIds.insert(entry.first);
    for (const auto i : standard.structuredCandidates(evidence.facts)) {
        if (rankedIds.count(i)) continue;
        const auto& clause = clauses.at(i);
        const auto& annotation = clause.at("conditionLogic");
        if (annotation.at("annotation") != "explicit") continue;
        LeafCache cache;
        const auto proof = tree(annotation.at("logic"), ctx, clause.at("text").get<std::string>(), &cache);
        if (proof.met == true && std::any_of(proof.proof.begin(), proof.proof.end(),
                                            [](const Fact* fact) { return medicalFact(*fact); })) {
            ranked.emplace_back(i, 0.0);
            verifiedCaches.emplace(i, std::move(cache));
        }
    }
    std::set<size_t> measurementCandidates;
    for (const auto& [anchor, indices] : standard.measurementAnchors)
        if (contains(whole, anchor))
            measurementCandidates.insert(indices.begin(), indices.end());
    std::set<std::string> relevantCategories;
    std::set<size_t> initialCandidates;
    for (const auto& entry : verifiedCaches) initialCandidates.insert(entry.first);
    for (const auto& entry : ranked) {
        if (relevantCategories.insert(clauses[entry.first].at("category").get<std::string>()).second)
            initialCandidates.insert(entry.first);
        if (relevantCategories.size() == 4)
            break;
    }
    // Reserve structured matches for each injury, independently of category.
    for (const auto& [entity, observations] : injuries) {
        (void)entity;
        for (auto hit : standard.searchEvidence("", 8, observations))
            initialCandidates.insert(hit);
    }
    std::set<std::string> medicalWitnesses;
    for (const auto& fact : evidence.facts)
        if (medicalFact(fact)) medicalWitnesses.insert(fact.id);
    // A witness in a disproved branch cannot make a different open branch
    // medically supported. Keep the clause deferred until its path is relevant.
    using PathSupport = std::pair<bool, bool>;
    std::function<PathSupport(const Json&)> verifiedPath = [&](const Json& node) -> PathSupport {
        if (node.contains("children")) {
            const auto op = node.value("op", std::string{});
            if (op == "not") return {true, false};
            bool possible = op == "all" && !node.at("children").empty();
            bool witness = false;
            for (const auto& child : node.at("children")) {
                const auto [open, supported] = verifiedPath(child);
                possible = op == "any" ? possible || open : possible && open;
                witness |= open && supported;
            }
            return {possible, possible && witness};
        }
        const auto state = node.value("state", std::string{});
        const bool possible = !(node.value("locked", false) && state == "contradicted");
        const bool witness = state == "satisfied" && node.contains("factIds") &&
            std::any_of(node.at("factIds").begin(), node.at("factIds").end(), [&](const Json& id) {
                return id.is_string() && medicalWitnesses.count(id.get<std::string>()) != 0;
            });
        return {possible, possible && witness};
    };
    Json rawIds = Json::array(), retainedIds = Json::array(), filtered = Json::array();
    for (const auto& entry : ranked) {
        const auto& clause = clauses[entry.first];
        const auto id = clause.at("id").get<std::string>();
        rawIds.push_back(id);
        const auto& annotation = clause.at("conditionLogic");
        const bool opaque = annotation.at("annotation") != "explicit";
        LeafCache cache;
        if (auto saved = verifiedCaches.find(entry.first); saved != verifiedCaches.end())
            cache = std::move(saved->second);
        if (!opaque && !verifiedCaches.count(entry.first)) {
            const auto check = tree(annotation.at("logic"), ctx, clause.at("text").get<std::string>(), &cache);
            if (check.met == false && !check.proof.empty()) {
                filtered.push_back({{"clauseId", id}, {"reason", "explicit_contradiction"}});
                continue;
            }
        }
        size_t index = 0;
        Json logic;
        if (opaque) {
            logic = {{"op", "condition"}, {"conditionId", id + ":0"}, {"index", 0},
                     {"text", clause.at("text")}, {"state", "unknown"}, {"executionState", "semantic_pending"}, {"locked", true},
                     {"factIds", Json::array()}};
        } else {
            logic = modelLogic(annotation.at("logic"), ctx, index, &cache, id);
        }
        Json candidate = {{"clauseId", id}, {"grade", clause.at("grade")},
                          {"category", clause.at("category")}, {"text", clause.at("text")},
                          {"reviewOnly", opaque}, {"logic", logic}};
        // This is a batching hint only. It never establishes an injury
        // relationship or removes a candidate from the global comparison.
        double bestInjuryVote = 0;
        std::string retrievalInjury;
        for (const auto& [entity, votes] : injuryVotes) {
            auto vote = votes.find(entry.first);
            if (!injuries.count(entity) || vote == votes.end())
                continue;
            if (vote->second > bestInjuryVote) {
                bestInjuryVote = vote->second;
                retrievalInjury = entity;
            } else if (vote->second == bestInjuryVote)
                retrievalInjury.clear();
        }
        if (!retrievalInjury.empty())
            candidate["retrievalInjuryId"] = retrievalInjury;
        // Age and dates alone do not establish a relevant injury. Keep those
        // candidates available for grade-sensitive expansion as well.
        if (!initialCandidates.count(entry.first) && !verifiedPath(logic).second &&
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

namespace {
// Locate source-backed negative examinations without changing the evidence set.
Strings sourceExclusions(const Material& material, const Evidence& evidence) {
    static const std::string pattern = R"((?:未见|未发现|未提示|未查见|未检出|否认|排除|不存在|没有|无明显|无(?!名))([^,。！？;、\n]{1,80}))";
    Strings result;
    auto trial = evidence;
    for (const auto& passage : material.passages) {
        if (passage.source != "description" || !material.inScope(passage)) continue;
        for (const auto& match : matches(passage.text, pattern))
            if (!recordSemanticQuote(trial, material, match.group[0], passage.id(), nullptr, false, true).empty())
                appendUnique(result, match.group[0]);
    }
    return result;
}

bool negativeMatches(const Json& node, const std::string& quote) {
    if (node.value("op", std::string{}) == "not") return false;
    if (node.contains("children"))
        return std::any_of(node.at("children").begin(), node.at("children").end(),
                           [&](const Json& child) { return negativeMatches(child, quote); });
    const auto text = node.value("conditionText", node.value("sourceText", node.value("text", std::string{})));
    if (text.empty() || !semanticSite(text, quote)) return false;
    if (length16(text) >= 3 && explicitNegation(Json{{"values", Json::array({text})}}, quote)) return true;
    const auto sourceText = node.value("sourceText", text);
    if (length16(sourceText) >= 4 && contains(text, sourceText) &&
        explicitNegation(Json{{"values", Json::array({sourceText})}}, quote)) return true;
    const bool siteAnchored = std::any_of(anatomicalGroups().begin(), anatomicalGroups().end(), [&](const Strings& group) {
        const auto mentions = [&](const std::string& value) {
            return std::any_of(group.begin(), group.end(), [&](const auto& site) { return contains(value, site); });
        };
        return mentions(text) && mentions(quote);
    });
    if (!siteAnchored) return false;
    if (node.contains("factMatch")) {
        const auto& spec = node.at("factMatch");
        for (const char* key : {"values", "valueIncludes", "evidenceAliases"}) {
            if (!spec.contains(key)) continue;
            for (const auto& term : spec.at(key))
                if (term.is_string() && length16(term.get<std::string>()) >= 4 &&
                    contains(text, term.get<std::string>()) &&
                    explicitNegation(Json{{"values", Json::array({term})}}, quote)) return true;
        }
    }
    const auto key = node.contains("predicate") ? "predicate" : "measurementPredicate";
    if (!node.contains(key)) return false;
    const auto& predicate = node.at(key);
    if (!predicate.contains("evidenceGroups") || !predicate.contains("value") ||
        !predicate.at("value").is_number() || predicate.at("value").get<double>() <= 0 ||
        !hasAny(predicate.value("operator", std::string{}), {"gte", "gt"})) return false;
    const auto& groups = predicate.at("evidenceGroups");
    return groups.size() >= 2 && std::all_of(groups.begin(), groups.end(), [&](const Json& group) {
        return group.is_array() && std::any_of(group.begin(), group.end(), [&](const Json& term) {
            return term.is_string() && contains(quote, normalize(term.get<std::string>()));
        });
    });
}
} // namespace

Json sourceExclusionCandidates(const Catalog& standard, const Material& material, const Evidence& evidence) {
    Json result = Json::array();
    const auto negatives = sourceExclusions(material, evidence);
    if (negatives.empty()) return result;
    const auto ages = eventAges(evidence);
    const Context ctx{evidence, material, ages};
    for (const auto& clause : standard.document.at("clauses")) {
        const auto& annotation = clause.at("conditionLogic");
        if (annotation.at("annotation") != "explicit" ||
            std::none_of(negatives.begin(), negatives.end(), [&](const auto& quote) {
                return negativeMatches(annotation.at("logic"), quote);
            })) continue;
        const auto id = clause.at("id").get<std::string>();
        size_t index = 0;
        auto logic = modelLogic(annotation.at("logic"), ctx, index, nullptr, id);
        result.push_back({{"clauseId", id}, {"grade", clause.at("grade")}, {"category", clause.at("category")},
                          {"text", clause.at("text")}, {"reviewOnly", false}, {"sourceExclusionCandidate", true},
                          {"logic", std::move(logic)}});
    }
    return result;
}

Json exclusionScope(const Json& candidates, const Json& checks, const Evidence* evidence,
                    const Material* material) {
    Json scoped = Json::array();
    if (!checks.is_array())
        return scoped;
    std::map<std::string, size_t> owners;
    std::set<size_t> selected;
    // Track completeness and medical support on the same proof path.
    using ProofState = std::pair<bool, bool>;
    std::function<ProofState(const Json&)> proven = [&](const Json& node) -> ProofState {
        if (node.contains("children")) {
            const auto& children = node.at("children");
            const bool any = node.at("op") == "any";
            bool complete = !any && !children.empty(), medical = false;
            for (const auto& child : children) {
                const auto [childComplete, childMedical] = proven(child);
                complete = any ? complete || childComplete : complete && childComplete;
                medical |= childMedical;
            }
            return {complete, complete && medical};
        }
        const bool complete = node.value("locked", false) && node.value("state", "") == "satisfied" &&
                              node.contains("factIds") && !node.at("factIds").empty();
        if (!complete) return {false, false};
        if (!evidence) return {true, true};
        for (const auto& id : node.at("factIds"))
            for (const auto& fact : evidence->facts)
                if (fact.id == id && medicalFact(fact)) return {true, true};
        return {true, false};
    };
    std::function<bool(const Json&)> supported = [&](const Json& node) {
        if (node.contains("children"))
            return std::any_of(node.at("children").begin(), node.at("children").end(), supported);
        const auto state = node.value("state", "");
        if (!node.value("locked", false) || (state != "satisfied" && state != "contradicted") ||
            !node.contains("factIds") || node.at("factIds").empty()) return false;
        if (!evidence) return true;
        return std::any_of(node.at("factIds").begin(), node.at("factIds").end(), [&](const Json& id) {
            return std::any_of(evidence->facts.begin(), evidence->facts.end(), [&](const Fact& fact) {
                const bool negativeMedical = state == "contradicted" && fact.certainty == "excluded" &&
                    !fact.evidence.empty() && fact.field != "other" && fact.field != "prior_injury" &&
                    fact.field != "injury_date" && fact.field != "assessment_date" && fact.field.rfind("age_at_", 0) != 0 &&
                    negativeMatches(node, fact.evidence);
                const bool positiveMedical = medicalFact(fact) &&
                    (state == "satisfied" || (state == "contradicted" && fact.number && !fact.injuryEntity.empty()));
                return fact.id == id && (positiveMedical || negativeMedical);
            });
        });
    };
    const bool hasPositiveMedical = !material || !evidence ||
        std::any_of(evidence->facts.begin(), evidence->facts.end(), [](const Fact& fact) {
            return medicalFact(fact) && !fact.evidence.empty();
        });
    for (size_t i = 0; i < candidates.size(); ++i) {
        const auto& logic = candidates[i].at("logic");
        // Age and event dates can satisfy many unrelated clauses. They do not
        // establish an injury that must be excluded from the negative result.
        if (proven(logic).second)
            return scoped;
        // A partially supported alternative remains relevant even if the model
        // omitted it from its proposed exclusions.
        if (hasPositiveMedical && supported(logic))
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
    // Without a positive injury entity, explicit negative findings can
    // initiate review of anatomically relevant clauses. This is retrieval
    // only. confirmExclusions still requires a complete scoped proof.
    if (!material && selected.empty() && checks.empty() && evidence)
        for (size_t i = 0; i < candidates.size(); ++i)
            for (const auto& fact : evidence->facts)
                if (fact.certainty == "excluded" && fact.source == "description" &&
                    !fact.evidence.empty() &&
                    clauseEvidenceSiteCompatible(candidates[i].value("text", std::string{}), fact.evidence)) {
                    selected.insert(i);
                    break;
                }
    // Compact model trees omit the catalog's clinical matchers. Use the
    // catalog-derived scope marker for them; raw trees can be checked directly.
    if (material && evidence) {
        for (size_t i = 0; i < candidates.size(); ++i)
            if (candidates[i].value("sourceExclusionCandidate", false)) selected.insert(i);
        const auto negatives = sourceExclusions(*material, *evidence);
        for (size_t i = 0; i < candidates.size(); ++i) {
            std::function<bool(const Json&)> hasMatcher = [&](const Json& node) {
                if (node.contains("factMatch") || node.contains("predicate")) return true;
                return node.contains("children") && std::any_of(node.at("children").begin(),
                                                               node.at("children").end(), hasMatcher);
            };
            const auto& logic = candidates[i].at("logic");
            if (hasMatcher(logic) && std::any_of(negatives.begin(), negatives.end(), [&](const auto& quote) {
                    return negativeMatches(logic, quote);
                })) selected.insert(i);
        }
    }
    for (auto i : selected)
        scoped.push_back(candidates[i]);
    return scoped;
}

bool confirmExclusions(const Material& material, const Json& candidates, const Json& checks, const Evidence* evidence,
                       bool globalCoverage, Json* validation, Strings* proofQuotes) {
    Json leafFailures = Json::array();
    auto fail = [&](const char* reason, const std::string& clause = {}) {
        if (validation) {
            Json detail = {{"reason", reason}, {"clauseId", clause}};
            if (!leafFailures.empty()) detail["conditions"] = leafFailures;
            validation->push_back(std::move(detail));
        }
        return false;
    };
    auto failLeaf = [&](const Json& node, const char* reason) {
        if (validation)
            leafFailures.push_back({{"conditionId", node.value("conditionId", std::string{})}, {"reason", reason},
                {"conditionState", node.value("state", std::string("unknown"))},
                {"factIds", node.value("factIds", Json::array())}});
        return false;
    };
    if (candidates.empty() || !checks.is_array())
        return fail("empty_exclusion_scope");
    std::map<std::string, std::vector<Json>> verdicts;
    for (const auto& check : checks) {
        if (!check.is_object() || !check.contains("conditionId") || !check["conditionId"].is_string())
            return fail("invalid_exclusion_check");
        auto& group = verdicts[check.at("conditionId").get<std::string>()];
        // Different quotations may support the same verdict. Opposing
        // verdicts still require review.
        if (!group.empty() && (group.front().value("status", "") != check.value("status", "") ||
                               group.front().value("relation", "") != check.value("relation", "")))
            return fail("conflicting_exclusion_checks");
        if (std::find(group.begin(), group.end(), check) == group.end())
            group.push_back(check);
    }
    std::vector<const Fact*> negativeFacts;
    Strings quotes;
    auto recordFacts = [&](const Json& ids) {
        if (evidence)
            for (const auto& id : ids)
                for (const auto& fact : evidence->facts)
                    if (fact.id == id) {
                        negativeFacts.push_back(&fact);
                        appendUnique(quotes, fact.evidence);
                    }
    };
    std::function<bool(const Json&)> excluded = [&](const Json& node) {
        const auto op = node.at("op").get<std::string>();
        if (op == "all" || op == "any") {
            const auto& children = node.at("children");
            const auto start = negativeFacts.size();
            const auto quoteStart = quotes.size();
            if (op == "all") {
                for (const auto& child : children) {
                    if (excluded(child)) return true;
                    negativeFacts.resize(start);
                    quotes.resize(quoteStart);
                }
                return false;
            }
            for (const auto& child : children)
                if (!excluded(child)) {
                    negativeFacts.resize(start);
                    quotes.resize(quoteStart);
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
            return failLeaf(node, "condition_id_missing");
        auto found = verdicts.find(node.at("conditionId").get<std::string>());
        if (found == verdicts.end())
            return failLeaf(node, "exclusion_check_missing");
        auto checkEvidence = [&](const Json& check) {
            const auto conditionText = node.value("text", std::string{});
            const auto quote = normalize(check.value("quote", std::string{}));
            // A measured counterexample is useful only for the same identified
            // injury and event. Recheck the target threshold and source here.
            if (evidence && node.contains("measurementPredicate") && check.value("status", "") == "contradicted" &&
                check.value("relation", "") == "contradiction" && !check.value("rationale", std::string{}).empty()) {
                const auto& predicate = node.at("measurementPredicate");
                Json targetNode = {{"predicate", predicate}, {"sourceText", conditionText}};
                if (node.contains("measurementAgeAdjustment")) targetNode["ageAdjustment"] = node.at("measurementAgeAdjustment");
                const auto passageId = check.value("passageId", std::string{});
                const auto passage = std::find_if(material.passages.begin(), material.passages.end(), [&](const Passage& p) {
                    return p.id() == passageId && p.source == "description" && material.inScope(p) && contains(p.text, quote);
                });
                if (measurementCanExclude(predicate) && passage != material.passages.end()) {
                    const auto reading = quotedMeasurement(targetNode, quote, *passage, evidence->facts);
                    const auto ages = eventAges(*evidence);
                    const auto disputed = disputedFactIds(*evidence);
                    for (const auto& fact : evidence->facts) {
                        if (!reading || !fact.eligible || !fact.number || fact.injuryEntity.empty() || fact.event.empty() ||
                            fact.event.front() == 'U' || disputed.count(fact.id) || !contains(fact.evidence, quote) ||
                            !compare(*fact.number, "eq", *reading) || !fitsMeasurement(predicate, fact, evidence->facts) ||
                            !std::any_of(fact.refs.begin(), fact.refs.end(), [&](const Json& ref) {
                                return ref.value("passageId", std::string{}) == passageId;
                            })) continue;
                        const auto age = ages.find(fact.event);
                        if (targetNode.contains("ageAdjustment") && (age == ages.end() || !age->second.injury)) continue;
                        const auto limit = threshold(targetNode, age == ages.end() ? EventAges{} : age->second);
                        if (!limit || compare(*reading, predicate.at("operator"), *limit)) continue;
                        const bool conflict = std::any_of(evidence->facts.begin(), evidence->facts.end(), [&](const Fact& other) {
                            return other.eligible && other.injuryEntity == fact.injuryEntity && other.event == fact.event &&
                                   (other.side.empty() || fact.side.empty() || other.side == fact.side) &&
                                   fitsMeasurement(predicate, other, evidence->facts) &&
                                   compare(*other.number, predicate.at("operator"), *limit);
                        });
                        if (conflict) continue;
                        negativeFacts.push_back(&fact);
                        appendUnique(quotes, fact.evidence);
                        return true;
                    }
                }
            }
            const std::string negativePattern = R"((?:未见|未发现|未提示|未查见|未检出|否认|排除|不存在|没有|无明显|无(?!名))([^,。！？;、\n]{1,80}))";
            const auto negatives = matches(quote, negativePattern);
            if (!matches(conditionText, negativePattern, 1).empty())
                return failLeaf(node, "negative_condition_not_excluded");
            // A directly quoted negative finding can be labeled direct by
            // the model. Its polarity is established from the source below.
            // A condition that itself requires absence cannot use this path.
            const bool directNegative = check.value("relation", "") == "direct" &&
                check.value("status", "") == "satisfied" && !negatives.empty() &&
                !hasAny(conditionText, {"无", "未见", "未发现", "未出现", "未发生", "没有", "不伴", "不合并"});
            if ((!directNegative && (check.value("status", "") != "contradicted" ||
                                    check.value("relation", "") != "contradiction")) ||
                check.value("rationale", std::string{}).empty())
                return failLeaf(node, "contradiction_not_confirmed");
            // An unknown numeric predicate can still be excluded by an
            // explicit source-backed absence of its prerequisite finding.
            // A verified positive or conflicting predicate remains protected.
            const auto state = node.value("state", std::string{});
            if (node.value("locked", false) && state != "contradicted" && state != "unknown")
                return failLeaf(node, "objective_condition_not_contradicted");
            const auto passage = check.value("passageId", std::string{});
            const bool grounded = !quote.empty() && std::any_of(material.passages.begin(), material.passages.end(), [&](const Passage& p) {
                // Image transcription is pending verification against the
                // original and cannot establish a grade or its exclusion.
                if (p.id() != passage || p.source != "description" || !material.inScope(p))
                    return false;
                const auto at = p.text.find(quote);
                if (at == std::string::npos)
                    return false;
                const auto start = length16(p.text.substr(0, at));
                const auto context = quotedClause(p.text, {{quote}, start, start + length16(quote)}).group[0];
                bool siteSupported = false;
                for (const auto& part : negatives) {
                    auto conditionFinding = normalize(conditionText);
                    auto negativeFinding = normalize(part.group[1]);
                    // Remove shared anatomy before comparing the finding.
                    // Site agreement alone cannot negate a clinical condition.
                    Strings sites;
                    for (const auto& group : anatomicalGroups()) {
                        const auto mentions = [&](const std::string& text) {
                            return std::any_of(group.begin(), group.end(), [&](const auto& site) { return contains(text, site); });
                        };
                        if (mentions(conditionFinding) && mentions(negativeFinding))
                            sites.insert(sites.end(), group.begin(), group.end());
                    }
                    std::sort(sites.begin(), sites.end(), [](const auto& a, const auto& b) { return a.size() > b.size(); });
                    for (const auto& site : sites)
                        for (auto* value : {&conditionFinding, &negativeFinding})
                            for (auto at = value->find(site); at != std::string::npos; at = value->find(site))
                                value->erase(at, site.size());
                    for (const std::string side : {"左侧", "右侧", "双侧", "两侧", "左", "右"})
                        for (auto* value : {&conditionFinding, &negativeFinding})
                            for (auto at = value->find(side); at != std::string::npos; at = value->find(side))
                                value->erase(at, side.size());
                    bool findingSupported = length16(negativeFinding) >= 2 && contains(conditionFinding, negativeFinding);
                    if (!findingSupported)
                        for (const auto& group : injuryTypeGroups())
                            if (std::find(group.begin(), group.end(), negativeFinding) != group.end())
                                for (const auto& term : group) findingSupported |= contains(conditionFinding, term);
                    // A conjunctive condition can be excluded by its absent
                    // component when the quote also names the shared injury.
                    if (!findingSupported && hasAny(conditionText, {"伴", "合并", "并发", "且", "并有"}) &&
                        !hasAny(conditionText, {"或", "不伴", "未伴", "不合并", "未合并"}))
                        for (const auto& group : injuryTypeGroups())
                            for (const auto& term : group)
                                if (negativeFinding.rfind(term, 0) == 0 && contains(conditionFinding, term)) {
                                    const auto component = negativeFinding.substr(term.size());
                                    findingSupported |= length16(component) >= 2 && contains(conditionFinding, component);
                                }
                    if (!findingSupported) continue;
                    if (semanticSite(conditionText, part.group[0])) { siteSupported = true; break; }
                    const auto pos = context.find(part.group[0]);
                    if (pos == std::string::npos) continue;
                    const auto prefix = context.substr(0, pos);
                    // A site can immediately precede the negative statement
                    // ("右膝关节未见骨折"). Never borrow a site from an earlier
                    // injury or another clause.
                    for (const auto& group : anatomicalGroups())
                        for (const auto& site : group) {
                            if (site.empty() || prefix.size() < site.size() ||
                                prefix.compare(prefix.size() - site.size(), site.size(), site) != 0) continue;
                            auto scoped = site;
                            const auto before = prefix.substr(0, prefix.size() - site.size());
                            for (const std::string side : {"双侧", "两侧", "左侧", "右侧", "左", "右"})
                                if (before.size() >= side.size() && before.compare(before.size() - side.size(), side.size(), side) == 0) {
                                    scoped = side + scoped;
                                    break;
                                }
                            siteSupported |= semanticSite(conditionText, scoped + part.group[0]);
                        }
                }
                if (!siteSupported) return false;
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
            if (grounded) appendUnique(quotes, check.value("quote", std::string{}));
            return grounded || failLeaf(node, "negative_quote_or_context_unconfirmed");
        };
        const auto failuresBefore = leafFailures.size();
        bool supported = false;
        for (const auto& check : found->second)
            supported |= checkEvidence(check);
        if (supported && validation)
            while (leafFailures.size() > failuresBefore) leafFailures.erase(leafFailures.end() - 1);
        return supported;
    };
    std::set<std::string> coveredEntities;
    bool positiveInjuryCovered = false;
    std::set<std::string> coveredPositiveFacts;
    for (const auto& candidate : candidates) {
        negativeFacts.clear();
        leafFailures = Json::array();
        if (candidate.value("reviewOnly", false) || !excluded(candidate.at("logic")))
            return fail("condition_not_excluded", candidate.value("clauseId", std::string{}));
        if (!evidence)
            continue;
        std::vector<const Fact*> positiveFacts;
        std::function<void(const Json&)> positives = [&](const Json& node) {
            if (node.contains("children")) {
                for (const auto& child : node.at("children")) positives(child);
            } else if (node.value("state", "") == "satisfied" && node.contains("factIds")) {
                for (const auto& id : node.at("factIds"))
                    for (const auto& fact : evidence->facts)
                        if (fact.id == id && fact.eligible && !eventFact(&fact) && fact.field != "assessment_date")
                            positiveFacts.push_back(&fact);
            }
        };
        positives(candidate.at("logic"));
        for (const auto* positive : positiveFacts) {
            const bool linked = std::any_of(negativeFacts.begin(), negativeFacts.end(), [&](const Fact* negative) {
                return sameOrigin({Check{true, {positive}}, Check{true, {negative}}}, false, false,
                                  candidate.value("text", std::string{}));
            });
            if (!linked)
                return fail("exclusion_not_linked_to_supported_injury", candidate.value("clauseId", std::string{}));
            coveredPositiveFacts.insert(positive->id);
            if (!positive->injuryEntity.empty()) coveredEntities.insert(positive->injuryEntity);
            positiveInjuryCovered |= !positive->injuryEntity.empty() || positive->field == "injury_type" ||
                explicitInjurySite(positive->evidence).has_value();
        }
        for (const auto* negative : negativeFacts) {
            if (negative->injuryEntity.empty()) continue;
            coveredEntities.insert(negative->injuryEntity);
            // An explicit negative may be linked to an injury even when the
            // candidate has no satisfied leaf for that injury.
            for (const auto& fact : evidence->facts)
                if (medicalFact(fact) && !fact.evidence.empty() && fact.injuryEntity == negative->injuryEntity) {
                    positiveInjuryCovered = true;
                    coveredPositiveFacts.insert(fact.id);
                }
        }
    }
    if (globalCoverage) {
        // A whole-case negative cannot cover a report whose transcription
        // still requires verification against the original image.
        if (std::any_of(material.passages.begin(), material.passages.end(), [&](const Passage& p) {
                return p.source != "description" && material.inScope(p) && !p.text.empty();
            }))
            return fail("unverified_image_coverage");
        // Without an identified injury, require a source-backed statement
        // covering injuries across the case. The wording of an examination
        // can vary, but a local normal finding cannot establish that scope.
        if (!positiveInjuryCovered) {
            bool wholeExamination = false;
            if (evidence) {
                auto trial = *evidence;
                for (const auto& passage : material.passages) {
                    if (passage.source != "description" || !material.inScope(passage)) continue;
                    for (const auto& match : matches(passage.text, R"([^,，。;；\n]+)")) {
                        const auto& statement = match.group[0];
                        const bool universal = hasAny(statement, {"全身", "周身", "遍身", "各部位", "所有部位", "任何部位", "任何外伤", "任何损伤"});
                        const bool injuryScope = !matches(statement,
                            R"((?:未见|未发现|未提示|无明显|没有|无)(?:明显|任何)?(?:外伤|损伤|创伤))", 1).empty();
                        const bool exception = hasAny(statement, {"除外", "以外", "除外伤", "其他部位", "其余部位"});
                        if (universal && injuryScope && !exception &&
                            !recordSemanticQuote(trial, material, statement, passage.id(), nullptr, false, true).empty()) {
                            wholeExamination = true;
                            appendUnique(quotes, statement);
                        }
                    }
                }
            }
            if (!wholeExamination) return fail("whole_case_examination_unconfirmed");
        }
        // A validated negative examination can cover a condition even
        // when no positive injury entity exists. The checks above have
        // already verified the source, finding, site and polarity for every
        // excluded candidate. Uncovered positive injuries still block below.
        if (!evidence || quotes.empty())
            return fail("no_verified_exclusion");
        for (const auto& fact : evidence->facts) {
            if (!fact.eligible || fact.certainty == "excluded" || fact.certainty == "uncertain" ||
                fact.certainty == "conflicted" || eventFact(&fact) || fact.field == "assessment_date" ||
                (!material.selectedEvent.empty() && !fact.event.empty() &&
                                  fact.event.front() != 'U' && fact.event != material.selectedEvent))
                continue;
            if (!fact.injuryEntity.empty() && !coveredEntities.count(fact.injuryEntity))
                return fail("uncovered_injury");
            if (fact.field == "injury_type" && fact.injuryEntity.empty() && !coveredPositiveFacts.count(fact.id)) {
                const bool linked = std::any_of(evidence->facts.begin(), evidence->facts.end(), [&](const Fact& other) {
                    return other.eligible && !other.injuryEntity.empty() && coveredEntities.count(other.injuryEntity) &&
                           other.source == fact.source && other.event == fact.event && other.evidence == fact.evidence;
                });
                if (!linked)
                    return fail("unlinked_injury_type");
            }
        }
    }
    if (proofQuotes) *proofQuotes = std::move(quotes);
    return true;
}

Json selectUnresolvedChecks(const Json& candidates, const std::string& id, const Json& checks,
                            const Material& material, const Evidence& evidence) {
    std::set<std::string> unresolved;
    std::set<std::string> conditions;
    std::set<std::string> alternativeSources;
    std::function<void(const Json&)> collect = [&](const Json& node) {
        if (node.contains("children")) {
            if (node.value("op", std::string{}) == "any" || node.value("op", std::string{}) == "all") {
                bool pending = false;
                for (const auto& child : node.at("children"))
                    if (!child.contains("children") && child.contains("conditionId") &&
                        child.value("state", "") != "satisfied" && child.value("state", "") != "contradicted")
                        pending = true;
                // A direct quote may have been assigned to a contradicted
                // sibling. Let the exact, unique rebind validator inspect it.
                for (const auto& child : node.at("children"))
                    if (!child.contains("children") && child.contains("conditionId") &&
                        (pending || child.value("state", "") == "contradicted"))
                        alternativeSources.insert(child.at("conditionId").get<std::string>());
            }
            for (const auto& child : node.at("children"))
                collect(child);
        } else if (node.contains("conditionId")) {
            const auto cid = node.at("conditionId").get<std::string>();
            conditions.insert(cid);
            if (node.value("state", "") != "satisfied" && node.value("state", "") != "contradicted")
                unresolved.insert(cid);
        }
    };
    bool bindingPending = false;
    for (const auto& candidate : candidates)
        if (candidate.at("clauseId") == id) {
            collect(candidate.at("logic"));
            bindingPending |= candidate.value("bindingPending", false);
        }
    auto grounded = [&](const Json& check) {
        const auto passage = check.value("passageId", std::string{});
        const auto quote = normalize(check.value("quote", std::string{}));
        if (quote.empty() || !std::any_of(material.passages.begin(), material.passages.end(), [&](const Passage& p) {
                return p.id() == passage && material.inScope(p) && contains(p.text, quote);
            }))
            return false;
        for (const auto& fid : check.at("factIds"))
            if (!fid.is_string() || !linkedFactForPassage(evidence, fid.get<std::string>(), passage, quote))
                return false;
        return !check.value("rationale", std::string{}).empty() && !hasAny(check.value("relation", std::string{}), {"unknown", "missing"}) &&
               !check.value("relation", std::string{}).empty();
    };
    Json result = Json::array();
    std::map<std::string, size_t> positions;
    for (const auto& check : checks)
        if (check.contains("conditionId") && check.at("conditionId").is_string()) {
            const auto key = check.at("conditionId").get<std::string>();
            // Keep a grounded direct verdict from a satisfied alternative long
            // enough for the validator to bind it to its unresolved sibling.
            const bool possibleRebinding = alternativeSources.count(key) &&
                check.value("status", "") == "satisfied" && check.value("relation", "") == "direct" && grounded(check);
            const bool injuryBinding = bindingPending && check.value("status", "") == "satisfied" &&
                hasAny(check.value("relation", std::string{}), {"direct", "synonym", "subtype", "causal"}) &&
                grounded(check) && key.rfind(id + ":", 0) == 0;
            const bool conflict = conditions.count(key) && check.value("status", "") == "conflict" && grounded(check);
            if (!unresolved.count(key) && !possibleRebinding && !injuryBinding && !conflict)
                continue;
            auto [it, inserted] = positions.emplace(key, result.size());
            if (inserted)
                result.push_back(check);
            else if (result[it->second].at("status") != check.at("status")) {
                // An ungrounded verdict cannot contradict a separately grounded
                // one. Keep opposing grounded verdicts for review.
                const bool oldGrounded = result[it->second].at("status") != "unknown" && grounded(result[it->second]);
                const bool newGrounded = check.at("status") != "unknown" && grounded(check);
                if (result[it->second].at("status") == "unknown" || (!oldGrounded && newGrounded))
                    result[it->second] = check;
                else if (result[it->second].at("status") != "unknown" && check.at("status") != "unknown" &&
                         oldGrounded == newGrounded)
                    result.push_back(check);
            }
            else if (!grounded(result[it->second]) && grounded(check))
                result[it->second] = check;
            else if ((check.at("status") == "satisfied" || check.at("status") == "contradicted") &&
                     grounded(check) && grounded(result[it->second]) &&
                     (check.value("quote", std::string{}) != result[it->second].value("quote", std::string{}) ||
                      check.value("passageId", std::string{}) != result[it->second].value("passageId", std::string{}) ||
                      check.value("factIds", Json::array()) != result[it->second].value("factIds", Json::array())) &&
                     std::find(result.begin(), result.end(), check) == result.end())
                result.push_back(check);
        }
    return result;
}

Json comparisonFactKey(const Fact& fact) {
    return Json::array({fact.source, fact.event, fact.injuryEntity, fact.evidence,
        fact.field, fact.value, fact.side, fact.unit, fact.measurementAt,
        fact.attributes.value("anatomy", Json(nullptr))});
}

bool allProofPathsDisputed(const Evidence& current, const Evidence& saved, Json& reference) {
    std::set<std::string> ids;
    for (const auto& conflict : current.conflicts)
        for (const auto& id : conflict.value("factIds", Json::array()))
            if (id.is_string()) ids.insert(id.get<std::string>());
    for (size_t previous = 0; previous != ids.size();) {
        previous = ids.size();
        for (const auto& fact : current.facts)
            if (std::any_of(fact.parents.begin(), fact.parents.end(),
                            [&](const std::string& id) { return ids.count(id); }))
                ids.insert(fact.id);
    }
    std::set<std::string> disputed;
    for (const auto& fact : current.facts)
        if (ids.count(fact.id) && !fact.source.empty() && !fact.event.empty() && fact.event.front() != 'U' &&
            (!fact.injuryEntity.empty() ||
             (explicitInjurySite(fact.evidence).has_value() && !multipleUnboundInjuries(fact.evidence))))
            disputed.insert(comparisonFactKey(fact).dump());
    auto pathDisputed = [&](const Json& path) {
        for (const auto& condition : path)
            for (const auto& id : condition.at("factIds"))
                for (const auto& fact : saved.facts)
                    if (id == fact.id && disputed.count(comparisonFactKey(fact).dump())) return true;
        return false;
    };
    if (!reference.contains("conditions")) return false;
    Json valid = Json::array();
    if (!pathDisputed(reference.at("conditions"))) valid.push_back(reference.at("conditions"));
    if (reference.contains("proofAlternatives"))
        for (const auto& path : reference.at("proofAlternatives"))
            if (!pathDisputed(path)) valid.push_back(path);
    if (valid.empty()) return true;
    reference["conditions"] = valid.front();
    valid.erase(valid.begin());
    if (valid.empty()) reference.erase("proofAlternatives");
    else reference["proofAlternatives"] = std::move(valid);
    return false;
}

Json reusableConditionChecks(const Catalog& standard, const std::string& sourceId,
                             const std::string& targetId, const Json& checks) {
    Json result = Json::array();
    const auto* source = standard.findClause(sourceId);
    const auto* target = standard.findClause(targetId);
    if (!source || !target || !checks.is_array() || sourceId == targetId) return result;
    if (source->at("conditionLogic").at("annotation") != "explicit" ||
        target->at("conditionLogic").at("annotation") != "explicit") return result;
    const auto from = standard.conditionLeaves(sourceId);
    const auto to = standard.conditionLeaves(targetId);
    for (const auto& check : checks) {
        if (!check.is_object()) continue;
        const bool positive = check.value("status", "") == "satisfied" &&
            hasAny(check.value("relation", std::string{}), {"direct", "synonym", "subtype", "causal"});
        const bool negative = check.value("status", "") == "contradicted" &&
            check.value("relation", "") == "contradiction";
        if ((!positive && !negative) ||
            check.value("quote", std::string{}).empty() || check.value("passageId", std::string{}).empty())
            continue;
        const auto quote = normalize(check.value("quote", std::string{}));
        for (size_t i = 0; i < from.size(); ++i) {
            if (check.value("conditionId", std::string{}) != sourceId + ":" + std::to_string(i) ||
                from[i]->at("op") != "condition") continue;
            for (size_t j = 0; j < to.size(); ++j) {
                // Source fragments may differ while the complete condition
                // and all its predicates are identical. Both fragments must
                // be contained in that complete condition.
                bool directTarget = false;
                if (*from[i] != *to[j]) {
                    auto left = *from[i], right = *to[j];
                    const auto text = left.value("conditionText", std::string{});
                    const auto a = left.value("sourceText", std::string{});
                    const auto b = right.value("sourceText", std::string{});
                    bool equivalent = !text.empty() && text == right.value("conditionText", std::string{}) &&
                        !a.empty() && !b.empty() && contains(text, a) && contains(text, b);
                    if (equivalent) {
                        left.erase("sourceText");
                        right.erase("sourceText");
                        equivalent = left == right && requiresInjuryLink(*from[i]) == requiresInjuryLink(*to[j]);
                    }
                    if (!equivalent) {
                        if (negative) continue;
                        // A complete literal target can use a more specific
                        // source witness. Its own validator must still prove
                        // polarity, scope and injury binding.
                        const auto targetText = to[j]->value("conditionText", std::string{});
                        const auto targetSource = to[j]->value("sourceText", std::string{});
                        directTarget = (targetSource.empty() || contains(targetText, targetSource)) &&
                            to[j]->at("op") == "condition" && !from[i]->contains("predicate") &&
                            !to[j]->contains("predicate") && !requiresInjuryLink(*from[i]) &&
                            !requiresInjuryLink(*to[j]) && !hasQuantifiedRequirement(targetText) &&
                            !hasAny(targetText, {"无", "未", "不", "排除"}) &&
                            length16(targetText) >= 4 && contains(quote, normalize(targetText));
                        if (!directTarget) continue;
                    }
                }
                // The target clause validates the source witness again.
                Json rebound = check;
                rebound["conditionId"] = targetId + ":" + std::to_string(j);
                rebound["factIds"] = Json::array();
                if (directTarget) {
                    rebound["relation"] = "direct";
                    rebound.erase("siteMapping");
                }
                result.push_back(std::move(rebound));
            }
        }
    }
    return result;
}

Decision confirmModelClause(const Catalog& standard, const Material& material, Evidence& evidence,
                            const std::string& id, const Json& checks, bool evidenceDriven) {
    Decision decision;
    Json trace = Json::array();
    if (evidenceDriven)
        decision.diagnostics["conditionValidation"] = trace;
    auto reject = [&](const std::string& reason) {
        if (evidenceDriven)
            decision.diagnostics["conditionValidation"].push_back({{"conditionId", id}, {"reason", reason}});
        return decision;
    };
    const auto* found = standard.findClause(id);
    if (!found || found->at("conditionLogic").at("annotation") != "explicit" || !checks.is_array())
        return reject("invalid_clause_or_checks");
    std::vector<const Json*> leaves;
    std::vector<const Json*> parentGroups;
    std::function<void(const Json&, const Json*)> collectLeaves = [&](const Json& node, const Json* group) {
        const auto op = node.at("op").get<std::string>();
        if ((op == "all" || op == "any") && node.contains("children"))
            for (const auto& child : node.at("children")) collectLeaves(child, &node);
        else {
            leaves.push_back(&node);
            parentGroups.push_back(group);
        }
    };
    collectLeaves(found->at("conditionLogic").at("logic"), nullptr);
    // A sibling measurement can explicitly enumerate the members of a
    // shared anatomical scope. Reuse that enumeration for a nonnumeric
    // finding in the same branch without inferring new medical terms.
    struct ScopedSites { std::string scope; Strings sites; };
    std::map<const Json*, ScopedSites> scopedSites;
    std::function<void(const Json&)> collectSites = [&](const Json& parent) {
        if (!parent.contains("children")) return;
        const auto& children = parent.at("children");
        for (const auto& child : children) collectSites(child);
        for (const auto& measurement : children) {
            if (!measurement.contains("predicate") ||
                !measurement.at("predicate").contains("evidenceGroups")) continue;
            const auto& groups = measurement.at("predicate").at("evidenceGroups");
            if (groups.empty() || !groups.front().is_array() || groups.front().size() < 2) continue;
            Strings sites;
            for (const auto& term : groups.front()) {
                if (!term.is_string()) continue;
                const auto site = term.get<std::string>();
                bool known = false;
                for (const auto& group : anatomicalGroups())
                    known |= std::find(group.begin(), group.end(), site) != group.end();
                if (known) sites.push_back(site);
            }
            if (sites.size() != groups.front().size()) continue;
            const auto measuredText = measurement.value("conditionText", measurement.value("sourceText", std::string{}));
            for (const auto& finding : children) {
                if (&finding == &measurement || finding.contains("children") || finding.contains("predicate")) continue;
                const auto text = finding.value("conditionText", finding.value("sourceText", std::string{}));
                int common = 0;
                while (common < length16(text) && common < length16(measuredText) &&
                       slice16(text, common, common + 1) == slice16(measuredText, common, common + 1)) ++common;
                const auto scope = slice16(text, 0, common);
                if (length16(scope) >= 4 && contains(scope, "任一"))
                    scopedSites[&finding] = {scope, sites};
            }
        }
    };
    collectSites(found->at("conditionLogic").at("logic"));
    auto groundedRelation = [&](const Json& node, const Json& check, const std::string& quote,
                                const std::string& context) {
        if (semanticRelationSupported(node, check, quote, context)) return true;
        // Resolve an explicit same-organ reference only when an earlier
        // conjunct supplies its antecedent. The tree still binds the witnesses.
        const auto text = node.value("conditionText", node.value("sourceText", std::string{}));
        const auto& root = found->at("conditionLogic").at("logic");
        const auto references = matches(text, R"(该(眼|耳|手|足|膝|髋|肩|肘|腕|踝))", 1);
        if (root.value("op", "") == "all" && !references.empty() &&
            contains(found->at("text").get<std::string>(), references.front().group[0])) {
            const auto current = std::find(leaves.begin(), leaves.end(), &node);
            const auto region = references.front().group[1];
            const bool antecedent = current != leaves.end() &&
                std::any_of(leaves.begin(), current, [&](const Json* prior) {
                    return contains(prior->value("conditionText", prior->value("sourceText", std::string{})), region);
                });
            const bool left = contains(quote, "左" + region), right = contains(quote, "右" + region);
            if (antecedent && left != right) {
                auto resolved = quote;
                const auto side = (left ? std::string("左") : std::string("右")) + region;
                resolved.replace(resolved.find(side), side.size(), references.front().group[0]);
                if (semanticRelationSupported(node, check, resolved, context)) return true;
            }
        }
        const auto scope = scopedSites.find(&node);
        const auto relation = check.value("relation", std::string{});
        if (scope == scopedSites.end() || (relation != "direct" && relation != "synonym" && relation != "subtype") ||
            requiresInjuryLink(node)) return false;
        for (const auto& site : scope->second.sites) {
            const auto at = quote.find(site);
            if (at == std::string::npos) continue;
            auto canonical = quote;
            canonical.replace(at, site.size(), scope->second.scope);
            if (semanticRelationSupported(node, check, canonical, context)) return true;
        }
        return false;
    };
    // Proof paths hold Fact pointers while semantic and measurement evidence
    // is recorded. Each alternative can append quote/measurement pairs.
    evidence.facts.reserve(evidence.facts.size() + 4 * (leaves.size() + checks.size()));
    auto exactLeaf = [&](size_t index, const std::string& quote) {
        if (index >= leaves.size() || quote.empty()) return false;
        const auto& node = *leaves[index];
        const auto text = node.value("sourceText", std::string{});
        const auto scope = node.value("conditionText", text);
        if (node.contains("predicate") || !surgeryNecessitySupported(scope, quote) || !semanticSite(scope, quote)) return false;
        // An explicit complete condition remains authoritative even when aliases exist.
        if (length16(scope) >= 4 && contains(quote, normalize(scope))) return true;
        if (node.contains("factMatch") && node.at("factMatch").contains("evidenceAliases") &&
            !node.at("factMatch").at("evidenceAliases").empty()) {
            for (const auto& alias : node.at("factMatch").at("evidenceAliases"))
                if (alias.is_string() && length16(alias.get<std::string>()) >= 4 && contains(quote, normalize(alias.get<std::string>())))
                    return true;
            return false;
        }
        return length16(text) >= 4 && contains(quote, text);
    };
    auto groundedQuote = [&](const Json& check) {
        const auto quote = normalize(check.value("quote", std::string{}));
        const auto passage = check.value("passageId", std::string{});
        return !quote.empty() && std::any_of(material.passages.begin(), material.passages.end(), [&](const Passage& p) {
            return p.id() == passage && material.inScope(p) && contains(p.text, quote);
        });
    };
    std::map<size_t, Json> indexed;
    std::map<size_t, std::vector<Json>> alternativeVerdicts;
    std::set<size_t> conflictedConditions;
    auto checkInjury = [&](const Json& check) -> std::optional<std::string> {
        const auto quote = normalize(check.value("quote", std::string{}));
        const auto passage = check.value("passageId", std::string{});
        if (quote.empty() || passage.empty() || !groundedQuote(check)) return {};
        std::set<std::string> entities;
        for (const auto& fact : evidence.facts)
            if (!fact.injuryEntity.empty() && contains(fact.evidence, quote) &&
                (check.value("status", "") == "satisfied" ? fact.eligible : fact.certainty == "excluded") &&
                std::any_of(fact.refs.begin(), fact.refs.end(), [&](const Json& ref) {
                    return ref.value("passageId", std::string{}) == passage;
                })) entities.insert(fact.injuryEntity);
        return entities.size() == 1 ? std::optional<std::string>(*entities.begin()) : std::nullopt;
    };
    Json scopedChecks = checks;
    std::map<std::string, std::set<std::string>> disputedInjuries;
    if (evidenceDriven) {
        // A finding alone cannot prove a causal condition. When the model
        // also supplies counterevidence, do not treat that unproved causal
        // proposal as a competing proof and reject the entire condition.
        for (auto it = scopedChecks.begin(); it != scopedChecks.end();) {
            const auto& check = *it;
            if (!check.is_object()) { ++it; continue; }
            const auto cid = check.value("conditionId", std::string{});
            bool unproved = false;
            const auto prefix = id + ":";
            size_t leaf = leaves.size();
            if (check.value("status", "") == "satisfied" && cid.rfind(prefix, 0) == 0) {
                const auto parsed = std::from_chars(cid.data() + prefix.size(), cid.data() + cid.size(), leaf);
                if (parsed.ec == std::errc{} && parsed.ptr == cid.data() + cid.size() && leaf < leaves.size() &&
                    (requiresInjuryLink(*leaves[leaf]) || check.value("relation", "") == "causal") &&
                    std::any_of(checks.begin(), checks.end(), [&](const Json& other) {
                        return other.is_object() && other.value("conditionId", std::string{}) == cid &&
                               other.value("status", "") == "contradicted" && groundedQuote(other);
                    })) {
                    const auto quote = normalize(check.value("quote", std::string{}));
                    const auto passage = check.value("passageId", std::string{});
                    for (const auto& p : material.passages)
                        if (p.id() == passage && material.inScope(p))
                            unproved = !localCausalSupport(quote, p.text, requiresInjuryLink(*leaves[leaf]));
                }
            }
            if (unproved) it = scopedChecks.erase(it);
            else ++it;
        }
        struct Scope {
            std::set<std::string> positive, negative;
            bool unbound = false;
        };
        std::map<std::string, Scope> scopes;
        for (const auto& check : checks) {
            if (!check.is_object() || !check.contains("conditionId") || !check.at("conditionId").is_string()) continue;
            const auto status = check.value("status", std::string{});
            if (status != "satisfied" && status != "contradicted") continue;
            auto& scope = scopes[check.at("conditionId").get<std::string>()];
            const auto injury = checkInjury(check);
            // Scope pruning is irreversible. A grounded negative quote about
            // another finding cannot remove a witness for this condition.
            bool scopedNegative = true;
            if (status == "contradicted") {
                const auto cid = check.at("conditionId").get<std::string>();
                const auto prefix = id + ":";
                size_t leaf = leaves.size();
                if (cid.rfind(prefix, 0) == 0) {
                    const auto parsed = std::from_chars(cid.data() + prefix.size(), cid.data() + cid.size(), leaf);
                    if (parsed.ec != std::errc{} || parsed.ptr != cid.data() + cid.size()) leaf = leaves.size();
                }
                auto quote = normalize(check.value("quote", std::string{}));
                const auto negatives = matches(quote, R"((?:未见|未发现|未提示|未查见|未检出|否认|排除|不存在|没有|无明显|无(?!名))([^,。！？;、\n]{1,80}))");
                scopedNegative = false;
                if (leaf < leaves.size() && check.value("relation", "") == "contradiction")
                    for (const auto& negative : negatives) {
                        const auto pos = quote.find(negative.group[0]);
                        if (pos == std::string::npos) continue;
                        auto prefixText = quote.substr(0, pos);
                        for (const std::string separator : {",", "，", "。", ";", "；", "、", "\n"}) {
                            const auto boundary = prefixText.rfind(separator);
                            if (boundary != std::string::npos) prefixText.erase(0, boundary + separator.size());
                        }
                        auto finding = prefixText + negative.group[1];
                        // Only an exact finding in the negative's own clause
                        // can establish a scope for pruning other proofs.
                        scopedNegative |= exactLeaf(leaf, finding);
                    }
            }
            if (!injury || !scopedNegative) scope.unbound = true;
            else (status == "satisfied" ? scope.positive : scope.negative).insert(*injury);
        }
        for (auto it = scopedChecks.begin(); it != scopedChecks.end();) {
            if (!it->is_object() || !it->contains("conditionId") || !it->at("conditionId").is_string()) { ++it; continue; }
            const auto status = it->value("status", std::string{});
            if (status != "satisfied" && status != "contradicted") { ++it; continue; }
            const auto foundScope = scopes.find(it->at("conditionId").get<std::string>());
            if (foundScope == scopes.end()) { ++it; continue; }
            const auto& scope = foundScope->second;
            const bool hasWitness = !scope.unbound && !scope.negative.empty() &&
                std::any_of(scope.positive.begin(), scope.positive.end(), [&](const std::string& id) { return !scope.negative.count(id); });
            if (hasWitness) disputedInjuries[foundScope->first] = scope.negative;
            const auto injury = hasWitness ? checkInjury(*it) : std::nullopt;
            if (injury && scope.negative.count(*injury)) it = scopedChecks.erase(it);
            else ++it;
        }
    }
    for (auto check : scopedChecks) {
        if (!check.is_object())
            return reject("invalid_check");
        size_t index = 0;
        if (evidenceDriven) {
            if (!check.contains("conditionId") || !check.at("conditionId").is_string())
                return reject("invalid_condition_id");
            const auto key = check.at("conditionId").get<std::string>();
            const auto prefix = id + ":";
            if (key.rfind(prefix, 0) != 0)
                return reject("invalid_condition_id");
            auto parsed = std::from_chars(key.data() + prefix.size(), key.data() + key.size(), index);
            if (parsed.ec != std::errc{} || parsed.ptr != key.data() + key.size() || index >= leaves.size())
                return reject("invalid_condition_id");
            if (check.value("status", "") == "conflict") {
                if (groundedQuote(check))
                    conflictedConditions.insert(index);
                continue;
            }
            if (check.value("status", "") == "satisfied" && check.value("relation", "") == "direct" && groundedQuote(check)) {
                const auto quote = normalize(check.value("quote", std::string{}));
                if (!exactLeaf(index, quote)) {
                    std::optional<size_t> target;
                    for (size_t i = 0; i < leaves.size(); ++i)
                        if (exactLeaf(i, quote)) {
                            if (target) { target.reset(); break; }
                            target = i;
                        }
                    // Only siblings in the same logical scope can exchange
                    // a uniquely matched, fully qualified source quotation.
                    if (target && *target != index && parentGroups[index] &&
                        parentGroups[index] == parentGroups[*target]) {
                        decision.diagnostics["conditionRebindings"].push_back({{"from", key},
                            {"to", id + ":" + std::to_string(*target)}, {"reason", "unique_exact_quote_match"}});
                        index = *target;
                        check["conditionId"] = id + ":" + std::to_string(index);
                    }
                }
            }
            if (check.value("status", "") == "contradicted" && check.value("relation", "") == "contradiction" &&
                parentGroups[index] && groundedQuote(check)) {
                auto verifies = [&](size_t i) {
                    const auto text = leaves[i]->value("conditionText", leaves[i]->value("sourceText", std::string{}));
                    const auto cid = id + ":" + std::to_string(i);
                    Json leaf = {{"op", "condition"}, {"conditionId", cid}, {"text", text},
                                 {"state", "unknown"}, {"locked", false}, {"factIds", Json::array()}};
                    Json candidate = {{"clauseId", id}, {"text", text}, {"logic", leaf}};
                    auto rebound = check;
                    rebound["conditionId"] = cid;
                    return confirmExclusions(material, Json::array({candidate}), Json::array({rebound}), nullptr);
                };
                if (!verifies(index)) {
                    std::optional<size_t> target;
                    for (size_t i = 0; i < leaves.size(); ++i) {
                        if (parentGroups[i] != parentGroups[index] || !verifies(i)) continue;
                        if (target) { target.reset(); break; }
                        target = i;
                    }
                    if (target && *target != index) {
                        decision.diagnostics["conditionRebindings"].push_back({{"from", key},
                            {"to", id + ":" + std::to_string(*target)}, {"reason", "unique_verified_contradiction"}});
                        index = *target;
                        check["conditionId"] = id + ":" + std::to_string(index);
                    }
                }
            }
        } else {
            if (!check.contains("index") || !check.at("index").is_number_unsigned())
                return reject("invalid_condition_index");
            index = check.at("index").get<size_t>();
        }
        // Unknown supplies no witness or contradiction. A prior batch may
        // report it alongside a later grounded verdict for the same leaf.
        if (evidenceDriven && check.value("status", "") == "unknown") continue;
        auto [entry, inserted] = indexed.emplace(index, check);
        if (!inserted) {
            if (evidenceDriven && entry->second == check) continue;
            // A verdict without a source passage cannot override a grounded
            // verdict. The surviving check still undergoes full validation.
            if (evidenceDriven) {
                const bool oldGrounded = groundedQuote(entry->second);
                const bool newGrounded = groundedQuote(check);
                if (oldGrounded != newGrounded) {
                    if (newGrounded) entry->second = check;
                    continue;
                }
            }
            // Repeated grounded exclusions do not conflict with each other.
            // Keep a verdict so a later positive check still triggers review.
            if (evidenceDriven && entry->second.value("status", "") == "contradicted" &&
                check.value("status", "") == "contradicted" && groundedQuote(entry->second) && groundedQuote(check))
                continue;
            if (evidenceDriven && entry->second.value("status", "") == "satisfied" &&
                check.value("status", "") == "satisfied" && groundedQuote(entry->second) && groundedQuote(check)) {
                auto& alternatives = alternativeVerdicts[index];
                if (entry->second != check && std::find(alternatives.begin(), alternatives.end(), check) == alternatives.end())
                    alternatives.push_back(check);
                continue;
            }
            if (evidenceDriven && entry->second.value("status", "") == "satisfied" && check.value("status", "") == "satisfied") {
                const bool oldExact = groundedQuote(entry->second) && exactLeaf(index, normalize(entry->second.value("quote", std::string{})));
                const bool newExact = groundedQuote(check) && exactLeaf(index, normalize(check.value("quote", std::string{})));
                if (oldExact != newExact) {
                    if (newExact) entry->second = check;
                    continue;
                }
            }
            // Unresolved opposing witnesses affect this condition's proof
            // path. Another branch of an any-node can still be complete.
            if (evidenceDriven && groundedQuote(entry->second) && groundedQuote(check) &&
                ((entry->second.value("status", "") == "satisfied" && check.value("status", "") == "contradicted") ||
                 (entry->second.value("status", "") == "contradicted" && check.value("status", "") == "satisfied"))) {
                conflictedConditions.insert(index);
                continue;
            }
            return reject("duplicate_condition_id");
        }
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
            bool independentWitnesses = false;
            if (&node == &root)
                for (const auto& child : children) {
                    std::set<std::string> injuries;
                    std::vector<ProofPath> scratch;
                    for (const auto& path : proofPaths(child, scratch))
                        for (const auto* fact : path.facts)
                            if (!fact->injuryEntity.empty()) injuries.insert(fact->injuryEntity);
                    independentWitnesses |= injuries.size() > 1;
                }
            return combineChecks(node, children, &node == &root ? found->at("text").get<std::string>()
                                                                : node.value("sourceText", std::string{}),
                                 &node == &root && evidence.conflicts.empty(),
                                 &node == &root && (op == "any" || !alternativeVerdicts.empty() || independentWitnesses));
        }
        const size_t at = index++;
        auto known = tree(node, ctx, {}, nullptr, &node == &root);
        const bool conflicted = conflictedConditions.count(at) != 0;
        if (conflicted) known = {};
        const auto disputed = disputedInjuries.find(id + ":" + std::to_string(at));
        if (known.met == true && disputed != disputedInjuries.end()) {
            auto isDisputed = [&](const Fact* fact) {
                return fact->injuryEntity.empty() || disputed->second.count(fact->injuryEntity) != 0;
            };
            if (!known.paths.empty()) {
                known.paths.erase(std::remove_if(known.paths.begin(), known.paths.end(), [&](const ProofPath& path) {
                    return std::any_of(path.facts.begin(), path.facts.end(), isDisputed);
                }), known.paths.end());
                if (known.paths.empty()) known = {};
                else { known.proof = known.paths.front().facts; known.leaves = known.paths.front().leaves; }
            } else {
                known.proof.erase(std::remove_if(known.proof.begin(), known.proof.end(), isDisputed), known.proof.end());
                if (known.proof.empty()) known = {};
            }
        }
        // Recover a uniquely located, explicitly scoped measurement even if
        // the model omitted the citation. Reuse the same measurement parser
        // and tree evaluation used for model-located readings.
        if (evidenceDriven && !conflicted && !known.met.has_value() && node.contains("predicate") &&
            node.at("predicate").contains("evidenceGroups") && !requiresInjuryLink(node) &&
            !hasAny(node.value("conditionText", std::string{}), {"致", "导致", "引起", "继发", "遗留"}) &&
            std::none_of(node.at("predicate").at("evidenceGroups").begin(),
                         node.at("predicate").at("evidenceGroups").end(), [](const Json& group) {
                return std::any_of(group.begin(), group.end(), [](const Json& term) {
                    return term.is_string() && hasAny(term.get<std::string>(), {"致", "导致", "造成", "引起", "所致", "由", "因", "系"});
                });
            })) {
            const Passage* located = nullptr;
            std::string quote;
            std::optional<double> reading;
            bool ambiguous = false;
            for (const auto& p : material.passages) {
                if (p.source != "description" || !p.current || !material.inScope(p))
                    continue;
                for (const auto& part : matches(p.text, R"([^,，。;；\n]+)")) {
                    const auto& groups = node.at("predicate").at("evidenceGroups");
                    if (!std::all_of(groups.begin(), groups.end(), [&](const Json& group) {
                            return std::any_of(group.begin(), group.end(), [&](const Json& term) {
                                return term.is_string() && contains(part.group[0], term.get<std::string>());
                            });
                        }))
                        continue;
                    if (hasAny(part.group[0], {"伴", "合并", "另有", "另见", "同时"}))
                        continue;
                    const auto value = quotedMeasurement(node, part.group[0], p, evidence.facts);
                    if (!value)
                        continue;
                    if (located && (located != &p || quote != part.group[0])) {
                        ambiguous = true;
                        break;
                    }
                    located = &p;
                    quote = part.group[0];
                    reading = value;
                }
                if (ambiguous)
                    break;
            }
            if (located && reading && !ambiguous) {
                const auto parent = recordSemanticQuote(evidence, material, quote, located->id());
                const auto measured = recordVerifiedMeasurement(evidence, *located, node.at("predicate"), quote,
                                                                *reading, parent);
                if (!measured.empty()) {
                    known = tree(node, ctx);
                    decision.diagnostics["targetedMeasurements"].push_back({
                        {"conditionId", id + ":" + std::to_string(at)}, {"factId", measured},
                        {"passageId", located->id()}});
                }
            }
        }
        auto evaluateVerdict = [&]() -> Check {
        Check resolved;
        if (known.met.has_value())
            resolved = known;
        auto verdict = conflicted ? indexed.end() : indexed.find(at);
        std::string reason = conflicted ? "conflicting_condition_evidence" : known.met == true ? "objective_satisfied" :
                             known.met == false ? "objective_contradicted" : "semantic_unresolved";
        bool semanticAlternative = false;
        auto finish = [&](Check result) {
            const bool grouped = node.contains("predicate") && node.at("predicate").contains("distinctMinimum");
            if (!grouped && !semanticAlternative) result.paths.clear();
            result.leaves.clear();
            if (result.met == true) {
                result.leaves.push_back(at);
                if (grouped || semanticAlternative)
                    for (auto& path : result.paths) path.leaves = {at};
                if (op == "not")
                    result.paths.push_back({result.proof, {at}});
            }
            Check display;
            display.met = result.met;
            display.proof = result.proof;
            if (grouped || semanticAlternative)
                for (const auto& path : result.paths)
                    for (const auto* fact : path.facts)
                        if (std::find(display.proof.begin(), display.proof.end(), fact) == display.proof.end())
                            display.proof.push_back(fact);
            auto detail = condition(node, display);
            if (evidenceDriven) {
                detail["conditionId"] = id + ":" + std::to_string(at);
                if (verdict != indexed.end())
                    for (const char* key : {"status", "quote", "passageId", "factIds", "rationale", "relation", "siteMapping"})
                        if (verdict->second.contains(key))
                            detail["model"][key] = verdict->second.at(key);
            }
            conditions.push_back(std::move(detail));
            if (evidenceDriven) {
                // Preserve the exact witness that passed validation. A condition
                // can have several proposals with different source citations.
                const bool objectiveAgreement = verdict != indexed.end() && groundedQuote(verdict->second) &&
                    ((reason == "objective_satisfied" && result.met == true && verdict->second.value("status", "") == "satisfied") ||
                     (reason == "objective_contradicted" && result.met == false && verdict->second.value("status", "") == "contradicted"));
                if ((((reason == "semantic_supported" || reason == "measurement_verified") && result.met == true ||
                       (reason == "semantic_contradicted" || reason == "measurement_contradicted") && result.met == false) || objectiveAgreement) && verdict != indexed.end()) {
                    const auto& check = verdict->second;
                    const auto quote = normalize(check.value("quote", std::string{}));
                    const auto passage = check.value("passageId", std::string{});
                    std::set<std::string> used;
                    for (const auto* fact : result.proof) used.insert(fact->id);
                    for (const auto& path : result.paths)
                        for (const auto* fact : path.facts) used.insert(fact->id);
                    Json witnesses = Json::array();
                    for (const auto& fact : evidence.facts)
                        if (used.count(fact.id) && (result.met == true ? fact.eligible || (op == "not" && fact.certainty == "excluded")
                                                                        : fact.certainty == "excluded" || ((op == "not" || objectiveAgreement || reason == "measurement_contradicted") && fact.eligible)) && !quote.empty() &&
                            (fact.evidence == quote || contains(fact.evidence, quote)) &&
                            std::any_of(fact.refs.begin(), fact.refs.end(), [&](const Json& ref) {
                                return ref.value("passageId", std::string{}) == passage;
                            }))
                            witnesses.push_back({{"factId", fact.id}, {"injuryId", fact.injuryEntity},
                                {"eventId", fact.event}, {"sourceId", fact.source}, {"side", fact.side}, {"field", fact.field},
                                {"time", fact.attributes.value("temporal", std::string{})}});
                    if (!witnesses.empty())
                        decision.diagnostics["validatedConditionProofs"].push_back({{"check", check}, {"facts", witnesses},
                            {"state", result.met == true ? "satisfied" : "contradicted"}});
                }
                const auto proofState = conflicted || reason == "conflicting_condition_evidence" ? "conflict" :
                    !result.met.has_value() ? "unknown" : *result.met ? "satisfied" : "contradicted";
                const bool answered = std::any_of(checks.begin(), checks.end(), [&](const Json& check) {
                    return check.is_object() && check.value("conditionId", std::string{}) == id + ":" + std::to_string(at);
                });
                const std::string execution = proofState == std::string("conflict") ? "source_conflict" :
                    proofState != std::string("unknown") ? "verified" :
                    reason == "condition_or_injury_binding_unresolved" ? "binding_unresolved" :
                    reason == "quote_conflicted" ? "source_conflict" :
                    reason == "quote_not_found" || reason == "invalid_citation" ||
                    reason == "quote_not_in_passage" || reason == "invalid_fact_id" ||
                    reason == "fact_not_linked_to_passage" || reason == "citation_outside_input" ? "citation_error" :
                    !answered ? "not_answered_or_delivered" : "semantic_unverified";
                trace.push_back({{"conditionId", id + ":" + std::to_string(at)}, {"reason", reason},
                                 {"proofState", proofState}, {"executionState", execution}});
            }
            return result;
        };
        if (evidenceDriven && verdict != indexed.end() && verdict->second.value("status", "") == "contradicted" &&
            node.at("op") == "not" && !known.met.has_value() && node.at("children").size() == 1 &&
            node.at("children").front().at("op") == "condition") {
            const auto& child = node.at("children").front();
            const auto text = child.value("conditionText", child.value("sourceText", std::string{}));
            const auto& check = verdict->second;
            const auto quote = normalize(check.value("quote", std::string{}));
            const auto passage = check.value("passageId", std::string{});
            auto positive = check;
            positive["relation"] = "direct";
            const auto source = std::find_if(material.passages.begin(), material.passages.end(), [&](const Passage& p) {
                return p.id() == passage && p.source == "description" && material.inScope(p) && contains(p.text, quote);
            });
            if (!lockedCondition(child) && !hasQuantifiedRequirement(text) && groundedQuote(check) &&
                source != material.passages.end() && semanticSite(text, quote) && groundedRelation(child, positive, quote, source->text)) {
                const auto factId = recordSemanticQuote(evidence, material, quote, passage);
                const auto fact = std::find_if(evidence.facts.begin(), evidence.facts.end(),
                    [&](const Fact& f) { return f.id == factId && f.eligible; });
                if (fact != evidence.facts.end()) {
                    resolved.met = false;
                    resolved.proof.push_back(&*fact);
                    reason = "semantic_contradicted";
                }
            }
        } else if (evidenceDriven && verdict != indexed.end() && verdict->second.value("status", "") == "contradicted" &&
            node.at("op") == "condition" && known.met != true &&
            (!node.contains("predicate") || !matches(normalize(verdict->second.value("quote", std::string{})),
                R"((?:未见|未发现|未提示|未查见|未检出|否认|排除|不存在|没有|无明显|无(?!名)))", 1).empty())) {
            const auto& check = verdict->second;
            const auto text = node.value("conditionText", node.value("sourceText", std::string{}));
            Json leaf = {{"op", "condition"}, {"conditionId", id + ":" + std::to_string(at)},
                         {"text", text}, {"state", "unknown"}, {"locked", false}, {"factIds", Json::array()}};
            Json clause = {{"clauseId", id}, {"text", text}, {"logic", leaf}};
            if (confirmExclusions(material, Json::array({clause}), Json::array({check}), &evidence)) {
                const auto quote = check.value("quote", std::string{});
                const auto passage = check.value("passageId", std::string{});
                const auto existing = std::find_if(evidence.facts.begin(), evidence.facts.end(), [&](const Fact& f) {
                    return f.certainty == "excluded" && f.evidence == normalize(quote) &&
                        std::any_of(f.refs.begin(), f.refs.end(), [&](const Json& ref) {
                            return ref.value("passageId", std::string{}) == passage;
                        });
                });
                const auto factId = existing != evidence.facts.end() ? existing->id :
                    recordSemanticQuote(evidence, material, quote, passage, nullptr, false, true);
                const auto fact = std::find_if(evidence.facts.begin(), evidence.facts.end(),
                    [&](const Fact& f) { return f.id == factId; });
                if (fact != evidence.facts.end()) {
                    resolved.met = false;
                    resolved.proof.push_back(&*fact);
                    reason = "semantic_contradicted";
                } else reason = "negative_quote_or_context_unconfirmed";
            } else reason = "contradiction_unconfirmed";
        } else if (verdict != indexed.end() && (verdict->second.value("status", "") == "satisfied" ||
                   (evidenceDriven && verdict->second.value("status", "") == "contradicted" && node.contains("predicate")))) {
            const auto& check = verdict->second;
            const bool negativeMeasurement = check.value("status", "") == "contradicted";
            const auto quote = check.value("quote", std::string{});
            const auto passageId = check.value("passageId", std::string{});
            if (evidenceDriven) {
                if (check.value("conditionId", std::string{}) != id + ":" + std::to_string(at) ||
                    passageId.empty() || quote.empty() ||
                    !(negativeMeasurement ? check.value("relation", "") == "contradiction" :
                        hasAny(check.value("relation", std::string{}), {"direct", "synonym", "subtype", "causal"})) ||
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
                    const bool absenceReference = hasAny(node.value("conditionText", std::string{}),
                        {"无功能障碍", "无明显功能障碍", "无活动受限"}) &&
                        std::any_of(evidence.facts.begin(), evidence.facts.end(), [&](const Fact& f) {
                            return f.id == factId && f.certainty == "excluded" && !f.evidence.empty() &&
                                (contains(f.evidence, quote) || contains(quote, f.evidence)) &&
                                std::any_of(f.refs.begin(), f.refs.end(), [&](const Json& ref) {
                                    return ref.value("passageId", std::string{}) == passageId;
                                });
                        });
                    if (!absenceReference && !linkedFactForPassage(evidence, factId.get<std::string>(), passageId, quote)) {
                        reason = "fact_not_linked_to_passage";
                        return finish(resolved);
                    }
                }
            }
            if (evidenceDriven && node.at("op") == "not" && !known.met.has_value() &&
                node.at("children").size() == 1 && node.at("children").front().at("op") == "condition") {
                // Prove a negated leaf with the same explicit counterevidence
                // validator used by exclusion review. Missing text is unknown.
                const auto& child = node.at("children").front();
                const auto finding = child.value("conditionText", child.value("sourceText", std::string{}));
                Json leaf = {{"op", "condition"}, {"conditionId", id + ":" + std::to_string(at)}, {"text", finding},
                             {"state", "unknown"}, {"locked", false}, {"factIds", Json::array()}};
                Json clause = {{"clauseId", id}, {"text", finding}, {"logic", leaf}};
                Json negative = check;
                negative["status"] = "contradicted";
                negative["relation"] = "contradiction";
                if (confirmExclusions(material, Json::array({clause}), Json::array({negative}), &evidence)) {
                    std::string failure;
                    const auto factId = recordSemanticQuote(evidence, material, quote, passageId, &failure, false, true);
                    auto fact = std::find_if(evidence.facts.begin(), evidence.facts.end(),
                                             [&](const Fact& f) { return f.id == factId; });
                    if (fact != evidence.facts.end()) {
                        resolved.met = true;
                        resolved.proof.push_back(&*fact);
                        reason = "semantic_supported";
                    } else reason = failure;
                } else reason = "exclusion_unconfirmed";
            } else if (known.met == true && (lockedCondition(node) || verdict->second.value("relation", "") == "causal")) {
                resolved = known;
                // A verified leaf may still need a source-backed causal path
                // to another verified leaf. Retain the original witnesses.
                if (evidenceDriven && verdict->second.value("relation", "") == "causal" &&
                    groundedQuote(verdict->second) &&
                    groundedRelation(node, verdict->second, normalize(quote), quote) &&
                    semanticSite(node.value("conditionText", node.value("sourceText", std::string{})), quote)) {
                    const auto linked = recordSemanticQuote(evidence, material, quote, passageId);
                    const auto fact = std::find_if(evidence.facts.begin(), evidence.facts.end(),
                        [&](const Fact& f) { return f.id == linked && f.eligible; });
                    if (fact != evidence.facts.end() && !fact->parents.empty())
                        resolved.proof.push_back(&*fact);
                }
            } else if (evidenceDriven && !known.met && node.contains("predicate") &&
                       !node.at("predicate").contains("distinctMinimum")) {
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
                                           compare(*other.number, predicate.at("operator"), *target) == negativeMeasurement;
                                });
                            // A single low reading cannot exclude an existential
                            // joint or a count of additional unobserved sites.
                            if (ageKnown && target && !conflicting && (!negativeMeasurement || measurementCanExclude(predicate)) &&
                                compare(*value, predicate.at("operator"), *target) != negativeMeasurement) {
                                const auto measuredId = recordVerifiedMeasurement(evidence, *passage, predicate,
                                    normalize(quote), *value, factId);
                                auto measured = std::find_if(evidence.facts.begin(), evidence.facts.end(),
                                    [&](const Fact& f) { return f.id == measuredId && f.eligible; });
                                if (measured != evidence.facts.end()) {
                                    resolved.met = !negativeMeasurement;
                                    resolved.proof.push_back(&*measured);
                                    reason = negativeMeasurement ? "measurement_contradicted" : "measurement_verified";
                                } else
                                    reason = "measurement_not_verified";
                            } else
                                reason = "measurement_threshold_unconfirmed";
                        }
                    } else
                        reason = "measurement_not_verified";
                }
            } else if ((!known.met.has_value() || known.met == true) && !lockedCondition(node)) {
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
                    traumaCausationSupported(quote, clinicalContext, text);
                const bool quantitySupported = !hasQuantifiedRequirement(text) ||
                    (!hasAny(quote, {",", "，", "。", ";", "；", "\n"}) && quantifiedSupport(text, quote));
                const auto siteQuote = evidenceDriven ? semanticSiteQuote(node, verdict->second, quote) : quote;
                const bool grounded = !evidenceDriven || groundedRelation(node, verdict->second, siteQuote, clinicalContext);
                if (traumaSupported && quantitySupported && grounded && semanticSite(text, siteQuote)) {
                    std::string quoteFailure;
                    const bool absence = evidenceDriven && hasAny(text, {"无功能障碍", "无明显功能障碍", "无活动受限"}) &&
                        !matches(quote, R"((?:未见|未发现|未提示|无明显|无)(?:关节)?(?:功能障碍|功能受损|活动受限|活动障碍))", 1).empty();
                    auto factId = recordSemanticQuote(evidence, material, quote, evidenceDriven ? passageId : "", &quoteFailure, absence);
                    // A broad extraction can mark an entire passage conflicted.
                    // Retry only an explicit standard alias present verbatim in
                    // the cited quote, with all required qualifiers preserved.
                    if (evidenceDriven && factId.empty() && quoteFailure == "quote_conflicted" && node.contains("factMatch")) {
                        const auto& spec = node.at("factMatch");
                        std::string narrow;
                        for (const char* key : {"values", "valueIncludes", "evidenceAliases"})
                            if (spec.contains(key))
                                for (const auto& alias : spec.at(key))
                                    if (alias.is_string()) {
                                        const auto term = normalize(alias.get<std::string>());
                                        if (term.size() > narrow.size() && term.size() < quote.size() && contains(quote, term) &&
                                            semanticSite(text, term) && groundedRelation(node, verdict->second, term, clinicalContext) &&
                                            (!hasQuantifiedRequirement(text) || quantifiedSupport(text, term)) &&
                                            (!hasAny(text, {"外伤性", "创伤性"}) || traumaCausationSupported(term, clinicalContext, text)))
                                            narrow = term;
                                    }
                        if (!narrow.empty())
                            factId = recordSemanticQuote(evidence, material, narrow, passageId, &quoteFailure);
                    }
                    auto fact = std::find_if(evidence.facts.begin(), evidence.facts.end(),
                                             [&](const Fact& f) { return f.id == factId && f.eligible; });
                    if (fact != evidence.facts.end()) {
                        if (known.met == true) {
                            // A verified finding for one injury does not replace
                            // a separately grounded witness for another injury.
                            std::vector<ProofPath> scratch;
                            const auto paths = proofPaths(known, scratch);
                            resolved.paths = paths;
                            resolved.paths.push_back({{&*fact}, {}});
                            semanticAlternative = true;
                        } else {
                            resolved.met = true;
                            resolved.proof.push_back(&*fact);
                        }
                        reason = "semantic_supported";
                    } else if (!quoteFailure.empty())
                        reason = quoteFailure;
                } else
                    reason = !traumaSupported ? "trauma_causation_unconfirmed" :
                             !quantitySupported ? "quantity_unconfirmed" :
                             !grounded ? "semantic_grounding_missing" : "site_unconfirmed";
            }
        }
        if (known.met == true && reason != "semantic_supported") reason = "objective_satisfied";
        return finish(resolved);
        };
        const auto alternatives = alternativeVerdicts.find(at);
        if (alternatives == alternativeVerdicts.end()) return evaluateVerdict();
        // Each quote is verified independently. Preserve complete witnesses so
        // the enclosing tree can select a coherent injury across leaves.
        const auto original = indexed.at(at);
        Check combined;
        Json detail, validation;
        std::vector<const Fact*> witnesses;
        bool firstAlternative = true;
        auto evaluateAlternative = [&](const Json& check) {
            indexed.at(at) = check;
            auto result = evaluateVerdict();
            auto currentDetail = std::move(conditions.back());
            conditions.erase(conditions.end() - 1);
            auto currentTrace = std::move(trace.back());
            trace.erase(trace.end() - 1);
            const auto reason = currentTrace.value("reason", std::string{});
            if (detail.is_null() || (result.met == true && combined.met != true)) {
                detail = std::move(currentDetail);
                validation = std::move(currentTrace);
            }
            if (firstAlternative || (result.met == true && combined.met != true)) {
                combined = result;
                combined.paths.clear();
            }
            firstAlternative = false;
            if (result.met != true) return;
            std::vector<ProofPath> scratch;
            for (auto path : proofPaths(result, scratch)) {
                for (const auto* fact : path.facts)
                    if (std::find(witnesses.begin(), witnesses.end(), fact) == witnesses.end()) witnesses.push_back(fact);
                combined.paths.push_back(std::move(path));
            }
        };
        evaluateAlternative(original);
        for (const auto& check : alternatives->second) evaluateAlternative(check);
        indexed.at(at) = original;
        if (combined.met == true) {
            // The final reference is narrowed to the chosen path below.
            auto allWitnesses = combined;
            allWitnesses.proof = std::move(witnesses);
            const auto all = condition(node, allWitnesses);
            detail["factIds"] = all.at("factIds");
            detail["evidence"] = all.at("evidence");
        }
        conditions.push_back(std::move(detail));
        trace.push_back(std::move(validation));
        return combined;
    };
    // Validation may discover a source-backed fact while visiting a later
    // leaf. Evaluate the condition tree against the resulting evidence set
    // so an earlier compatible leaf can use the same fact as well.
    const auto initialFactCount = evidence.facts.size();
    // Recording a quote can also link an existing fact to a cause or injury.
    // Such changes affect origin compatibility even when no fact was appended.
    struct FactScope {
        std::string injury;
        Strings parents;
        bool eligible;
        Json refs;
    };
    std::vector<FactScope> initialScopes;
    if (evidenceDriven)
        for (const auto& fact : evidence.facts)
            initialScopes.push_back({fact.injuryEntity, fact.parents, fact.eligible, fact.refs});
    const auto initialDiagnostics = decision.diagnostics;
    auto met = evaluateModel(root);
    bool scopeChanged = evidence.facts.size() != initialFactCount;
    if (evidenceDriven && !scopeChanged)
        for (size_t i = 0; i < initialScopes.size(); ++i)
            if (initialScopes[i].injury != evidence.facts[i].injuryEntity ||
                initialScopes[i].parents != evidence.facts[i].parents ||
                initialScopes[i].eligible != evidence.facts[i].eligible ||
                initialScopes[i].refs != evidence.facts[i].refs) {
                scopeChanged = true;
                break;
            }
    if (evidenceDriven && scopeChanged) {
        met = {};
        index = 0;
        conditions = Json::array();
        trace = Json::array();
        const auto discoveredMeasurements = decision.diagnostics.value("targetedMeasurements", Json::array());
        decision.diagnostics = initialDiagnostics;
        met = evaluateModel(root);
        for (const auto& measurement : discoveredMeasurements) {
            auto& retained = decision.diagnostics["targetedMeasurements"];
            if (retained.is_null()) retained = Json::array();
            if (std::find(retained.begin(), retained.end(), measurement) == retained.end())
                retained.push_back(measurement);
        }
    }
    if (evidenceDriven)
        decision.diagnostics["conditionValidation"] = std::move(trace);
    if (!indexed.empty() && indexed.rbegin()->first >= index)
        return reject("unknown_condition_id");
    if (met.met != true) {
        if (evidenceDriven && !met.met.has_value()) {
            size_t leafIndex = 0;
            std::function<bool(const Json&)> independentlyProven = [&](const Json& node) {
                const auto op = node.at("op").get<std::string>();
                if (op != "all" && op != "any") {
                    const auto at = leafIndex++;
                    return at < conditions.size() && conditions.at(at).value("met", Json(nullptr)) == true;
                }
                bool result = op == "all" && !node.at("children").empty();
                for (const auto& child : node.at("children")) {
                    const bool proven = independentlyProven(child);
                    result = op == "all" ? result && proven : result || proven;
                }
                return result;
            };
            const bool binding = independentlyProven(root);
            decision.diagnostics["conditionValidation"].push_back({{"conditionId", id},
                {"reason", binding ? "condition_or_injury_binding_unresolved" : "condition_evidence_incomplete"}});
        }
        return decision;
    }
    const auto disputed = disputedFactIds(evidence);
    auto disputedProof = [&](const std::vector<const Fact*>& facts) {
        return std::any_of(facts.begin(), facts.end(), [&](const Fact* fact) { return disputed.count(fact->id) != 0; });
    };
    // Keep a complete alternative together even when several measurements
    // independently satisfy a single leaf. Their thresholds may differ.
    if (evidenceDriven) {
        std::vector<ProofPath> scratch;
        for (const auto& path : proofPaths(met, scratch))
            if (!disputedProof(path.facts)) {
                met.proof = path.facts;
                met.leaves = path.leaves;
                break;
            }
    }
    // Alternatives are evaluated for diagnostics, but only the branch used
    // by the proof belongs in the reference passed to global comparison.
    const auto evaluatedConditions = std::move(conditions);
    auto pathConditions = [&](const ProofPath& path) {
    Json selectedConditions = Json::array();
    for (auto index : path.leaves) {
        if (index >= evaluatedConditions.size())
            continue;
        auto detail = evaluatedConditions.at(index);
        Check selected{true};
        for (const auto* fact : path.facts)
            if (std::find(detail.at("factIds").begin(), detail.at("factIds").end(), Json(fact->id)) !=
                detail.at("factIds").end())
                selected.proof.push_back(fact);
        auto grounded = condition({{"conditionText", detail.at("condition")}}, selected);
        detail["factIds"] = grounded.at("factIds");
        detail["evidence"] = grounded.at("evidence");
        const auto& node = *leaves.at(index);
        if (evidenceDriven && node.contains("predicate"))
            for (const auto* fact : selected.proof) {
                if (!fact->number || !fitsMeasurement(node.at("predicate"), *fact, evidence.facts)) continue;
                const auto age = ages.find(fact->event);
                const auto effective = threshold(node, age == ages.end() ? EventAges{} : age->second);
                if (!effective) continue;
                const auto& predicate = node.at("predicate");
                Json requirement = {{"field", predicate.at("field")}, {"operator", predicate.at("operator")},
                    {"value", *effective}};
                if (predicate.contains("unit")) requirement["unit"] = predicate.at("unit");
                if (predicate.contains("distinctMinimum")) requirement["distinctMinimum"] = predicate.at("distinctMinimum");
                if (predicate.contains("limbGroups")) requirement["limbGroups"] = predicate.at("limbGroups");
                if (node.contains("ageAdjustment")) {
                    requirement["standardValue"] = predicate.at("value");
                    requirement["ageAdjustment"] = node.at("ageAdjustment");
                }
                detail["verifiedRequirement"] = std::move(requirement);
                break;
            }
        selectedConditions.push_back(std::move(detail));
    }
    return selectedConditions;
    };
    conditions = pathConditions({met.proof, met.leaves});
    Json otherProofs = Json::array();
    if (met.paths.size() > 1) {
        std::set<std::string> signatures{conditions.dump()};
        for (const auto& path : met.paths) {
            if (disputedProof(path.facts)) continue;
            auto alternative = pathConditions(path);
            if (signatures.insert(alternative.dump()).second) otherProofs.push_back(std::move(alternative));
        }
    }
    if (evidenceDriven && !evidence.conflicts.empty() && disputedProof(met.proof)) {
        decision.diagnostics["conditionValidation"].push_back(
            {{"conditionId", id}, {"reason", "conflicting_evidence"}});
        return decision;
    }
    decision.grade = found->at("grade");
    decision.status = "preliminary";
    decision.refs.push_back({{"id", id}, {"grade", found->at("grade")}, {"text", found->at("text")},
                             {"category", found->at("category")}, {"sourceUrl", standard.document.at("standard").at("sourceUrl")},
                             {"relation", "supports"}, {"conditions", conditions},
                             {"evidence", ""}, {"reasoning", "模型逐条件核对并通过原文与明确条件校验。"}});
    if (!otherProofs.empty()) decision.refs.back()["proofAlternatives"] = std::move(otherProofs);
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
    const auto ages = eventAges(evidence);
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
