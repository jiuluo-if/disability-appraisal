#include "appraisal.hpp"
#include <algorithm>
#include <unicode/locid.h>
#include <unicode/unistr.h>

namespace appraisal {
const std::vector<Strings>& injuryTypeGroups() {
    static const std::vector<Strings> types = {
        {"骨折", "骨裂", "骨皮质连续性中断"}, {"脱位", "脱臼"}, {"穿孔", "穿破"}, {"挫伤"}, {"擦伤", "擦创"},
        {"刺伤", "刺创"}, {"砍伤", "砍创"}, {"断裂"}, {"破裂"}, {"异物", "碎片", "弹片"}};
    return types;
}
bool linkedFactForPassage(const Evidence& evidence, const std::string& factId, const std::string& passageId,
                          const std::string& quote) {
    const auto fact = std::find_if(evidence.facts.begin(), evidence.facts.end(),
                                   [&](const Fact& f) { return f.id == factId; });
    if (fact == evidence.facts.end())
        return false;
    auto inPassage = [&](const Fact& f) {
        return std::any_of(f.refs.begin(), f.refs.end(), [&](const Json& ref) {
            return ref.value("passageId", std::string{}) == passageId;
        });
    };
    // Sharing a passage does not establish that the fact supports the quoted
    // observation. Require an overlapping finding before accepting its link.
    if (fact->eligible && inPassage(*fact) && !quote.empty() && !fact->evidence.empty() &&
        (contains(fact->evidence, quote) || contains(quote, fact->evidence)))
        return true;
    if (!fact->eligible || fact->injuryEntity.empty() || fact->event.empty() || fact->event.front() == 'U' || quote.empty())
        return false;
    return std::any_of(evidence.facts.begin(), evidence.facts.end(), [&](const Fact& anchor) {
        return anchor.eligible && anchor.injuryEntity == fact->injuryEntity && anchor.event == fact->event &&
               inPassage(anchor) && !anchor.evidence.empty() &&
               (contains(anchor.evidence, quote) || contains(quote, anchor.evidence));
    });
}
namespace {
bool boundary(UChar c) { return c == u'。' || c == u';' || c == u',' || c == u'\n'; }

bool retrospective(const std::string& text) {
    return !matches(
                text,
                R"(既往(?:史)?|既有|历史(?:病历|手术|病史|资料)|陈旧|原有|此前|曾(?:经|于|在|行|接受|做过|做|切除|修补|施行))",
                1)
                .empty();
}

bool oneUndatedInjury(const Material& material) {
    int count = 0, impacts = 0;
    static constexpr char pattern[] =
        R"(因(?:车祸|交通事故|机动车事故|车辆事故)(?:后)?(?:导致|造成)?(?:受伤|致伤|外伤|摔伤|撞伤)|(?:本次|此次|当前)(?:交通)?(?:事故|外伤|受伤|损伤)|(?:车祸|交通事故|外伤|刺伤|刀伤|刀刺伤|砍伤|击伤|摔伤|坠落伤|撞伤|压伤|烧伤|烫伤)后|(?:机动车|汽车|车辆|摩托车)(?:相撞|碰撞)后|(?:步行|行走)时?被.{0,12}(?:电动自行车|自行车|机动车|汽车|车辆|摩托车)(?:撞倒|撞击|撞伤)|被(?:汽车|车辆|机动车|摩托车)?撞(?:击)?(?:后(?:倒地|受伤)?|倒地?|伤)|(?:枪击(?:头(?:面)?部|头颈部)?|枪伤|枪弹伤)后|(?:外伤|受伤)致.{0,24}(?:损伤|骨折|创伤)|(?:头(?:面|颈)?部|身体)受伤后|(?:头(?:面|颈)?部|身体)(?:受|遭).{0,10}(?:打伤|击伤|砸伤|击打|殴打)|(?:他人|人)用.{1,12}(?:打伤|击伤|砸伤)(?:头(?:面)?部|面部|面颊|脸颊|口角)|被(?:他人|人)?(?:用|以)?.{1,12}(?:打伤|击伤|砸伤)头(?:面)?部)";
    for (const auto& p : material.passages) {
        if (!p.current || p.source != "description")
            continue;
        for (const auto& cue : matches(p.text, pattern)) {
            const auto prefix = slice16(p.text, std::max(0, cue.start - 64), cue.start);
            const auto local = prefix.substr(prefix.find_last_of(',') + 1);
            if (!retrospective(local) &&
                matches(local, R"((?:未|没有|否认|拟|计划|建议|考虑|可能|若).{0,16}$)", 1).empty())
                ++count;
        }
        count += matches(p.text, R"((?:头(?:面|颈)?部|身体)(?:受击|遭受?打击|被击打|被击中)(?:后)?)").size();
        if (count > 1)
            return false;
        impacts +=
            matches(
                p.text,
                R"((?:头(?:面|颈)?部|身体|面部|躯干|[额顶颞枕肩胸背腹腰臂腿手足]部).{0,12}被.{1,12}击中|被.{1,12}击中(?:头(?:面|颈)?部|身体|面部|躯干|[额顶颞枕肩胸背腹腰臂腿手足]部))")
                .size();
    }
    return count ? count == 1 : impacts == 1;
}
} // namespace

Match quotedClause(const std::string& source, const Match& quote) {
    auto s = icu::UnicodeString::fromUTF8(source);
    int left = quote.start, right = quote.end;
    while (left > 0 && !boundary(s[left - 1]))
        --left;
    while (right < s.length() && !boundary(s[right]))
        ++right;
    if (right - left > 1000) {
        int spare = 1000 - std::min(quote.end - quote.start, 1000);
        left = std::clamp(quote.start - spare / 2, left, right - 1000);
        right = left + 1000;
    }
    const auto raw = slice16(source, left, right);
    const auto text = trimInput(raw);
    left += length16(raw.substr(0, raw.find(text)));
    return {{text}, left, left + length16(text)};
}

// The JS normalizers that supply a phrase without a position resolve its first occurrence.
Match firstQuotedClause(const std::string& source, const std::string& phrase) {
    auto pos = source.find(phrase);
    if (pos == std::string::npos || phrase.empty())
        return {{phrase}, -1, -1};
    int start = length16(source.substr(0, pos));
    return quotedClause(source, {{phrase}, start, start + length16(phrase)});
}

namespace {
icu::UnicodeString citationText(const std::string& text) {
    auto normalized = icu::UnicodeString::fromUTF8(normalize(text));
    normalized.findAndReplace(icu::UnicodeString(u" "), icu::UnicodeString());
    return normalized.toLower(icu::Locale::getRoot());
}

bool citedInEveryOccurrence(const icu::UnicodeString& source, const icu::UnicodeString& quote,
                            const std::string& marker) {
    if (quote.isEmpty())
        return false;
    auto sentenceStart = [&](int pos) {
        while (pos > 0 && source[pos - 1] != u'。' && source[pos - 1] != u'!' && source[pos - 1] != u'?' &&
               source[pos - 1] != u';' && source[pos - 1] != u'\n')
            --pos;
        return pos;
    };
    auto marked = [&](int start, int end) {
        std::string text;
        source.tempSubStringBetween(start, end).toUTF8String(text);
        return !matches(text, marker, 1).empty();
    };
    int at = source.indexOf(quote);
    if (at < 0)
        return false;
    while (at >= 0) {
        const int start = sentenceStart(at);
        if (!marked(start, at) &&
            !(start > 0 && source[start - 1] == u'\n' && marked(sentenceStart(start - 1), start - 1)))
            return false;
        at = source.indexOf(quote, at + quote.length());
    }
    return true;
}

Json quotePositions(const Source& source, const std::string& quote) {
    Json positions = Json::array();
    const auto value = icu::UnicodeString::fromUTF8(quote);
    const auto text = icu::UnicodeString::fromUTF8(source.text);
    if (value.isEmpty())
        return positions;
    for (int pos = text.indexOf(value); pos >= 0 && positions.size() <= 200;
         pos = text.indexOf(value, pos + value.length()))
        positions.push_back({{"normalizedStart", pos}, {"normalizedEnd", pos + value.length()}});
    return positions;
}
void appendReference(Json& list, const Json& ref) {
    if (std::find(list.begin(), list.end(), ref) == list.end())
        list.push_back(ref);
}
} // namespace

std::optional<Evidence> filterQuotedEvidence(const Evidence& extracted, const std::vector<Source>& sources) {
    static const std::pair<std::string, std::string> markers[] = {
        {R"(标准原文|标准条文|条文原文|条款原文|(?:引用|摘录|照录)了?(?:标准|条文|条款)|(?:引用|摘录|照录)了?《[^》]{1,64}(?:标准|分级)[^》]*》|《[^》]{1,64}(?:标准|分级)[^》]*》第[^。!?;]{0,16}(?:条|款|项|附录|表):?)",
         "引用的标准或条款原文不是受检者的检查事实，已移除；请补充病例本身的诊疗或检查记录。"},
        {R"((?:原|既往|既有|此前|之前|上次|前次)的?(?:鉴定|评定)(?:意见|结论|结果)|(?:伤情|伤残)鉴定结论|鉴定结论|鉴定意见(?:记载|认为|认定|结论|为|:))",
         "原鉴定意见或结论不能替代受检者的原始检查事实，已移除；请补充相关诊疗、影像或查体记录。"}};
    std::map<std::string, std::string> texts;
    for (const auto& source : sources) {
        auto& text = texts[source.id == "description" ? "description" : "image"];
        if (!text.empty())
            text += '\n';
        text += source.text;
    }
    std::set<std::string> removed;
    Strings warnings;
    for (const auto& [kind, text] : texts) {
        if (!hasAny(text, {"原文", "条文", "条款", "标准", "分级", "鉴定", "评定"}))
            continue;
        const auto normalized = citationText(text);
        for (const auto& [marker, warning] : markers) {
            if (matches(text, marker, 1).empty())
                continue;
            for (const auto& fact : extracted.facts)
                if ((kind == "description") == (fact.source == "description") &&
                    citedInEveryOccurrence(normalized, citationText(fact.evidence), marker)) {
                    removed.insert(fact.id);
                    appendUnique(warnings, warning);
                }
        }
    }
    if (removed.empty())
        return std::nullopt;
    auto filtered = extracted;
    auto& facts = filtered.facts;
    facts.erase(std::remove_if(facts.begin(), facts.end(), [&](const Fact& f) { return removed.count(f.id); }),
                facts.end());
    for (auto& warning : warnings)
        appendUnique(filtered.warnings, warning);
    return filtered;
}

void resolveSourceReferences(Evidence& evidence, const std::vector<Source>& sources) {
    std::map<std::string, const Source*> bySource;
    for (const auto& source : sources)
        bySource.emplace(source.id, &source);
    std::map<std::string, const Fact*> byId;
    for (auto& f : evidence.facts) {
        byId.emplace(f.id, &f);
        if (f.measurementAt >= 0 || f.field.rfind("scoped_", 0) == 0)
            continue;
        Json resolved = Json::array();
        for (auto r : f.refs) {
            const auto& source = *bySource.at(r.at("sourceId").get<std::string>());
            auto positions = quotePositions(source, r.at("evidence"));
            if (positions.empty()) {
                appendUnique(f.unpositionedQuotes, r["evidence"].get<std::string>());
                appendUnique(evidence.warnings, "部分事实来源无法对应到原始页面，已移除无效来源链接。");
                continue;
            }
            r.erase("positions");
            r.erase("normalizedStart");
            r.erase("normalizedEnd");
            if (positions.size() == 1)
                r.update(positions[0]);
            else {
                if (positions.size() > 200) {
                    positions.erase(positions.end() - 1);
                    r["positionsComplete"] = false;
                    f.eligible = false;
                }
                r["positions"] = std::move(positions);
            }
            appendReference(resolved, r);
        }
        f.refs = std::move(resolved);
    }
    for (auto& f : evidence.facts)
        for (const auto& id : f.parents)
            if (auto parent = byId.find(id); parent != byId.end())
                for (const auto& ref : parent->second->refs)
                    appendReference(f.refs, ref);
}

// Canonical model findings can repeat a parser finding with a longer, overlapping quotation.
void mergeClinicalFindings(Evidence& evidence) {
    auto addQualifiers = [](const std::string& text, std::set<std::string>& qualifiers) {
        auto remainder = text;
        for (const auto& [phrase, marker] : std::vector<std::pair<std::string, std::string>>{
                 {"非开放性", "not_open"}, {"不完全性", "incomplete"}, {"非完全性", "incomplete"}}) {
            for (auto at = remainder.find(phrase); at != std::string::npos; at = remainder.find(phrase, at)) {
                qualifiers.insert(marker);
                remainder.erase(at, phrase.size());
            }
        }
        if (contains(remainder, "开放性")) qualifiers.insert("open");
        if (contains(remainder, "闭合性")) qualifiers.insert("closed");
        if (contains(remainder, "完全性")) qualifiers.insert("complete");
    };
    auto conflictingQualifiers = [](const std::set<std::string>& q) {
        return (q.count("open") && (q.count("closed") || q.count("not_open"))) ||
               (q.count("complete") && q.count("incomplete"));
    };
    // A model's batch-local ID is a proposal. Build the evidence attributes
    // per observation before deciding which observations can be linked.
    struct ProposedEntity {
        std::set<std::string> events, sides, sites, injuries, qualifiers;
        std::vector<const Fact*> facts;
    };
    std::map<std::string, ProposedEntity> proposed;
    std::map<const Fact*, ProposedEntity> individual;
    auto siteName = [](std::string site) {
        site = normalize(site);
        for (const auto* side : {"左侧", "右侧", "左", "右"})
            if (site.rfind(side, 0) == 0) {
                site.erase(0, std::string(side).size());
                break;
            }
        return site;
    };
    auto describe = [&](const Fact& f, ProposedEntity& entity) {
        entity.facts.push_back(&f);
        addQualifiers(f.evidence, entity.qualifiers);
        if (!f.event.empty() && f.event.front() != 'U') entity.events.insert(f.event);
        auto side = [&](const std::string& text) {
            const bool left = contains(text, "左") || text == "left";
            const bool right = contains(text, "右") || text == "right";
            if (left) entity.sides.insert("left");
            if (right) entity.sides.insert("right");
        };
        side(f.side);
        if (f.attributes.contains("anatomy") && f.attributes.at("anatomy").is_string()) {
            const auto site = f.attributes.at("anatomy").get<std::string>();
            side(site);
            if (!siteName(site).empty()) entity.sites.insert(siteName(site));
        } else if (f.field == "anatomical_site" && f.value.is_string()) {
            const auto site = f.value.get<std::string>();
            side(site);
            if (!siteName(site).empty()) entity.sites.insert(siteName(site));
        }
        if (f.attributes.contains("injury") && f.attributes.at("injury").is_string()) {
            const auto injury = normalize(f.attributes.at("injury").get<std::string>());
            if (!injury.empty()) entity.injuries.insert(injury);
        } else if (f.field == "injury_type" && f.value.is_string()) {
            const auto injury = normalize(f.value.get<std::string>());
            if (!injury.empty() && contains(f.evidence, injury)) entity.injuries.insert(injury);
        }
    };
    auto combine = [](ProposedEntity a, const ProposedEntity& b) {
        for (auto member : {&ProposedEntity::events, &ProposedEntity::sides, &ProposedEntity::sites,
                            &ProposedEntity::injuries, &ProposedEntity::qualifiers})
            (a.*member).insert((b.*member).begin(), (b.*member).end());
        a.facts.insert(a.facts.end(), b.facts.begin(), b.facts.end());
        return a;
    };
    for (const auto& f : evidence.facts)
        if (f.eligible && !f.injuryEntity.empty()) {
            describe(f, individual[&f]);
            proposed[f.injuryEntity] = combine(std::move(proposed[f.injuryEntity]), individual.at(&f));
        }
    auto incompatible = [](const std::set<std::string>& values) {
        for (const auto& a : values)
            for (const auto& b : values)
                if (!contains(a, b) && !contains(b, a)) return true;
        return false;
    };
    auto incompatibleInjuries = [&](const std::set<std::string>& values) {
        for (const auto& a : values)
            for (const auto& b : values) {
                if (contains(a, b) || contains(b, a)) continue;
                if ((contains(a, "开放性") && contains(b, "闭合性")) ||
                    (contains(a, "闭合性") && contains(b, "开放性")) ||
                    (contains(a, "不完全性") && contains(b, "完全性") && !contains(b, "不完全性")) ||
                    (contains(b, "不完全性") && contains(a, "完全性") && !contains(a, "不完全性")))
                    return true;
                bool sameType = false;
                for (const auto& group : injuryTypeGroups()) {
                    auto has = [&](const std::string& text) {
                        return std::any_of(group.begin(), group.end(), [&](const auto& term) { return contains(text, term); });
                    };
                    sameType |= has(a) && has(b);
                }
                if (!sameType) return true;
            }
        return false;
    };
    auto connected = [&](const Fact& a, const Fact& b, const ProposedEntity& entity, const ProposedEntity& original) {
        if (a.source != b.source || a.event != b.event || a.evidence.empty() || b.evidence.empty())
            return false;
        auto positions = [](const Fact& fact) {
            std::set<std::pair<int, int>> result;
            for (const auto& ref : fact.refs) {
                if (ref.value("sourceId", fact.source) != fact.source || !ref.value("positionsComplete", true))
                    continue;
                auto add = [&](const Json& position) {
                    if (position.contains("normalizedStart") && position.contains("normalizedEnd"))
                        result.emplace(position.at("normalizedStart").get<int>(), position.at("normalizedEnd").get<int>());
                };
                if (ref.contains("positions"))
                    for (const auto& position : ref.at("positions")) add(position);
                else
                    add(ref);
            }
            return result;
        };
        const auto ap = positions(a), bp = positions(b);
        if (ap.size() > 1 || bp.size() > 1 || (ap.empty() != bp.empty()) ||
            (ap.empty() && (!a.refs.empty() || !b.refs.empty())))
            return false;
        const auto& longer = a.evidence.size() >= b.evidence.size() ? a.evidence : b.evidence;
        const auto& shorter = a.evidence.size() >= b.evidence.size() ? b.evidence : a.evidence;
        auto siteIn = [](const std::string& text, const ProposedEntity& e) {
            return std::any_of(e.sites.begin(), e.sites.end(), [&](const auto& term) { return contains(text, term); });
        };
        auto injuryIn = [](const std::string& text, const ProposedEntity& e) {
          return std::any_of(e.injuries.begin(), e.injuries.end(),
            [&](const auto& term) {
                if (contains(text, term)) return true;
                for (const auto& group : injuryTypeGroups()) {
                    const auto mentions = [&](const std::string& text) {
                        return std::any_of(group.begin(), group.end(), [&](const auto& word) { return contains(text, word); });
                    };
                    if (mentions(term) && mentions(text)) return true;
                }
                return false;
            });
        };
        if (hasAny(a.evidence, {",", "，", "。", ";", "；", "\n", "另见", "另有", "另一处", "另处",
                                "分别", "伴", "合并", "并见", "同时见"}) ||
            hasAny(b.evidence, {",", "，", "。", ";", "；", "\n", "另见", "另有", "另一处", "另处",
                                "分别", "伴", "合并", "并见", "同时见"}))
            return false;
        if (!contains(longer, shorter)) {
            // A later, explicitly attributed finding can refer to the same
            // localized injury without repeating the diagnosis verbatim.
            const bool aNames = siteIn(a.evidence, entity) && injuryIn(a.evidence, entity);
            const bool bNames = siteIn(b.evidence, entity) && injuryIn(b.evidence, entity);
            if (!aNames || !bNames ||
                (!hasAny(a.evidence, {"该骨折", "该损伤", "所致", "导致", "遗留", "继发"}) &&
                 !hasAny(b.evidence, {"该骨折", "该损伤", "所致", "导致", "遗留", "继发"})))
                return false;
            for (const auto& [id, other] : proposed) {
                (void)id;
                if (&other == &original || !other.events.count(a.event)) continue;
                if (siteIn(a.evidence, other) && injuryIn(a.evidence, other) &&
                    siteIn(b.evidence, other) && injuryIn(b.evidence, other))
                    return false;
            }
            for (const auto* other : original.facts) {
                if (other == &a || other == &b || !siteIn(other->evidence, entity) || !injuryIn(other->evidence, entity))
                    continue;
                const auto op = positions(*other);
                if (op.empty() || ap.empty() || bp.empty() ||
                    (op != ap && op != bp))
                    return false;
            }
            if (!ap.empty()) {
                const int gap = std::max(ap.begin()->first, bp.begin()->first) -
                                std::min(ap.begin()->second, bp.begin()->second);
                if (gap >= 0 && gap <= 240) return true;
            }
            return false;
        }
        if (!siteIn(longer, entity) || !injuryIn(longer, entity))
            return false;
        // When source positions are available, identical wording at distinct
        // positions cannot establish a shared occurrence.
        return ap.empty() || (ap.begin()->first < bp.begin()->second && bp.begin()->first < ap.begin()->second);
    };
    std::set<std::string> entityIds;
    for (const auto& [id, entity] : proposed) {
        (void)entity;
        entityIds.insert(id);
    }
    std::map<const Fact*, std::string> partitions;
    size_t nextPartition = 10000;
    auto compatible = [&](const ProposedEntity& e) {
        return e.events.size() <= 1 && e.sides.size() <= 1 && !conflictingQualifiers(e.qualifiers) &&
               !incompatible(e.sites) && !incompatibleInjuries(e.injuries);
    };
    for (const auto& [id, entity] : proposed) {
        if (entity.facts.size() == 1) {
            if (!compatible(entity)) partitions[entity.facts.front()] = "";
            continue;
        }
        // Split an unsupported model grouping into independently witnessed
        // components. Check compatibility on the growing component so an
        // unsided observation cannot bridge conflicting injuries.
        std::set<size_t> remaining;
        for (size_t i = 0; i < entity.facts.size(); ++i) remaining.insert(i);
        bool firstComponent = true;
        while (!remaining.empty()) {
            std::vector<size_t> component{*remaining.begin()};
            ProposedEntity local = individual.at(entity.facts[component.front()]);
            remaining.erase(remaining.begin());
            for (size_t cursor = 0; cursor < component.size(); ++cursor) {
                for (auto it = remaining.begin(); it != remaining.end();) {
                    auto candidate = combine(local, individual.at(entity.facts[*it]));
                    auto pair = combine(individual.at(entity.facts[component[cursor]]), individual.at(entity.facts[*it]));
                    if (compatible(candidate) && connected(*entity.facts[component[cursor]], *entity.facts[*it], pair, entity)) {
                        component.push_back(*it);
                        local = std::move(candidate);
                        it = remaining.erase(it);
                    } else ++it;
                }
            }
            std::string componentId;
            if (compatible(local) && !local.sites.empty() && !local.injuries.empty() && component.size() > 1) {
                if (firstComponent) {
                    componentId = id;
                    firstComponent = false;
                } else {
                    do {
                        componentId = id.substr(0, id.rfind(':') + 1) + "I" + std::to_string(nextPartition++);
                    } while (entityIds.count(componentId));
                    entityIds.insert(componentId);
                }
            }
            for (auto i : component)
                partitions[entity.facts[i]] = componentId;
        }
    }
    for (auto& f : evidence.facts) {
        if (f.injuryEntity.empty())
            continue;
        if (auto part = partitions.find(&f); part != partitions.end())
            f.injuryEntity = part->second;
        if (f.injuryEntity.empty())
            continue;
        const auto found = proposed.find(f.injuryEntity);
        // Connected observations already have a shared localized witness.
        // A shorter functional quote need not repeat the anatomical site.
        bool siteGrounded = found == proposed.end() || found->second.facts.size() > 1;
        if (found != proposed.end() && found->second.facts.size() <= 1)
            for (const auto& site : found->second.sites)
                siteGrounded |= contains(f.evidence, site);
        if (!siteGrounded)
            f.injuryEntity.clear();
    }

    std::vector<Fact> merged;
    std::map<std::string, std::string> aliases;
    std::map<std::string, std::string> entityAliases;
    auto canonicalEntity = [&](std::string id) {
        while (entityAliases.count(id))
            id = entityAliases.at(id);
        return id;
    };
    auto distinctInBatch = [](const Fact& a, const Fact& b) {
        if (a.injuryEntity.empty() || b.injuryEntity.empty() || a.injuryEntity == b.injuryEntity)
            return false;
        return a.injuryEntity.substr(0, a.injuryEntity.rfind(':')) ==
               b.injuryEntity.substr(0, b.injuryEntity.rfind(':'));
    };
    for (auto& f : evidence.facts) {
        auto prior = merged.end();
        // Exact cross-report identity requires an established event and the same
        // finding, side, measurement and assertion. Keep every source reference.
        if (!f.event.empty() && f.event.front() != 'U' && !f.evidence.empty() && f.parents.empty())
            prior = std::find_if(merged.begin(), merged.end(), [&](const Fact& item) {
                return item.source != f.source && item.event == f.event && item.field == f.field &&
                       item.value == f.value && item.evidence == f.evidence && item.side == f.side &&
                       item.attributes.value("anatomy", Json(nullptr)) == f.attributes.value("anatomy", Json(nullptr)) &&
                       item.number == f.number && item.unit == f.unit && item.certainty == f.certainty &&
                       item.parents.empty() && !distinctInBatch(item, f);
            });
        if (prior == merged.end() && f.field == "clinical_finding" && f.source == "description" && f.eligible)
            prior = std::find_if(merged.begin(), merged.end(), [&](const Fact& item) {
                return item.field == f.field && item.value == f.value && item.source == f.source &&
                       item.event == f.event && item.eligible && item.evidence == f.evidence &&
                       item.side == f.side && item.certainty == f.certainty && !distinctInBatch(item, f) &&
                       (item.injuryEntity.empty() || f.injuryEntity.empty() || item.injuryEntity == f.injuryEntity);
            });
        if (prior == merged.end()) {
            merged.push_back(std::move(f));
            continue;
        }
        aliases.emplace(f.id, prior->id);
        prior->injuryEntity = canonicalEntity(prior->injuryEntity);
        const auto entity = canonicalEntity(f.injuryEntity);
        if (prior->injuryEntity.empty())
            prior->injuryEntity = entity;
        else if (!entity.empty() && prior->injuryEntity != entity)
            entityAliases[entity] = prior->injuryEntity;
        if (f.eligible && !prior->eligible) {
            prior->eligible = true;
            prior->source = f.source;
        }
        if (f.certainty == "observed" ||
            (prior->certainty != "observed" && f.evidence.size() > prior->evidence.size())) {
            prior->evidence = f.evidence;
            prior->certainty = f.certainty;
        }
        for (const auto& ref : f.refs)
            appendReference(prior->refs, ref);
        for (const auto& id : f.sourceFactIds)
            appendUnique(prior->sourceFactIds, id);
        for (const auto& attr : f.attributes.items())
            if (!prior->attributes.contains(attr.key()))
                prior->attributes[attr.key()] = attr.value();
    }
    evidence.facts = std::move(merged);
    // A missing model ID need not erase a directly localized diagnosis.
    // Anchor only the exact source occurrence. Unknown events and separate
    // reports remain separate until an explicit relationship is established.
    using Occurrence = std::tuple<std::string, int, std::string>;
    auto occurrence = [](const Fact& f) -> std::optional<std::pair<Occurrence, std::pair<std::string, std::string>>> {
        const bool measuredWound = f.number && (f.field == "wound_length_cm" || f.field.rfind("skin_", 0) == 0);
        if (!f.eligible || (!measuredWound && (!f.value.is_string() ||
            (f.field != "diagnosis" && f.field != "imaging_finding" &&
             f.field != "injury_type" && f.field != "clinical_finding"))))
            return {};
        const auto finding = measuredWound ? f.evidence : normalize(f.value.get<std::string>());
        const auto site = explicitInjurySite(finding);
        const auto at = f.evidence.find(finding);
        if (!site || finding.empty() || at == std::string::npos ||
            f.evidence.find(finding, at + finding.size()) != std::string::npos)
            return {};
        const auto siteAt = finding.find(site->first);
        if (siteAt == std::string::npos)
            return {};
        std::set<int> positions;
        for (const auto& ref : f.refs)
            if (ref.contains("normalizedStart"))
                positions.insert(ref.at("normalizedStart").get<int>() +
                                 length16(f.evidence.substr(0, at + siteAt)));
        if (positions.size() != 1)
            return {};
        return std::make_pair(Occurrence{f.source, *positions.begin(), site->first + ":" + site->second}, *site);
    };
    std::map<Occurrence, std::set<std::string>> anchors;
    std::set<std::string> usedEntities;
    for (const auto& f : evidence.facts)
        if (!f.injuryEntity.empty())
            usedEntities.insert(f.injuryEntity);
    size_t nextLocal = 0;
    for (const auto& f : evidence.facts)
        if (const auto local = occurrence(f)) {
            auto& ids = anchors[local->first];
            if (!f.injuryEntity.empty())
                ids.insert(f.injuryEntity);
        }
    for (auto& f : evidence.facts) {
        if (!f.injuryEntity.empty())
            continue;
        const auto local = occurrence(f);
        if (!local)
            continue;
        auto& ids = anchors[local->first];
        if (ids.empty()) {
            std::string id;
            do {
                id = f.source + ":local:I" + std::to_string(++nextLocal);
            } while (usedEntities.count(id));
            usedEntities.insert(id);
            ids.insert(id);
        }
        if (ids.size() != 1)
            continue;
        f.injuryEntity = *ids.begin();
        const auto finding = f.number ? f.evidence : normalize(f.value.get<std::string>());
        if (f.side.empty()) {
            if (contains(finding, "左")) f.side = "left";
            else if (contains(finding, "右")) f.side = "right";
        }
        if (!f.attributes.contains("anatomy"))
            f.attributes["anatomy"] = local->second.first;
        if (!f.attributes.contains("injury"))
            f.attributes["injury"] = f.number ? local->second.second : finding;
    }
    // Link reports only through a unique, explicit injury signature in the
    // same event. Different entities in one extraction batch remain ambiguous.
    struct Signature {
        std::set<std::string> events, sites, injuries, sides;
        std::set<std::string> siteAttributes, injuryAttributes;
        std::set<std::string> diagnoses, qualifiers;
    };
    auto specificSite = [](const std::string& text) {
        return hasAny(text, {"远端", "近端", "中段", "下壁", "内壁", "外壁", "上壁", "眶底", "骨干", "髁", "颈部"});
    };
    auto injurySignature = [](const std::string& value) {
        const auto normalized = normalize(value);
        for (const auto& group : injuryTypeGroups())
            if (std::find(group.begin(), group.end(), normalized) != group.end())
                return group.front();
        if (const auto localized = explicitInjurySite(normalized)) {
            const auto at = normalized.find(localized->first);
            const auto prefix = normalized.substr(0, at);
            if (prefix.empty() || prefix == "左" || prefix == "右" || prefix == "左侧" || prefix == "右侧") {
                auto signature = normalized.substr(at + localized->first.size());
                for (const auto& group : injuryTypeGroups())
                    if (group.front() == localized->second)
                        for (const auto& term : group) {
                            const auto pos = signature.find(term);
                            if (pos != std::string::npos) {
                                signature.replace(pos, term.size(), group.front());
                                return signature;
                            }
                        }
                if (localized->second == "挫裂伤" || localized->second == "创口") {
                    const auto pos = signature.find("伤口");
                    if (pos != std::string::npos)
                        signature.replace(pos, std::string("伤口").size(), "创口");
                    return signature;
                }
            }
        }
        // Preserve modifiers such as open, closed or comminuted.
        return normalized;
    };
    std::map<std::string, Signature> signatures;
    for (const auto& f : evidence.facts) {
        if (!f.eligible || f.injuryEntity.empty() || f.event.empty() || f.event.front() == 'U')
            continue;
        auto& sig = signatures[canonicalEntity(f.injuryEntity)];
        sig.events.insert(f.event);
        addQualifiers(f.evidence, sig.qualifiers);
        auto addSite = [&](std::string site, std::set<std::string>& sites) {
            site = normalize(site);
            if (contains(site, "左") && !contains(site, "右")) sig.sides.insert("left");
            if (contains(site, "右") && !contains(site, "左")) sig.sides.insert("right");
            for (const auto* side : {"左侧", "右侧", "左", "右"}) {
                const auto at = site.find(side);
                if (at == 0) { site.erase(0, std::string(side).size()); break; }
            }
            if (length16(site) >= 2)
                sites.insert(site);
        };
        if (f.side == "left" || f.side == "左侧" || f.side == "左") sig.sides.insert("left");
        if (f.side == "right" || f.side == "右侧" || f.side == "右") sig.sides.insert("right");
        if (f.attributes.contains("anatomy") && f.attributes.at("anatomy").is_string())
            addSite(f.attributes.at("anatomy").get<std::string>(), sig.siteAttributes);
        if (f.field == "anatomical_site" && f.value.is_string())
            addSite(f.value.get<std::string>(), sig.sites);
        if (f.attributes.contains("injury") && f.attributes.at("injury").is_string())
            sig.injuryAttributes.insert(injurySignature(f.attributes.at("injury").get<std::string>()));
        if (f.field == "injury_type" && f.value.is_string())
            sig.injuries.insert(injurySignature(f.value.get<std::string>()));
        if ((f.field == "diagnosis" || f.field == "imaging_finding") && f.value.is_string()) {
            auto finding = normalize(f.value.get<std::string>());
            // Exact localized diagnoses remain a fallback when dimensions were
            // not extracted. Require side, subregion and injury nature.
            if (contains(f.evidence, finding) && hasAny(finding, {"左", "右"}) &&
                !(contains(finding, "左") && contains(finding, "右")) &&
                specificSite(finding) &&
                hasAny(finding, {"骨折", "破裂", "穿孔", "脱位", "断裂", "挫伤", "撕裂"}))
                sig.diagnoses.insert(finding);
        }
    }
    using InjuryKey = std::tuple<std::string, std::string, std::string>;
    std::map<InjuryKey, std::vector<std::string>> matchesBySignature;
    auto mostSpecific = [](std::set<std::string> values) {
        const auto original = values;
        for (auto it = values.begin(); it != values.end();)
            if (std::any_of(original.begin(), original.end(), [&](const auto& other) {
                    return other != *it && contains(other, *it);
                }))
                it = values.erase(it);
            else
                ++it;
        return values;
    };
    for (const auto& [entity, sig] : signatures) {
        if (sig.events.size() != 1 || sig.sides.size() > 1)
            continue;
        const auto& event = *sig.events.begin();
        const auto sites = mostSpecific(sig.siteAttributes.empty() ? sig.sites : sig.siteAttributes);
        const auto injuries = mostSpecific(sig.injuryAttributes.empty() ? sig.injuries : sig.injuryAttributes);
        // Site, side and event alone cannot distinguish two injuries of the
        // same general type within that site.
        const bool localizedSite = sites.size() == 1 && specificSite(*sites.begin());
        const bool generic = !localizedSite && injuries.size() == 1 &&
            (*injuries.begin() == "创口" || *injuries.begin() == "挫裂伤" ||
             std::any_of(injuryTypeGroups().begin(), injuryTypeGroups().end(), [&](const Strings& group) {
                 return *injuries.begin() == group.front();
             }));
        if (sites.size() == 1 && injuries.size() == 1 && sig.sides.size() == 1 && !generic)
            matchesBySignature[{event, *sig.sides.begin() + ":" + *sites.begin(), *injuries.begin()}].push_back(entity);
        for (const auto& finding : sig.diagnoses)
            matchesBySignature[{event, "diagnosis", finding}].push_back(entity);
    }
    // A repeated extraction of the same localized source occurrence can
    // connect batch-local IDs even for a general site. Distinct positions
    // and competing IDs in one batch remain separate below.
    for (const auto& fact : evidence.facts) {
        if (fact.injuryEntity.empty()) continue;
        const auto found = signatures.find(canonicalEntity(fact.injuryEntity));
        if (found == signatures.end()) continue;
        const auto& sig = found->second;
        if (sig.events.size() != 1 || !sig.events.count(fact.event) || sig.sides.size() > 1 ||
            incompatible(sig.sites) || incompatible(sig.siteAttributes) ||
            incompatibleInjuries(sig.injuries) || incompatibleInjuries(sig.injuryAttributes)) continue;
        if (const auto local = occurrence(fact)) {
                const auto& [source, position, finding] = local->first;
                matchesBySignature[{fact.event, "occurrence:" + source + ":" + std::to_string(position), finding}]
                    .push_back(canonicalEntity(fact.injuryEntity));
        }
    }
    std::map<std::string, std::set<std::string>> rootBatches;
    for (const auto& [entity, sig] : signatures) {
        (void)sig;
        rootBatches[entity].insert(entity.substr(0, entity.rfind(':')));
    }
    for (const auto& [key, entities] : matchesBySignature) {
        (void)key;
        std::map<std::string, std::string> batches;
        bool ambiguous = false;
        for (const auto& raw : entities) {
            const auto entity = canonicalEntity(raw);
            const auto batch = raw.substr(0, raw.rfind(':'));
            auto [it, inserted] = batches.emplace(batch, entity);
            ambiguous |= !inserted && it->second != entity;
        }
        if (ambiguous || batches.size() < 2)
            continue;
        std::set<std::string> roots;
        for (const auto& [batch, entity] : batches) {
            (void)batch;
            roots.insert(canonicalEntity(entity));
        }
        std::set<std::string> combined;
        std::set<std::string> qualifiers;
        for (const auto& root : roots)
        {
            const auto& q = signatures.at(root).qualifiers;
            qualifiers.insert(q.begin(), q.end());
            for (const auto& batch : rootBatches[root])
                if (!combined.insert(batch).second)
                    ambiguous = true;
        }
        if (ambiguous || conflictingQualifiers(qualifiers))
            continue;
        const auto anchor = *roots.begin();
        for (const auto& entity : roots)
            if (entity != anchor)
                entityAliases[entity] = anchor;
        rootBatches[anchor] = std::move(combined);
        signatures[anchor].qualifiers = std::move(qualifiers);
    }
    auto replace = [&](Strings ids) {
        Strings result;
        for (const auto& id : ids)
            appendUnique(result, aliases.count(id) ? aliases.at(id) : id);
        return result;
    };
    for (auto& f : evidence.facts) {
        f.parents = replace(f.parents);
        f.injuryEntity = canonicalEntity(f.injuryEntity);
    }
    for (auto& a : evidence.audit)
        a["normalizedFactIds"] = replace(a["normalizedFactIds"].get<Strings>());
    for (auto& c : evidence.conflicts)
        c["factIds"] = replace(c["factIds"].get<Strings>());
}

namespace {
// A rib ordinal identifies a different bone on each side. The number of bones and the
// number of fracture sites are independent measurements in the original assessment.
void combineRibCounts(Evidence& evidence) {
    std::map<std::tuple<std::string, std::string, std::string>, std::vector<const Fact*>> groups;
    for (const auto& f : evidence.facts)
        if (f.field == "fractured_rib_numbers" && f.eventFromExtraction && f.eligible)
            groups[{f.source, f.event, f.certainty}].push_back(&f);
    std::map<std::string, std::string> removed;
    for (const auto& [key, ordinals] : groups) {
        if (ordinals.size() < 2)
            continue;
        std::set<int> left, right, unsided;
        Strings ids;
        for (auto* f : ordinals) {
            const auto side = std::find_if(evidence.facts.begin(), evidence.facts.end(), [&](const Fact& candidate) {
                return candidate.field == "laterality" && candidate.source == f->source &&
                       candidate.event == f->event && candidate.certainty == f->certainty &&
                       candidate.evidence == f->evidence;
            });
            for (int n : f->value) {
                if (side == evidence.facts.end())
                    unsided.insert(n);
                else {
                    if (side->value == "left" || side->value == "bilateral")
                        left.insert(n);
                    if (side->value == "right" || side->value == "bilateral")
                        right.insert(n);
                }
            }
            ids.push_back(f->id);
        }
        for (int n : left)
            unsided.erase(n);
        for (int n : right)
            unsided.erase(n);
        const auto value = left.size() + right.size() + unsided.size();
        Fact* total = nullptr;
        for (auto& f : evidence.facts) {
            if (f.field != "fractured_rib_count" || f.parents.size() != 1 ||
                std::find(ids.begin(), ids.end(), f.parents[0]) == ids.end())
                continue;
            if (total) {
                removed.emplace(f.id, total->id);
                for (const auto& id : f.sourceFactIds)
                    appendUnique(total->sourceFactIds, id);
            } else
                total = &f;
        }
        if (!total)
            continue;
        total->value = value;
        total->number = value;
        total->parents = ids;
        total->refs = ordinals[0]->refs;
        total->evidence = ordinals[0]->evidence;
    }
    if (removed.empty())
        return;
    for (auto& entry : evidence.audit)
        for (auto& id : entry["normalizedFactIds"])
            if (auto found = removed.find(id.get<std::string>()); found != removed.end())
                id = found->second;
    for (auto& conflict : evidence.conflicts)
        for (auto& id : conflict["factIds"])
            if (auto found = removed.find(id.get<std::string>()); found != removed.end())
                id = found->second;
    evidence.facts.erase(std::remove_if(evidence.facts.begin(), evidence.facts.end(),
                                        [&](const Fact& f) { return removed.count(f.id); }),
                         evidence.facts.end());
}
} // namespace

void linkSourceEvents(Evidence& evidence, const Material& material, const Source& source) {
    if (source.id != "description" || evidence.facts.empty())
        return;
    int unknown = 0;
    // Dated evidence is normalized by field family before unresolved event IDs are allocated.
    std::vector<Fact*> ordered;
    for (auto& f : evidence.facts)
        ordered.push_back(&f);
    auto family = [](const Fact& f) {
        if (f.field.rfind("scoped_", 0) == 0)
            return 0;
        if (f.field == "injury_type" || f.field == "laterality" || f.field == "anatomical_site" ||
            f.field.rfind("fractur", 0) == 0 || f.field == "prior_injury")
            return 1;
        return f.origin == FactOrigin::Model ? 3 : 2;
    };
    std::stable_sort(ordered.begin(), ordered.end(),
                     [&](const Fact* a, const Fact* b) { return family(*a) < family(*b); });
    for (auto* item : ordered) {
        auto& f = *item;
        if (f.source != source.id || f.field == "injury_date" || material.eventStarts.empty())
            continue;
        std::set<std::string> events;
        auto assign = [&](const Json& at) {
            if (!at.contains("normalizedStart"))
                return;
            auto next = material.eventStarts.upper_bound(at.at("normalizedStart").get<int>());
            if (next != material.eventStarts.begin() &&
                (next == material.eventStarts.end() || at.at("normalizedEnd").get<int>() <= next->first))
                events.insert(std::prev(next)->second);
            else if (f.field.rfind("scoped_", 0) == 0)
                events.insert("");
        };
        if (f.field.rfind("scoped_", 0) == 0 || f.field == "joint_function_loss_percent") {
            for (const auto& ref : f.refs) {
                if (ref.contains("positions"))
                    for (const auto& pos : ref["positions"])
                        assign(pos);
                else
                    assign(ref);
            }
        } else {
            for (const auto& pos : quotePositions(source, f.evidence))
                assign(pos);
        }
        f.event = events.size() == 1 && !events.begin()->empty() ? *events.begin() : "U" + std::to_string(++unknown);
    }
    if (material.eventStarts.size() > 1)
        return;
    bool single = material.eventStarts.size() == 1 || oneUndatedInjury(material);
    std::set<std::string> ids;
    for (const auto& f : evidence.facts) {
        if (f.source != source.id || !f.eligible || retrospective(f.evidence) || f.field == "prior_injury")
            continue;
        if (!f.event.empty() && f.event[0] != 'U')
            ids.insert(f.event);
    }
    if (!single || ids.size() > 1)
        return;
    const bool explicitRib =
        single &&
        !matches(
             source.text,
             R"((?:本次|此次|当前|同一次)(?:事故|外伤|受伤|损伤)|(?:受|遭|被(?:他人)?)(?:殴打|拳打|击打|击伤|砍伤|击)后|(?:头(?:面|颈)?部|身体)(?:受击|遭受?打击|被击打|被击中))",
             1)
             .empty() &&
        std::none_of(evidence.facts.begin(), evidence.facts.end(),
                     [](const Fact& f) { return f.field == "prior_injury" && f.certainty == "reported"; });
    bool ageAnchor = false;
    for (const auto& f : evidence.facts)
        if (f.source == source.id && f.origin == FactOrigin::Model && f.eligible &&
            (f.field == "age_at_injury_years" || f.field == "injury_date"))
            ageAnchor = true;
    const auto id = ids.empty() ? std::string("E1") : *ids.begin();
    for (auto& f : evidence.facts)
        if (f.source == source.id && (f.eligible || (f.field.rfind("scoped_", 0) == 0 && single)) &&
            f.field != "prior_injury" && !retrospective(f.evidence) && (f.event.empty() || f.event[0] == 'U') &&
            (f.field.rfind("scoped_", 0) != 0 || (single && material.eventStarts.empty()))) {
            f.event = id;
            if (f.origin == FactOrigin::Model)
                f.eventFromExtraction = true;
            if (ageAnchor &&
                (f.field == "wound_length_cm" || f.field == "aggregate_wound_length_cm" ||
                 f.field.rfind("skin_", 0) == 0 || f.field.rfind("scalp_", 0) == 0))
                f.eventFromExtraction = true;
            if (explicitRib && f.origin == FactOrigin::Parser &&
                (f.field == "injury_type" || f.field == "anatomical_site" || f.field == "laterality" ||
                 f.field == "fractured_rib_numbers" || f.field == "fractured_rib_count" ||
                 f.field == "fracture_site_count"))
                f.eventFromExtraction = true;
        }
    combineRibCounts(evidence);
}
} // namespace appraisal
