#include "appraisal.hpp"
#include "catalog_data.hpp"
#include <algorithm>
#include <cmath>
#include <unicode/brkiter.h>
#include <memory>
#include <unicode/unistr.h>

namespace appraisal {
namespace {
Strings tokens(const std::string& text) {
    thread_local std::unique_ptr<icu::BreakIterator> words = [] {
        UErrorCode status = U_ZERO_ERROR;
        auto result = icu::BreakIterator::createWordInstance(icu::Locale("zh_CN"), status);
        if (U_FAILURE(status))
            throw std::runtime_error(u_errorName(status));
        return std::unique_ptr<icu::BreakIterator>(result);
    }();
    auto unicode = icu::UnicodeString::fromUTF8(normalize(text));
    words->setText(unicode);
    Strings result;
    for (int start = words->first(), end = words->next(); end != icu::BreakIterator::DONE;
         start = end, end = words->next()) {
        if (words->getRuleStatus() < UBRK_WORD_NONE_LIMIT)
            continue;
        std::string term;
        icu::UnicodeString(unicode, start, end - start).toLower().toUTF8String(term);
        result.push_back(std::move(term));
    }
    return result;
}

using Hints = std::vector<std::pair<std::string, Strings>>;
void collectHints(const Json& node, Hints& hints, size_t& count) {
    if (node.contains("factMatch")) {
        const auto& match = node.at("factMatch");
        Strings fields{match.at("field").get<std::string>()};
        for (const auto& field : match.value("fields", Strings{}))
            appendUnique(fields, field);
        for (const auto& field : fields) {
            for (const char* key : {"values", "valueIncludes", "evidenceAliases"}) {
                if (!match.contains(key))
                    continue;
                for (const auto& v : match[key]) {
                    if (count == 80)
                        return;
                    if (!v.is_string() || v.get_ref<const std::string&>().empty())
                        continue;
                    auto it = std::find_if(hints.begin(), hints.end(),
                                           [&](const auto& entry) { return entry.first == field; });
                    if (it == hints.end())
                        it = hints.emplace(hints.end(), field, Strings{});
                    auto& phrases = it->second;
                    if (std::find(phrases.begin(), phrases.end(), v.get_ref<const std::string&>()) == phrases.end()) {
                        phrases.push_back(v);
                        ++count;
                    }
                }
            }
        }
    }
    if (node.contains("children"))
        for (const auto& child : node["children"])
            collectHints(child, hints, count);
}

bool fieldMatches(const Json& node, const Fact& fact) {
    if (node.at("field") == fact.field)
        return true;
    const auto other = node.find("fields");
    if (other != node.end())
        return std::find(other->begin(), other->end(), fact.field) != other->end();
    if (node.at("field") == "aggregate_wound_length_cm" && fact.field == "wound_length_cm" &&
        node.contains("evidenceGroups"))
        for (const auto& group : node.at("evidenceGroups"))
            if (std::find(group.begin(), group.end(), Json("头皮")) != group.end())
                return true;
    if (node.at("field") != "clinical_finding")
        return false;
    static const std::set<std::string> clinical = {"diagnosis", "imaging_finding",       "symptom",
                                                   "treatment", "functional_impairment", "injury_type"};
    return clinical.count(fact.field);
}

bool matchesFacts(const Json& node, const std::vector<Fact>& facts, bool evidenceRecall = false) {
    for (const auto* key : {"factMatch", "confirmedBy", "predicate"}) {
        if (!node.contains(key))
            continue;
        const auto& spec = node.at(key);
        for (const Fact& fact : facts) {
            if (std::string_view(key) == "factMatch" && spec.at("field") == "clinical_finding" &&
                woundSupportsFinding(fact, node.value("conditionText", node.value("sourceText", std::string{}))))
                return true;
            // Retrieval may be broader than verification. Scoped measurement
            // checks in the rule engine still validate unit and anatomy.
            if (evidenceRecall && spec.contains("operator") && fact.number &&
                ((fact.field == "measurement" && spec.value("unit", std::string{}) == fact.unit) ||
                 (spec.at("field") == "fracture_site_count" && fact.field == "fractured_rib_count" &&
                  spec.value("operator", std::string{}) == "gte"))) return true;
            if (evidenceRecall && std::string_view(key) == "factMatch")
                for (const char* list : {"values", "valueIncludes", "evidenceAliases"})
                    if (spec.contains(list))
                        for (const auto& term : spec.at(list))
                            if (term.is_string() && !term.get_ref<const std::string&>().empty() &&
                                contains(fact.evidence, normalize(term.get_ref<const std::string&>()))) return true;
            if (!fieldMatches(spec, fact))
                continue;
            if (spec.contains("operator"))
                return true;
            for (const auto* list : {"values", "valueIncludes", "evidenceAliases"}) {
                if (!spec.contains(list))
                    continue;
                for (const auto& term : spec.at(list)) {
                    auto matchesValue = [&](const Json& value) {
                        return term == value ||
                               (std::string_view(list) == "valueIncludes" && term.is_string() && value.is_string() &&
                                contains(normalize(value.get_ref<const std::string&>()), normalize(term)));
                    };
                    if (std::string_view(list) != "evidenceAliases" &&
                        (fact.value.is_array() ? std::any_of(fact.value.begin(), fact.value.end(), matchesValue)
                                               : matchesValue(fact.value)))
                        return true;
                    if (term.is_string() && std::string_view(list) == "evidenceAliases" &&
                        contains(fact.evidence, normalize(term)))
                        return true;
                }
            }
        }
    }
    return node.contains("children") && std::any_of(node["children"].begin(), node["children"].end(),
        [&](const Json& child) { return matchesFacts(child, facts, evidenceRecall); });
}

using DimensionTerms = std::map<std::string, std::set<std::string>>;

DimensionTerms dimensionTerms(const Fact& fact) {
    DimensionTerms result;
    const auto dimensions = fact.dimensions();
    static const std::set<std::string> common = {"本次", "检查", "受伤", "损伤", "临床", "事实", "发现", "明显",
                                                 "治疗", "功能", "患者", "显示", "骨折", "左侧", "右侧", "双侧"};
    for (const char* dimension : {"anatomy", "injury", "function", "temporal", "causality"}) {
        if (!dimensions.contains(dimension) || !dimensions.at(dimension).is_object())
            continue;
        for (const char* key : {"site", "finding", "quote", "record"}) {
            const auto& part = dimensions.at(dimension);
            if (!part.contains(key) || !part.at(key).is_string())
                continue;
            const auto phrase = normalize(part.at(key).get<std::string>());
            if (length16(phrase) >= 2 && length16(phrase) <= 24 && !common.count(phrase) && contains(fact.evidence, phrase))
                result[dimension].insert(phrase);
            for (const auto& term : tokens(phrase))
                if (length16(term) >= 2 && !common.count(term) && contains(fact.evidence, term))
                    result[dimension].insert(term);
        }
    }
    return result;
}

double leafAffinity(const Json& node, const Fact& fact, const DimensionTerms& dimensions) {
    double best = 0;
    for (const char* key : {"factMatch", "predicate", "confirmedBy"}) {
        if (!node.contains(key))
            continue;
        const auto& spec = node.at(key);
        const bool field = fieldMatches(spec, fact) ||
            (fact.field == "measurement" && spec.contains("unit") && spec.at("unit").is_string() &&
             fact.unit == spec.at("unit").get_ref<const std::string&>());
        double score = 0;
        for (const char* terms : {"values", "valueIncludes", "evidenceAliases"})
            if (spec.contains(terms))
                for (const auto& term : spec.at(terms))
                    if (term.is_string() && !term.get_ref<const std::string&>().empty() &&
                        contains(fact.evidence, normalize(term)))
                        score = std::max(score, field ? 4.0 : 2.0);
        if (spec.contains("evidenceGroups")) {
            size_t matched = 0;
            for (const auto& group : spec.at("evidenceGroups"))
                if (std::any_of(group.begin(), group.end(), [&](const Json& term) {
                        return term.is_string() && contains(fact.evidence, normalize(term));
                    }))
                    ++matched;
            if (matched)
                score = std::max(score, matched == spec.at("evidenceGroups").size() ? 5.0 :
                                        double(matched) / spec.at("evidenceGroups").size());
        }
        if (spec.contains("operator") && field && fact.number && spec.contains("unit") && spec.at("unit").is_string() &&
            fact.unit == spec.at("unit").get_ref<const std::string&>()) {
            score += 2;
            // Magnitude improves ranking only for the same measured field.
            // Age adjustment and the final threshold remain the rule engine's job.
            if (fact.field == spec.at("field") && spec.contains("value") && spec.at("value").is_number()) {
                const auto target = spec.at("value").get<double>();
                const auto op = spec.at("operator").get<std::string>();
                if ((op == "gte" && *fact.number >= target) || (op == "lte" && *fact.number <= target) ||
                    (op == "gt" && *fact.number > target) || (op == "lt" && *fact.number < target) ||
                    (op == "eq" && *fact.number == target))
                    score += 0.5;
            }
        }
        best = std::max(best, score);
    }
    const auto text = node.value("sourceText", std::string{}) + " " + node.value("conditionText", std::string{});
    size_t matchedDimensions = 0;
    for (const auto& [dimension, terms] : dimensions) {
        (void)dimension;
        if (std::any_of(terms.begin(), terms.end(), [&](const auto& term) { return contains(text, term); }))
            ++matchedDimensions;
    }
    return best + std::min<size_t>(matchedDimensions, 2);
}

struct RetrievalObservation {
    const Fact* fact;
    DimensionTerms dimensions;
};

double conditionAffinity(const Json& node, const std::vector<const RetrievalObservation*>& observations) {
    if (!node.contains("children")) {
        double best = 0;
        for (const auto* observation : observations)
            best = std::max(best, leafAffinity(node, *observation->fact, observation->dimensions) *
                                  (observation->fact->eligible ? 1.0 : 0.6));
        return best;
    }
    double best = 0, coverage = 0;
    const auto& children = node.at("children");
    for (const auto& child : children) {
        const double affinity = conditionAffinity(child, observations);
        best = std::max(best, affinity);
        coverage += std::min(affinity / 4.0, 1.0);
    }
    // Each condition contributes once, even when several fields or reports
    // describe the same finding. This score is only for retrieval.
    if (node.value("op", "") == "all" && children.size() > 1)
        best += 0.75 * std::max(0.0, coverage - std::min(best / 4.0, 1.0)) / double(children.size() - 1);
    return best;
}
} // namespace

std::set<std::string> logicFields(const Json& node) {
    std::set<std::string> result;
    for (const auto* key : {"factMatch", "predicate", "confirmedBy"}) {
        if (!node.contains(key))
            continue;
        const auto& spec = node.at(key);
        result.insert(spec.at("field").get<std::string>());
        for (const auto& field : spec.value("fields", Strings{}))
            result.insert(field);
        if (spec.at("field") == "clinical_finding" && !spec.contains("fields"))
            result.insert(
                {"diagnosis", "imaging_finding", "symptom", "treatment", "functional_impairment", "injury_type"});
        if (spec.at("field") == "aggregate_wound_length_cm" && spec.contains("evidenceGroups")) {
            for (const auto& group : spec.at("evidenceGroups"))
                if (std::find(group.begin(), group.end(), Json("头皮")) != group.end())
                    result.insert("wound_length_cm");
        }
    }
    if (node.contains("children"))
        for (const auto& child : node.at("children")) {
            auto fields = logicFields(child);
            result.insert(fields.begin(), fields.end());
        }
    return result;
}

Catalog::Catalog(const std::string& type)
    : sourceDocument(OrderedJson::parse(type == "injury" ? embedded::injury : embedded::disability)) {
    const auto metadata = OrderedJson::parse(embedded::rules).at("clauses").at(type);
    for (auto& clause : sourceDocument.at("clauses"))
        clause["conditionLogic"] = metadata.at(clause.at("id").get<std::string>());
    document = sourceDocument;
    // Expose compound exclusions as independently provable leaves. Retain
    // the original expression as a fallback when it has curated confirmation.
    std::function<Json(const Json&)> expandExclusions = [&](const Json& node) -> Json {
        Json result = node;
        if (!result.contains("children")) return result;
        for (auto& child : result["children"]) child = expandExclusions(child);
        if (result.value("op", "") != "not" || result.at("children").size() != 1) return result;
        const auto child = result.at("children").front();
        const auto op = child.value("op", "");
        if ((op != "all" && op != "any") || !child.contains("children") ||
            child.at("children").empty()) return result;
        Json children = Json::array();
        for (const auto& part : child.at("children")) {
            Json negated = {{"op", "not"}, {"children", Json::array({part})}};
            for (const char* key : {"sourceText", "conditionText"})
                if (part.contains(key)) negated[key] = part.at(key);
            if (negated.contains("conditionText"))
                negated["conditionText"] = negated.at("conditionText").get<std::string>() + "除外";
            children.push_back(std::move(negated));
        }
        Json expanded = {{"op", op == "all" ? "any" : "all"}, {"children", std::move(children)},
                         {"sourceText", result.value("sourceText", std::string{})},
                         {"conditionText", result.value("conditionText", std::string{})}};
        if (result.contains("confirmedBy"))
            return Json{{"op", "any"}, {"fallbackOnUnknown", true}, {"children", Json::array({expanded, result})},
                        {"sourceText", result.value("sourceText", std::string{})}};
        return expanded;
    };
    for (auto& clause : document.at("clauses")) {
        auto& annotation = clause.at("conditionLogic");
        if (annotation.at("annotation") == "explicit")
            annotation["logic"] = expandExclusions(annotation.at("logic"));
    }
    const auto& clauses = document.at("clauses");
    conditionTexts.resize(clauses.size());
    for (size_t i = 0; i < clauses.size(); ++i) {
        const auto& clause = clauses[i];
        clauseIndices.emplace(clause.at("id").get<std::string>(), i);
        const auto& annotation = clause.at("conditionLogic");
        if (annotation.at("annotation") == "explicit") {
            auto& paths = conditionLeafPaths[clause.at("id").get<std::string>()];
            std::vector<size_t> path;
            std::function<void(const Json&)> indexLeaves = [&](const Json& node) {
                const auto op = node.at("op").get<std::string>();
                if ((op == "all" || op == "any") && node.contains("children")) {
                    const auto& children = node.at("children");
                    for (size_t child = 0; child < children.size(); ++child) {
                        path.push_back(child);
                        indexLeaves(children.at(child));
                        path.pop_back();
                    }
                } else paths.push_back(path);
            };
            indexLeaves(annotation.at("logic"));
            auto keys = logicFields(annotation.at("logic"));
            std::function<void(const Json&)> indexGroups = [&](const Json& node) {
                for (const char* key : {"sourceText", "conditionText"})
                    conditionTexts[i] += normalize(node.value(key, std::string{})) + "\n";
                if (node.value("op", "") == "condition" && node.contains("factMatch")) {
                    const auto& spec = node.at("factMatch");
                    if (spec.value("field", "") == "clinical_finding" && spec.contains("values"))
                        for (const auto& value : spec.at("values"))
                            if (value.is_string() && length16(value.get<std::string>()) >= 3)
                                literalFindings.insert(value.get<std::string>());
                    const auto condition = node.value("conditionText", std::string{});
                    if (length16(condition) >= 4)
                        for (const char* key : {"values", "valueIncludes", "evidenceAliases"})
                            if (spec.contains(key) && std::find(spec.at(key).begin(), spec.at(key).end(),
                                Json(condition)) != spec.at(key).end())
                                literalFindings.insert(condition);
                    for (const char* key : {"valueIncludes", "evidenceAliases"})
                        if (spec.contains(key))
                            for (const auto& alias : spec.at(key))
                                if (alias.is_string() && literalAliasComplete(node, alias.get<std::string>()))
                                    literalFindings.insert(alias.get<std::string>());
                }
                if (node.contains("predicate")) {
                    const auto text = node.value("sourceText", std::string{});
                    const auto anchors = matches(text, R"(^([^,，。;；0-9]{2,24}?)(?:面积|长度|直径|深度|宽度)\s*[0-9])", 1);
                    if (!anchors.empty()) {
                        const auto phrase = normalize(anchors.front().group[1]);
                        measurementAnchors[phrase].insert(i);
                        if (length16(phrase) > 2 && !matches(phrase, R"([伤折裂痕口损孔断]$)", 1).empty()) {
                            const auto finding = slice16(phrase, length16(phrase) - 2, length16(phrase));
                            measurementAnchors[finding].insert(i);
                        }
                    }
                }
                for (const char* key : {"factMatch", "predicate", "confirmedBy"})
                    if (node.contains(key) && node.at(key).contains("evidenceGroups"))
                        keys.insert({"anatomical_site", "injury_type", "diagnosis", "imaging_finding",
                                     "functional_impairment", "clinical_finding", "measurement"});
                if (node.contains("children"))
                    for (const auto& child : node.at("children"))
                        indexGroups(child);
            };
            indexGroups(annotation.at("logic"));
            for (const auto& key : keys)
                conditionFields[key].push_back(i);
        }
        for (size_t f = 0; f < fields.size(); ++f) {
            std::map<std::string, unsigned> counts;
            for (const auto& term : tokens(clause[f == 0 ? "text" : "category"]))
                ++counts[term];
            auto& field = fields[f];
            for (const auto& [term, count] : counts)
                field.postings[term].emplace_back(i, count);
            field.lengths.push_back(counts.size());
            field.averageLength += counts.size();
        }
    }
    for (auto& field : fields)
        field.averageLength /= clauses.size();
}

const Json* Catalog::findClause(const std::string& id) const {
    const auto found = clauseIndices.find(id);
    return found == clauseIndices.end() ? nullptr : &document.at("clauses").at(found->second);
}

std::vector<const Json*> Catalog::conditionLeaves(const std::string& id) const {
    std::vector<const Json*> leaves;
    const auto* clause = findClause(id);
    const auto paths = conditionLeafPaths.find(id);
    if (!clause || paths == conditionLeafPaths.end()) return leaves;
    const auto& root = clause->at("conditionLogic").at("logic");
    auto rebuild = [&]() {
        leaves.clear();
        std::function<void(const Json&)> visit = [&](const Json& node) {
            const auto op = node.at("op").get<std::string>();
            if ((op == "all" || op == "any") && node.contains("children"))
                for (const auto& child : node.at("children")) visit(child);
            else leaves.push_back(&node);
        };
        visit(root);
        return leaves;
    };
    for (const auto& path : paths->second) {
        const Json* node = &root;
        for (const auto child : path) {
            if (!node->contains("children") || child >= node->at("children").size()) return rebuild();
            node = &node->at("children").at(child);
        }
        if (node->value("op", "") == "all" || node->value("op", "") == "any") return rebuild();
        leaves.push_back(node);
    }
    return leaves;
}

std::vector<size_t> Catalog::structuredCandidates(const std::vector<Fact>& facts) const {
    std::vector<size_t> result;
    const auto& clauses = document.at("clauses");
    if (facts.empty()) return result;
    for (size_t i = 0; i < clauses.size(); ++i) {
        const auto& logic = clauses[i].at("conditionLogic");
        if (logic.at("annotation") == "explicit" && matchesFacts(logic.at("logic"), facts, true)) result.push_back(i);
    }
    return result;
}

std::vector<size_t> Catalog::searchEvidence(const std::string& text, size_t limit, const std::vector<Fact>& facts) const {
    const auto& clauses = document.at("clauses");
    std::vector<double> scores(clauses.size(), 0);
    const auto lexical = search(text, clauses.size(), {}, false);
    for (size_t i = 0; i < lexical.size(); ++i)
        scores[lexical[i]] = 2.0 / (1.0 + i);
    // Score fields within one injury. Unlinked observations stay independent
    // until their relationship has been established by the evidence layer.
    std::map<size_t, std::map<std::string, std::vector<const RetrievalObservation*>>> support;
    std::vector<RetrievalObservation> observations;
    observations.reserve(facts.size());
    std::map<std::string, std::vector<size_t>> dimensionMatches;
    std::set<size_t> strong;
    std::set<size_t> anchored;
    // A finding can retrieve its measurement condition before the area or
    // length has been extracted. This is retrieval evidence only.
    for (const auto& [anchor, indices] : measurementAnchors) {
        if (!contains(text, anchor) && std::none_of(facts.begin(), facts.end(), [&](const Fact& f) {
                return contains(f.evidence, anchor);
            }))
            continue;
        anchored.insert(indices.begin(), indices.end());
    }
    for (auto i : anchored) {
        scores[i] += 3.0;
        strong.insert(i);
    }
    for (const auto& fact : facts) {
        if (fact.field == "wound_length_cm" && fact.eligible) {
            const auto clinical = conditionFields.find("clinical_finding");
            if (clinical != conditionFields.end())
                for (const auto i : clinical->second)
                    if (matchesFacts(clauses[i].at("conditionLogic").at("logic"), {fact})) {
                        scores[i] += 4.0;
                        strong.insert(i);
                    }
        }
        observations.push_back({&fact, dimensionTerms(fact)});
        const auto& observation = observations.back();
        const auto& dimensions = observation.dimensions;
        auto found = conditionFields.find(fact.field);
        std::set<size_t> candidates;
        if (found != conditionFields.end())
            candidates.insert(found->second.begin(), found->second.end());
        // A structured anatomical or clinical finding can be extracted under
        // a different field. Index its dimensions independently of the
        // lexical shortlist and the field chosen by the extractor.
        for (const auto& [dimension, terms] : dimensions)
            for (const auto& term : terms) {
                auto [entry, inserted] = dimensionMatches.try_emplace(term);
                if (inserted)
                    for (size_t i = 0; i < conditionTexts.size(); ++i)
                        if (contains(conditionTexts[i], term))
                            entry->second.push_back(i);
                candidates.insert(entry->second.begin(), entry->second.end());
            }
        // Dimension matches also rerank a bounded lexical shortlist when a
        // finding was extracted under a different clinical field.
        for (size_t rank = 0; rank < std::min<size_t>(lexical.size(), 40); ++rank)
            candidates.insert(lexical[rank]);
        for (auto i : candidates) {
            const auto entity = fact.injuryEntity.empty() ? "quote:" + fact.source + ":" + fact.evidence
                                                          : "injury:" + fact.injuryEntity;
            support[i][entity].push_back(&observation);
        }
    }
    for (const auto& [i, entities] : support) {
        double best = 0;
        for (const auto& [entity, findings] : entities) {
            const auto& logic = clauses[i].at("conditionLogic").at("logic");
            const double score = conditionAffinity(logic, findings);
            std::vector<const RetrievalObservation*> eligible;
            for (const auto* finding : findings)
                if (finding->fact->eligible) eligible.push_back(finding);
            if (!eligible.empty() && conditionAffinity(logic, eligible) >= 4.0)
                strong.insert(i);
            best = std::max(best, score);
        }
        scores[i] += best;
    }
    std::vector<size_t> ranked;
    for (size_t i = 0; i < scores.size(); ++i)
        if (scores[i] > 0)
            ranked.push_back(i);
    std::stable_sort(ranked.begin(), ranked.end(), [&](size_t a, size_t b) { return scores[a] > scores[b]; });
    // A lexical-only result can sit between two structured matches. Inspect
    // the whole tail so it cannot hide a supported clause behind that result.
    std::vector<size_t> retained;
    for (size_t rank = 0; rank < ranked.size(); ++rank) {
        const auto i = ranked[rank];
        if (rank < limit || (scores[i] >= 4.0 && strong.count(i)))
            retained.push_back(i);
    }
    return retained;
}

std::vector<size_t> Catalog::search(const std::string& text, size_t limit, const std::vector<Fact>& facts,
                                    bool includeRuleMatches) const {
    const auto& clauses = document.at("clauses");
    const auto n = clauses.size();
    std::vector<double> scores(n);
    std::vector<size_t> quality(n), ranked;
    std::map<std::string, size_t> frequency;
    auto query = tokens(text);
    if (!includeRuleMatches) {
        // These terms carry little anatomical or clinical discrimination.
        // They remain in the source and never determine condition validity.
        static const std::set<std::string> common = {
            "本次", "此次", "患者", "受检者", "伤者", "检查", "复查", "记录", "记载", "显示",
            "发现", "提示", "诊断", "治疗", "终结", "后", "前", "事故", "交通", "病历", "报告",
            "正常", "异常", "情况", "相关", "临床", "明确", "目前", "进行", "以及", "程度"};
        query.erase(std::remove_if(query.begin(), query.end(), [&](const std::string& term) {
            return common.count(term) != 0;
        }), query.end());
    }
    for (const auto& term : query)
        ++frequency[term];
    for (const auto& term : query) {
        const size_t repetitions = frequency[term];
        if (!repetitions)
            continue;
        frequency[term] = 0;
        std::set<size_t> matched;
        for (size_t f = 0; f < fields.size(); ++f) {
            const auto& field = fields[f];
            auto postings = field.postings.find(term);
            if (postings == field.postings.end())
                continue;
            auto documents = postings->second.size();
            const double idf = std::log1p((n - documents + 0.5) / (documents + 0.5));
            for (const auto& [i, tf] : postings->second) {
                if (!scores[i])
                    ranked.push_back(i);
                const double length = field.lengths[i] / field.averageLength;
                const double score = idf * (0.5 + tf * 2.2 / (tf + 1.2 * (0.3 + 0.7 * length)));
                scores[i] += score * repetitions * (f == 0 ? 2 : 1);
                matched.insert(i);
            }
        }
        for (auto i : matched)
            ++quality[i];
    }
    std::stable_sort(ranked.begin(), ranked.end(),
                     [&](size_t a, size_t b) { return scores[a] * quality[a] > scores[b] * quality[b]; });
    ranked.resize(std::min(ranked.size(), limit));
    if (!includeRuleMatches)
        return ranked;
    std::set<size_t> selected(ranked.begin(), ranked.end());
    std::set<std::string> supplemental;
    if (document["standard"]["type"] == "injury") {
        const std::pair<const char*, const char*> patterns[] = {
            {"5.2.2.d",
             R"((?:一侧|左|右)(?:侧)?眼(?:球)?(?:已|已经)摘除|(?:一侧|左|右)(?:侧)?眼球缺失|一侧眼球萎缩|(?:行|实施|接受)(?:了)?(?:一侧|单侧|左|右)(?:侧)?眼球摘除术)"},
            {"5.6.2.b", R"(心包(?:膜)?[^,。！？;\n]{0,24}?(?:破裂|破口|裂口|裂伤|撕裂|裂开|破损|刺破|穿孔))"},
            {"5.7.2.b",
             R"((?:十二指肠|乙状结肠|小肠|大肠|结肠|直肠|胃壁|胃|胆囊|胆总管|胆管|胆道|肠)[^,。！？;\n]{0,24}?(?:全层[^,。！？;\n]{0,8}(?:破裂|裂口|裂伤|破口|撕裂)|(?:破裂|裂口|裂伤|破口|撕裂)[^,。！？;\n]{0,8}全层))"}};
        for (const auto& [id, pattern] : patterns)
            if (!matches(text, pattern, 1).empty())
                supplemental.insert(id);
        if (!matches(text, R"((?:失血性|低血容量性|创伤性)休克|(?:诊断|确诊|病历记载|出现|发生).{0,10}休克)", 1)
                 .empty())
            supplemental.insert({"5.12.2.d", "5.12.4.f"});
        const std::string face =
            "(?:面部|脸部|颜面|额部|眉弓|眉部|眼睑|上睑|下睑|面颊|颧部|鼻部|鼻翼|口唇|唇部|下颌)";
        const std::string wound = "(?:创口|伤口|裂口|裂创|裂伤|瘢痕)";
        if (!matches(text, face + "[^。;\n]{0,36}" + wound + "|" + wound + "[^。;\n]{0,36}" + face, 1).empty())
            supplemental.insert({"5.2.3.a", "5.2.4.a"});
        if (!matches(text, R"((?:额部|面部|颜面|眼周|眼睑).{0,20}针尖.{0,6}出血点)", 1).empty() &&
            !matches(text, R"(颈部.{0,20}(?:条纹环绕|掐痕|勒痕|皮肤淤紫|出血点))", 1).empty())
            supplemental.insert({"5.5.4.h", "5.12.4.g"});
    }
    for (size_t i = 0; i < n; ++i) {
        const auto& rule = clauses[i]["conditionLogic"];
        if (supplemental.count(clauses[i]["id"]) ||
            (!facts.empty() && rule["annotation"] == "explicit" && matchesFacts(rule["logic"], facts)))
            selected.insert(i);
    }
    // Preserve retrieval score order. Additional rule matches remain available after the ranked results.
    std::vector<size_t> result = ranked;
    const std::set<size_t> rankedSet(ranked.begin(), ranked.end());
    for (auto i : selected)
        if (!rankedSet.count(i))
            result.push_back(i);
    return result;
}

std::string Catalog::hints(const std::vector<size_t>& candidates) const {
    Hints hints;
    size_t count = 0;
    for (size_t i = 0; i < std::min<size_t>(15, candidates.size()); ++i)
        collectHints(document.at("clauses")[candidates[i]]["conditionLogic"]["logic"], hints, count);
    Strings lines;
    for (const auto& [field, phrases] : hints)
        lines.push_back(field + ": " + join(phrases, "|"));
    return join(lines, "\n");
}

const Catalog& catalog(const std::string& type) {
    if (type == "injury") {
        static const Catalog injury(type);
        return injury;
    }
    if (type == "disability") {
        static const Catalog disability(type);
        return disability;
    }
    throw Error(404, "STANDARD_NOT_FOUND", "未找到该评估类型的标准。");
}
const std::string& rulesVersion() {
    // The published version hashes the enriched catalogs in their source property order.
    static const auto version = sha256(
        OrderedJson{{"injury", catalog("injury").sourceDocument}, {"disability", catalog("disability").sourceDocument}}
            .dump());
    return version;
}
} // namespace appraisal
