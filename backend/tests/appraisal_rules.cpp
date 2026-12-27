#include "appraisal.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>

int main(int argc, char** argv) {
    using namespace appraisal;
    if (argc == 1) {
        {
            // Compound negations without a confirmation fallback must expose
            // their individual conditions to the proof engine.
            std::function<bool(const Json&)> valid = [&](const Json& node) {
                if (!node.contains("children")) return true;
                if (node.value("fallbackOnUnknown", false)) {
                    const auto& children = node.at("children");
                    if (children.size() != 2 || !children.back().contains("confirmedBy")) return false;
                }
                if (node.value("op", "") == "not" && !node.contains("confirmedBy") &&
                    node.at("children").size() == 1) {
                    const auto op = node.at("children").front().value("op", "");
                    if (op == "all" || op == "any") return false;
                }
                return std::all_of(node.at("children").begin(), node.at("children").end(), valid);
            };
            for (const std::string type : {"injury", "disability"})
                for (const auto& clause : catalog(type).document.at("clauses")) {
                    const auto& logic = clause.at("conditionLogic");
                    if (logic.at("annotation") == "explicit" && !valid(logic.at("logic"))) {
                        std::cerr << "Compound exclusions must expose condition proofs\n";
                        return 1;
                    }
                }
        }
        {
            Material material(std::vector<Source>{{"description", normalize("未见肋骨骨折。")}}, "");
            const Evidence evidence;
            const auto candidates = sourceExclusionCandidates(catalog("injury"), material, evidence);
            const bool found = std::any_of(candidates.begin(), candidates.end(), [](const Json& candidate) {
                return candidate.at("clauseId") == "5.6.4.b";
            });
            if (!found) {
                std::cerr << "Source-only exclusions must reach the full clause catalog\n";
                return 1;
            }
        }
        {
            Json candidates = Json::array();
            for (const auto& [id, finding] : std::vector<std::pair<std::string, std::string>>{
                     {"A", "肋骨骨折"}, {"B", "鼻骨骨折"}}) {
                candidates.push_back({{"clauseId", id}, {"text", finding}, {"logic", {
                    {"op", "condition"}, {"conditionId", id + ":0"}, {"text", finding},
                    {"factMatch", {{"field", "clinical_finding"}, {"values", Json::array({finding})}}}
                }}});
            }
            Evidence evidence;
            for (const auto& [description, expected] : std::vector<std::pair<std::string, size_t>>{
                     {"未见肋骨骨折。", 1}, {"不能排除肋骨骨折。", 0}}) {
                Material material(std::vector<Source>{{"description", normalize(description)}}, "");
                const auto scope = exclusionScope(candidates, Json::array(), &evidence, &material);
                if (scope.size() != expected || (expected && scope.front().at("clauseId") != "A")) {
                    std::cerr << "Source-only negative examinations must locate relevant clauses\n";
                    return 1;
                }
                if (expected) {
                    Json checks = Json::array({{{"conditionId", "A:0"}, {"status", "contradicted"},
                        {"relation", "contradiction"}, {"quote", "未见肋骨骨折"},
                        {"passageId", material.passages.front().id()}, {"rationale", "明确阴性"}}});
                    if (!confirmExclusions(material, scope, checks, &evidence) ||
                        confirmExclusions(material, scope, checks, &evidence, true)) {
                        std::cerr << "A source-only negative must support scoped exclusion\n";
                        return 1;
                    }
                    Json other = Json::array({{{"conditionId", "B:0"}, {"status", "unknown"}}});
                    if (exclusionScope(candidates, other, &evidence, &material).size() != 2) {
                        std::cerr << "Other checks must not hide source-only negative scope\n";
                        return 1;
                    }
                }
            }
        }
        {
            const auto& standard = catalog("injury");
            for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                     {"头皮挫伤", true}, {"手背挫伤", false}}) {
                for (const std::string relation : {"direct", "synonym", "subtype"}) {
                    Material material(std::vector<Source>{{"description", normalize(quote)}}, "");
                    Evidence evidence;
                    Json checks = Json::array({{{"conditionId", "5.1.5.b:1"}, {"status", "satisfied"},
                        {"relation", relation}, {"quote", quote}, {"passageId", material.passages.front().id()},
                        {"factIds", Json::array()}, {"rationale", "核对挫伤部位"}}});
                    const auto result = confirmModelClause(standard, material, evidence, "5.1.5.b", checks, true);
                    if ((result.status == "preliminary") != expected) {
                        std::cerr << "A finding must match the condition's anatomical site\n";
                        return 1;
                    }
                }
            }
        }
        {
            const auto& standard = catalog("injury");
            for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                     {"右股骨骨折不愈合", true}, {"右股骨骨折愈合欠佳", false}}) {
                Material material(std::vector<Source>{{"description", normalize(quote)}}, "");
                Evidence evidence;
                Json checks = Json::array({{{"conditionId", "5.9.2.l:0"}, {"status", "satisfied"},
                    {"relation", "subtype"}, {"quote", quote}, {"passageId", material.passages.front().id()},
                    {"factIds", Json::array()}, {"rationale", "核对骨折愈合情况"}}});
                const auto result = confirmModelClause(standard, material, evidence, "5.9.2.l", checks, true);
                if ((result.status == "preliminary") != expected) {
                    std::cerr << "Medical equivalence requires an independently recognized finding\n";
                    return 1;
                }
            }
        }
        {
            const auto& standard = catalog("injury");
            Material material(std::vector<Source>{{"description", normalize("未见四肢长骨骨折不愈合。")}}, "");
            Fact negative{};
            negative.id = "F1"; negative.field = "clinical_finding"; negative.value = "四肢长骨骨折不愈合";
            negative.evidence = "未见四肢长骨骨折不愈合"; negative.source = "description";
            negative.event = "E1"; negative.certainty = "excluded"; negative.eligible = false;
            Evidence evidence;
            evidence.facts.push_back(negative);
            Strings ids;
            Json deferred = Json::array();
            auto candidates = evidenceCandidates(standard, material, evidence, ids, nullptr, &deferred);
            for (const auto& candidate : deferred) candidates.push_back(candidate);
            auto clause = std::find_if(candidates.begin(), candidates.end(), [](const Json& c) { return c.at("clauseId") == "5.9.2.l"; });
            if (clause == candidates.end()) return 1;
            std::function<bool(const Json&)> retained = [&](const Json& node) {
                if (node.contains("children"))
                    return std::any_of(node.at("children").begin(), node.at("children").end(), retained);
                return node.value("state", "") == "contradicted" &&
                    std::find(node.at("factIds").begin(), node.at("factIds").end(), Json("F1")) != node.at("factIds").end();
            };
            if (!retained(clause->at("logic"))) {
                std::cerr << "Verified negative evidence must remain in condition state\n";
                return 1;
            }
        }
        {
            const auto& standard = catalog("injury");
            Material material(std::vector<Source>{{"description", normalize("检查四肢长骨粉碎性骨折。")}}, "");
            Fact fact{};
            fact.id = "F1"; fact.field = "symptom"; fact.value = "四肢长骨粉碎性骨折";
            fact.evidence = "四肢长骨粉碎性骨折"; fact.source = "description"; fact.event = "E1";
            fact.injuryEntity = "I1"; fact.eligible = true; fact.certainty = "reported";
            Evidence evidence;
            evidence.facts = {fact};
            const auto matches = standard.structuredCandidates(evidence.facts);
            if (std::find(matches.begin(), matches.end(), standard.clauseIndices.at("5.9.3.e")) == matches.end() ||
                checkClause(standard, "5.9.3.e", material, evidence) != true) {
                std::cerr << "Literal evidence under another field must remain structurally retrievable\n";
                return 1;
            }
        }
        {
            const auto& standard = catalog("injury");
            std::vector<Source> sources{{"description", normalize("检查左侧第3-6肋四根共四处骨折。")}};
            Material material(sources, "");
            const auto evidence = verify(material, sources, Json::array(), true, &standard);
            if (checkClause(standard, "5.6.4.b", material, evidence) != true) {
                std::cerr << "Numbered rib shorthand must retain its explicit fracture count\n";
                return 1;
            }
        }
        {
            const auto& standard = catalog("injury");
            std::vector<Source> sources{{"description", normalize("检查左第1、2肋骨骨折。")}};
            Material material(sources, "");
            auto evidence = verify(material, sources, Json::array(), true, &standard);
            auto structured = standard.search("", 0, evidence.facts);
            const auto index = standard.clauseIndices.at("5.6.4.b");
            Strings ids;
            const auto candidates = evidenceCandidates(standard, material, evidence, ids);
            if (std::find(structured.begin(), structured.end(), index) == structured.end() ||
                checkClause(standard, "5.6.4.b", material, evidence) != true ||
                std::find(ids.begin(), ids.end(), "5.6.4.b") == ids.end() || candidates.empty()) {
                std::cerr << "Verified rib-count evidence must remain retrievable\n";
                return 1;
            }
        }
        {
            Fact a{};
            a.id = "F1"; a.field = "fracture_site_count"; a.value = 2; a.number = 2;
            a.evidence = "检查记载两处骨折"; a.source = "description"; a.event = "E1";
            a.injuryEntity = "description:0:I1"; a.eligible = true; a.certainty = "reported";
            Fact b = a;
            b.id = "F2"; b.value = 3; b.number = 3; b.evidence = "复查记载三处骨折";
            b.injuryEntity = "description:0:I2";
            for (int scope = 0; scope < 3; ++scope) {
                Evidence counts;
                auto second = b;
                auto first = a;
                if (scope == 1) second.injuryEntity = first.injuryEntity;
                if (scope == 2) first.aggregateRegion = second.aggregateRegion = "limb_long_bone";
                counts.facts = {first, second};
                finalizeEvidence(counts);
                if (counts.conflicts.empty() != (scope == 0)) {
                    std::cerr << "Count conflicts must respect independent injury and aggregate scope\n";
                    return 1;
                }
            }
        }
        {
            Evidence evidence;
            Fact base{};
            base.field = "clinical_finding"; base.value = "骨折"; base.evidence = "右股骨骨折";
            base.source = "description"; base.event = "E1"; base.injuryEntity = "I1";
            base.certainty = "reported"; base.eligible = true;
            for (size_t i = 1; i <= 205; ++i) {
                auto fact = base;
                fact.id = "F" + std::to_string(i);
                fact.sourceFactIds.push_back("R" + std::to_string(i));
                evidence.facts.push_back(std::move(fact));
            }
            auto other = base;
            other.id = "F206"; other.injuryEntity = "I2"; other.parents = {"F205"};
            evidence.facts.push_back(std::move(other));
            finalizeEvidence(evidence);
            const auto first = std::find_if(evidence.facts.begin(), evidence.facts.end(),
                [](const Fact& f) { return f.injuryEntity == "I1"; });
            const auto second = std::find_if(evidence.facts.begin(), evidence.facts.end(),
                [](const Fact& f) { return f.injuryEntity == "I2"; });
            if (evidence.factLimitExceeded || evidence.facts.size() != 2 || first == evidence.facts.end() ||
                second == evidence.facts.end() || first->sourceFactIds.size() != 205 ||
                second->parents != Strings{first->id}) {
                std::cerr << "Duplicate facts must not exhaust the limit or lose proof references\n";
                return 1;
            }
        }
        {
            const auto standard = catalog("injury");
            for (const auto& [description, expected] : std::vector<std::pair<std::string, bool>>{
                     {"左腕关节活动度掌屈40°。关节功能丧失27.5%。", true},
                     {"左腕关节活动度掌屈40°，关节功能丧失27.5%。", true},
                     {"左腕关节活动度掌屈40°。关节功能丧失20%。", false},
                     {"左腕关节及左肘关节活动度受限。关节功能丧失27.5%。", false},
                     {"关节功能丧失27.5%。", false},
                     {"考虑左腕关节活动度异常。关节功能丧失27.5%。", false}}) {
                std::vector<Source> sources{{"description", normalize(description)}};
                Material material(sources, "");
                const auto evidence = verify(material, sources, Json::array(), true, &standard);
                if ((checkClause(standard, "5.9.3.a", material, evidence) == true) != expected) {
                    std::cerr << "Adjacent joint measurements must retain a unique examination scope\n";
                    return 1;
                }
            }
        }
        {
            const auto standard = catalog("injury");
            for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                     {"左上眼睑裂伤", false}, {"左上眼睑缺失", false},
                     {"左上眼睑缺失1/3", false}, {"左上眼睑缺失1/2", true},
                     {"左上眼睑缺失2/3", true}}) {
                Material material(std::vector<Source>{{"description", normalize(quote + "。")}}, "");
                Evidence evidence;
                Json checks = Json::array({{{"conditionId", "5.2.2.e:0"}, {"quote", quote},
                    {"passageId", material.passages.front().id()}, {"factIds", Json::array()},
                    {"relation", "synonym"}, {"status", "satisfied"}, {"rationale", "核对眼睑缺失比例"}}});
                const bool accepted = confirmModelClause(standard, material, evidence, "5.2.2.e", checks, true).status == "preliminary";
                if (accepted != expected) {
                    std::cerr << "Eyelid loss requires the stated proportional threshold\n";
                    return 1;
                }
            }
        }
        {
            const auto& standard = catalog("injury");
            Material material(std::vector<Source>{{"description", normalize(
                "右股骨骨折不愈合。未见右股骨假关节。右股骨未形成假关节。")}}, "");
            Evidence evidence;
            Json positive = {{"conditionId", "5.9.2.l:0"}, {"status", "satisfied"}, {"relation", "subtype"},
                {"quote", "右股骨骨折不愈合"}, {"passageId", material.passages[0].id()},
                {"factIds", Json::array()}, {"rationale", "原文记载不愈合"}};
            Json negative = {{"conditionId", "5.9.2.l:1"}, {"status", "contradicted"}, {"relation", "contradiction"},
                {"quote", "未见右股骨假关节"}, {"passageId", material.passages[1].id()},
                {"factIds", Json::array()}, {"rationale", "原文未见假关节"}};
            auto other = negative;
            other["quote"] = "右股骨未形成假关节";
            other["passageId"] = material.passages[2].id();
            if (confirmModelClause(standard, material, evidence, "5.9.2.l", Json::array({positive, negative, other}), true).status != "preliminary") {
                std::cerr << "Independent exclusions of an alternative must not invalidate a complete proof\n";
                return 1;
            }
        }
        {
            Material material(std::vector<Source>{{"description", normalize("右股骨骨折。")}}, "");
            Evidence evidence;
            Json candidates = Json::array({{{"clauseId", "C"}, {"logic", {
                {"conditionId", "C:0"}, {"state", "unknown"}}}}});
            Json positive = {{"conditionId", "C:0"}, {"status", "satisfied"}, {"relation", "direct"},
                {"quote", "右股骨骨折"}, {"passageId", material.passages.front().id()},
                {"factIds", Json::array()}, {"rationale", "原文记载骨折"}};
            auto negative = positive;
            negative["status"] = "contradicted";
            negative["relation"] = "contradiction";
            auto ungrounded = negative;
            ungrounded["quote"] = "";
            for (const auto& checks : {Json::array({positive, ungrounded}), Json::array({ungrounded, positive})}) {
                auto selected = selectUnresolvedChecks(candidates, "C", checks, material, evidence);
                if (selected.size() != 1 || selected.front().at("status") != "satisfied") {
                    std::cerr << "Ungrounded opposing checks must not displace grounded support\n";
                    return 1;
                }
            }
            if (selectUnresolvedChecks(candidates, "C", Json::array({positive, negative}), material, evidence).size() != 2) {
                std::cerr << "Grounded opposing checks must remain available for review\n";
                return 1;
            }
            auto alternative = positive;
            alternative["quote"] = "股骨骨折";
            if (selectUnresolvedChecks(candidates, "C", Json::array({positive, alternative}), material, evidence).size() != 2) {
                std::cerr << "Distinct grounded witnesses must reach the proof validator\n";
                return 1;
            }
        }
        {
            const auto& standard = catalog("injury");
            for (const auto& [text, expected] : std::vector<std::pair<std::string, bool>>{
                     {"左额顶部有一长4.0cm的创口。", false}, {"左前额部有一长4.0cm的创口。", true}}) {
                std::vector<Source> sources{{"description", normalize(text)}};
                Material material(sources, "");
                auto evidence = verify(material, sources, Json::array(), true, &standard);
                Json predicate = {{"field", "wound_length_cm"}, {"operator", "gte"}, {"value", 4.5}, {"unit", "cm"},
                    {"evidenceGroups", Json::array({Json::array({"面部", "前额", "额部"}), Json::array({"创口", "瘢痕"})})}};
                Json candidate = {{"text", "面部单个创口或者瘢痕长度4.5cm以上"}, {"logic", {
                    {"conditionId", "C:0"}, {"text", "面部单个创口或者瘢痕长度4.5cm以上"}, {"measurementPredicate", predicate}}}};
                Json validation = Json::array({{{"conditionId", "C:0"}, {"reason", "measurement_not_verified"}}});
                Json checks = Json::array({{{"conditionId", "C:0"}, {"relation", "direct"},
                    {"quote", normalize(text.substr(0, text.size() - std::string("。").size()))},
                    {"passageId", material.passages.front().id()}}});
                if (medicalPendingSupport(candidate, validation, checks, material, evidence) != expected) {
                    std::cerr << "Pending wound measurements must retain their anatomical scope\n";
                    return 1;
                }
            }
        }
        {
            Json candidate = {{"text", "四肢长骨粉碎性骨折或者两处以上骨折"},
                {"logic", {{"op", "any"}, {"children", Json::array({
                    Json{{"conditionId", "C:0"}, {"text", "四肢长骨粉碎性骨折"}},
                    Json{{"conditionId", "C:1"}, {"text", "四肢长骨两处以上骨折"}}
                })}}}};
            for (const auto& [text, expected] : std::vector<std::pair<std::string, bool>>{
                     {"右第八肋骨骨折", false}, {"右股骨骨折", true}}) {
                Material material(std::vector<Source>{{"description", normalize(text)}}, "");
                Json checks = Json::array({{{"conditionId", "C:1"}, {"relation", "direct"},
                    {"quote", text}, {"passageId", material.passages.front().id()}}});
                for (const std::string reason : {"measurement_not_verified", "quantity_unconfirmed", "semantic_grounding_missing",
                                                 "conflicting_condition_evidence"}) {
                    Json validation = Json::array({{{"conditionId", "C:1"}, {"reason", reason}}});
                    if (!unresolvedGradeProposal(validation, false) ||
                        medicalPendingSupport(candidate, validation, checks, material, Evidence{}) != expected) {
                        std::cerr << "Pending support must match the specific condition's anatomical scope\n";
                        return 1;
                    }
                }
                Json causal = Json::array({{{"conditionId", "C:1"}, {"reason", "trauma_causation_unconfirmed"}}});
                if (!unresolvedGradeProposal(causal, false) ||
                    medicalPendingSupport(candidate, causal, checks, material, Evidence{})) {
                    std::cerr << "Unconfirmed causation requires a causal proposal for review\n";
                    return 1;
                }
                checks[0]["relation"] = "causal";
                if (medicalPendingSupport(candidate, causal, checks, material, Evidence{}) != expected) {
                    std::cerr << "Causal proposals must retain their source and anatomical scope\n";
                    return 1;
                }
            }
            for (const auto& [text, expected] : std::vector<std::pair<std::string, bool>>{
                     {"右肋骨骨折。左股骨粉碎性骨折。", true},
                     {"右肋骨骨折。未见左股骨粉碎性骨折。", false}}) {
                Material material(std::vector<Source>{{"description", normalize(text)}}, "");
                Json checks = Json::array({{{"conditionId", "C:1"}, {"relation", "direct"},
                    {"quote", "右肋骨骨折"}, {"passageId", material.passages.front().id()}}});
                Json validation = Json::array({{{"conditionId", "C:1"}, {"reason", "quantity_unconfirmed"}}});
                if (medicalPendingSupport(candidate, validation, checks, material, Evidence{}) != expected) {
                    std::cerr << "An unconfirmed count must retain an independently supported alternative for review\n";
                    return 1;
                }
            }
        }
        {
            const auto& standard = catalog("injury");
            for (const auto& [text, expected] : std::vector<std::pair<std::string, bool>>{
                     {"左肩肿胀、呈畸形，有压痛及反常活动。", false},
                     {"左肩关节强直畸形。", true}}) {
                Material material(std::vector<Source>{{"description", normalize(text)}}, "");
                Evidence evidence;
                auto quote = normalize(text);
                if (quote.size() >= std::string("。").size() && quote.substr(quote.size() - std::string("。").size()) == "。")
                    quote.erase(quote.size() - std::string("。").size());
                Json checks = Json::array({{{"conditionId", "5.9.2.a:0"}, {"quote", quote},
                    {"passageId", material.passages.front().id()}, {"factIds", Json::array()},
                    {"relation", "synonym"}, {"status", "satisfied"}, {"rationale", "核对关节强直"}}});
                if ((confirmModelClause(standard, material, evidence, "5.9.2.a", checks, true).status == "preliminary") != expected) {
                    std::cerr << "Abnormal mobility must not establish ankylosis\n";
                    return 1;
                }
            }
        }
        {
            const auto& standard = catalog("injury");
            for (const auto& [text, clause, expected] : std::vector<std::tuple<std::string, std::string, bool>>{
                     {"右颞部有一长3.5cm的纵行瘢痕。", "5.1.5.c", true},
                     {"左前额部见长2cm的创口。", "5.2.5.a", true},
                     {"右小腿见长3.5cm的瘢痕。", "5.1.5.c", false},
                     {"腹部见长2cm的创口。", "5.2.5.a", false},
                     {"右颞部未见瘢痕。", "5.1.5.c", false}}) {
                std::vector<Source> sources{{"description", normalize(text)}};
                Material material(sources, "");
                auto evidence = verify(material, sources, Json::array(), true, &standard);
                if ((checkClause(standard, clause, material, evidence) == true) != expected) {
                    std::cerr << "Measured wounds must support only their own anatomical finding: " << clause << '\n';
                    return 1;
                }
                if (expected) {
                    Strings ids;
                    auto candidates = evidenceCandidates(standard, material, evidence, ids);
                    if (std::find(ids.begin(), ids.end(), clause) == ids.end()) {
                        std::cerr << "A verified wound finding must remain retrievable\n";
                        return 1;
                    }
                }
            }
        }
        {
            Material material(std::vector<Source>{{"description", normalize("右膝骨折。右膝活动受限。")}}, "");
            Evidence evidence;
            Fact fact{};
            fact.id = "F1"; fact.field = "diagnosis"; fact.eligible = true;
            evidence.facts.push_back(fact);
            Json candidate = {{"text", "膝部损伤或者功能受限"}, {"logic", {{"op", "any"}, {"children", Json::array({
                Json{{"op", "all"}, {"children", Json::array({
                    Json{{"conditionId", "C:0"}, {"state", "satisfied"}, {"factIds", Json::array({"F1"})}},
                    Json{{"conditionId", "C:1"}, {"state", "contradicted"}, {"locked", true}}
                })}},
                Json{{"conditionId", "C:2"}, {"state", "semantic_pending"}}
            })}}}};
            Json validation = Json::array({{{"conditionId", "C:0"}, {"reason", "objective_satisfied"}}});
            if (medicalPendingSupport(candidate, validation, Json::array(), material, evidence)) {
                std::cerr << "A disproved path cannot support an unrelated pending alternative\n";
                return 1;
            }
            candidate["logic"]["children"][0]["children"][1]["state"] = "semantic_pending";
            if (!medicalPendingSupport(candidate, validation, Json::array(), material, evidence)) {
                std::cerr << "An open path must retain its medical support\n";
                return 1;
            }
        }
        {
            Material material(std::vector<Source>{{"description", normalize("腹痛。未见肝破裂。")}}, "");
            Evidence evidence;
            Fact injury{}, symptom{};
            injury.id = "injury"; injury.field = "diagnosis"; injury.eligible = true;
            symptom.id = "symptom"; symptom.field = "symptom"; symptom.eligible = true;
            evidence.facts = {injury, symptom};
            Json children = Json::array({
                Json{{"conditionId", "C:0"}, {"text", "肝破裂"}, {"factIds", Json::array({"injury"})}},
                Json{{"conditionId", "C:1"}, {"text", "腹痛"}, {"factIds", Json::array({"symptom"})}}
            });
            Json candidate = {{"text", "肝破裂，伴腹痛"}, {"logic", {{"op", "all"}, {"children", children}}}};
            auto symptomOnly = Json::array({{{"conditionId", "C:1"}, {"reason", "objective_satisfied"}}});
            auto primary = Json::array({{{"conditionId", "C:0"}, {"reason", "objective_satisfied"}}});
            if (medicalPendingSupport(candidate, symptomOnly, Json::array(), material, evidence) ||
                !medicalPendingSupport(candidate, primary, Json::array(), material, evidence)) {
                std::cerr << "An accompanying symptom cannot establish the primary injury\n";
                return 1;
            }
            Material explicitInjury(std::vector<Source>{{"description", normalize("肝破裂，伴腹痛。")}}, "");
            if (!medicalPendingSupport(candidate, symptomOnly, Json::array(), explicitInjury, evidence)) {
                std::cerr << "An omitted primary finding must remain available for review\n";
                return 1;
            }
            candidate["text"] = "股骨骨折，伴疼痛";
            candidate["logic"]["children"][0]["text"] = "股骨骨折";
            candidate["logic"]["children"][1]["text"] = "疼痛";
            Material paraphrase(std::vector<Source>{{"description", normalize("股骨骨裂，伴疼痛。")}}, "");
            Material denied(std::vector<Source>{{"description", normalize("未见股骨骨裂，伴疼痛。")}}, "");
            Material otherBone(std::vector<Source>{{"description", normalize("胫骨骨裂，伴疼痛。")}}, "");
            if (!medicalPendingSupport(candidate, symptomOnly, Json::array(), paraphrase, evidence) ||
                medicalPendingSupport(candidate, symptomOnly, Json::array(), denied, evidence) ||
                medicalPendingSupport(candidate, symptomOnly, Json::array(), otherBone, evidence)) {
                std::cerr << "Paraphrased primary findings need matching anatomy and positive context\n";
                return 1;
            }
        }
        {
            const auto& standard = catalog("injury");
            for (const auto& [text, expected] : std::vector<std::pair<std::string, bool>>{
                     {"右股骨骨折，左肋骨粉碎性骨折。", true},
                     {"右股骨粉碎性骨折，左肋骨骨折。", false},
                     {"右股骨骨折，复查右股骨为粉碎性骨折。", false},
                     {"右股骨骨折，左肋骨骨折，复查为粉碎性骨折。", false}}) {
                std::vector<Source> sources{{"description", normalize(text)}};
                Material material(sources, "");
                auto evidence = verify(material, sources, Json::array(), true, &standard);
                if ((checkClause(standard, "5.9.4.f", material, evidence) == true) != expected) {
                    std::cerr << "Fracture qualifiers must apply to the same named bone\n";
                    return 1;
                }
            }
        }
        {
            const auto& standard = catalog("injury");
            for (const auto& [text, expected] : std::vector<std::pair<std::string, bool>>{
                     {"右胫骨平台骨折，右腓骨上端骨折。", true},
                     {"右胫骨平台骨折，复查右胫骨平台骨折。", false},
                     {"右胫骨平台骨折，未见右腓骨上端骨折。", false},
                     {"四肢长骨两处骨折。", true}}) {
                std::vector<Source> sources{{"description", normalize(text)}};
                Material material(sources, "");
                auto evidence = verify(material, sources, Json::array(), true, &standard);
                if ((checkClause(standard, "5.9.3.e", material, evidence) == true) != expected) {
                    std::cerr << "Long-bone fracture counts must preserve distinct positive sites\n";
                    return 1;
                }
            }
        }
        {
            const auto& standard = catalog("injury");
            for (const auto& [text, expected] : std::vector<std::pair<std::string, bool>>{
                     {"右肩胛骨骨折", false}, {"肩胛骨骨皮质见砍痕", true}}) {
                Material material(std::vector<Source>{{"description", normalize(text)}}, "");
                Evidence evidence;
                // Existing facts must not prevent recording a necessary proof.
                for (size_t i = 0; i < 200; ++i) {
                    Fact filler{};
                    filler.id = "F" + std::to_string(i + 1);
                    evidence.facts.push_back(std::move(filler));
                }
                Json checks = Json::array({{{"conditionId", "5.12.5.a:0"}, {"quote", text},
                    {"passageId", material.passages.front().id()}, {"factIds", Json::array()},
                    {"relation", "synonym"}, {"status", "satisfied"}, {"rationale", "核对骨皮质损伤性质"}}});
                if ((confirmModelClause(standard, material, evidence, "5.12.5.a", checks, true).status == "preliminary") != expected) {
                    std::cerr << "A fracture cannot establish a cortical cut mark\n";
                    return 1;
                }
            }
        }
        {
            const auto& standard = catalog("injury");
            for (const auto& [text, expected] : std::vector<std::pair<std::string, bool>>{
                     {"肝破裂行肝修补术。", true},
                     {"肝破裂保守治疗，胰腺行手术治疗。", false},
                     {"肝破裂，胰腺手术治疗。", false}}) {
                std::vector<Source> sources{{"description", normalize(text)}};
                Material material(sources, "");
                auto evidence = verify(material, sources, Json::array(), true, &standard);
                if ((checkClause(standard, "5.7.2.c", material, evidence) == true) != expected) {
                    std::cerr << "Organ rupture and surgery must have a shared medical scope\n";
                    return 1;
                }
            }
        }
        {
            auto standard = catalog("injury");
            for (auto& clause : standard.document["clauses"])
                if (clause.at("id") == "5.3.4.b")
                    clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                        {"op", "condition"}, {"sourceText", "右肋骨骨折"}, {"conditionText", "右肋骨骨折"},
                        {"factMatch", {{"field", "unextracted_finding"}, {"values", Json::array({"右肋骨骨折"})}}}}}};
            Material material(std::vector<Source>{{"description", normalize("右肋骨骨折。")}}, "");
            Json checks = Json::array({{{"conditionId", "5.3.4.b:0"}, {"quote", "右肋骨骨折"},
                {"passageId", material.passages.front().id()}, {"factIds", Json::array()},
                {"relation", "direct"}, {"status", "satisfied"}, {"rationale", ""}}});
            Evidence evidence;
            const auto result = confirmModelClause(standard, material, evidence, "5.3.4.b", checks, true);
            const auto trace = result.diagnostics.value("conditionValidation", Json::array());
            if (result.status != "preliminary" || std::none_of(trace.begin(), trace.end(), [](const Json& item) {
                    return item.value("reason", std::string{}) == "semantic_supported";
                })) {
                std::cerr << "Exact direct evidence must not require a redundant rationale\n";
                return 1;
            }
        }
        {
            auto standard = catalog("injury");
            for (auto& clause : standard.document["clauses"])
                if (clause.at("id") == "5.3.4.b")
                    clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                        {"op", "condition"}, {"sourceText", "神经系统症状和体征"},
                        {"conditionText", "神经系统症状和体征"},
                        {"factMatch", {{"field", "clinical_finding"},
                                       {"values", Json::array({"神经系统症状和体征"})}}}}}};
            Material material(std::vector<Source>{{"description", normalize("巴宾斯基征阳性。")}}, "");
            for (const char* rationale : {"巴宾斯基征阳性属于神经系统体征", "符合条件", "医学对应"}) {
                Evidence evidence;
                Json checks = Json::array({{{"conditionId", "5.3.4.b:0"}, {"quote", "巴宾斯基征阳性"},
                    {"passageId", material.passages.front().id()}, {"factIds", Json::array()},
                    {"relation", "direct"}, {"status", "satisfied"}, {"rationale", rationale}}});
                if (confirmModelClause(standard, material, evidence, "5.3.4.b", checks, true).status == "preliminary") {
                    std::cerr << "A rationale cannot establish a direct clinical match\n";
                    return 1;
                }
            }
            Material unrelated(std::vector<Source>{{"description", normalize("右肋骨骨折。")}}, "");
            Evidence evidence;
            Json unrelatedCheck = Json::array({{{"conditionId", "5.3.4.b:0"}, {"quote", "右肋骨骨折"},
                {"passageId", unrelated.passages.front().id()}, {"factIds", Json::array()},
                {"relation", "direct"}, {"status", "satisfied"}, {"rationale", "原文明确记载"}}});
            if (confirmModelClause(standard, unrelated, evidence, "5.3.4.b", unrelatedCheck, true).status == "preliminary") {
                std::cerr << "An unrelated injury must not establish a neurological finding\n";
                return 1;
            }
        }
        {
            Material material(std::vector<Source>{{"description", normalize("受伤时年龄30岁。右股骨骨折。")}}, "");
            Evidence evidence;
            Fact age{}; age.id = "age"; age.field = "age_at_injury_years"; age.eligible = true;
            Fact injury{}; injury.id = "injury"; injury.field = "injury_type"; injury.eligible = true;
            evidence.facts = {age, injury};
            Json candidate = {{"text", "股骨骨折"}, {"logic", {{"op", "all"}, {"children", Json::array({
                Json{{"conditionId", "C:0"}, {"factIds", Json::array({"age"})}},
                Json{{"conditionId", "C:1"}, {"factIds", Json::array({"injury"})}}
            })}}}};
            const Json ageOnly = Json::array({{{"conditionId", "C:0"}, {"reason", "objective_satisfied"}},
                {{"conditionId", "C:1"}, {"reason", "semantic_unresolved"}}});
            const Json injurySupport = Json::array({{{"conditionId", "C:1"}, {"reason", "objective_satisfied"}}});
            const Json ungrounded = Json::array({{{"conditionId", "C:1"}, {"reason", "measurement_not_verified"}}});
            Json checks = Json::array({{{"conditionId", "C:1"}, {"relation", "direct"},
                {"quote", "右股骨骨折"}, {"passageId", material.passages.back().id()}}});
            if (medicalPendingSupport(candidate, ageOnly, Json::array(), material, evidence) ||
                !medicalPendingSupport(candidate, injurySupport, Json::array(), material, evidence) ||
                !medicalPendingSupport(candidate, ungrounded, checks, material, evidence)) {
                std::cerr << "Pending grades require medical support rather than demographic conditions alone\n";
                return 1;
            }
            checks[0]["quote"] = "不存在的原文";
            if (medicalPendingSupport(candidate, ungrounded, checks, material, evidence)) {
                std::cerr << "Ungrounded pending evidence must not block grading\n";
                return 1;
            }
            Material negative(std::vector<Source>{{"description", normalize("未见右股骨骨折。")}}, "");
            checks[0]["quote"] = "右股骨骨折";
            checks[0]["passageId"] = negative.passages.front().id();
            if (medicalPendingSupport(candidate, ungrounded, checks, negative, Evidence{})) {
                std::cerr << "A cropped negative finding cannot support a pending positive grade\n";
                return 1;
            }
        }
        if (clauseEvidenceSiteCompatible("肾损伤致肾性高血压。", "右股骨粉碎性骨折") ||
            !clauseEvidenceSiteCompatible("肾损伤致肾性高血压。", "肾损伤致肾性高血压") ||
            !clauseEvidenceSiteCompatible("肾损伤；股骨骨折。", "右股骨粉碎性骨折")) {
            std::cerr << "Opaque candidate support must match a relevant injury site\n";
            return 1;
        }
        {
            auto standard = catalog("injury");
            Json alternatives = Json::array();
            Evidence evidence;
            std::string sourceText;
            for (int i = 0; i < 257; ++i) {
                const auto value = "路径证据" + std::to_string(i);
                alternatives.push_back({{"op", "condition"}, {"sourceText", value}, {"conditionText", value},
                    {"factMatch", {{"field", "clinical_finding"}, {"values", Json::array({value})}}}});
                Fact fact{};
                fact.id = "path-" + std::to_string(i);
                fact.field = "clinical_finding";
                fact.evidence = value;
                fact.value = value;
                fact.source = "description";
                fact.event = "E1";
                fact.certainty = "reported";
                fact.eligible = true;
                fact.injuryEntity = i == 256 ? "target-injury" : "other-injury-" + std::to_string(i);
                evidence.facts.push_back(std::move(fact));
                sourceText += value + "。";
            }
            Fact required{};
            required.id = "required";
            required.field = "clinical_finding";
            required.evidence = "必要证据";
            required.value = "必要证据";
            required.source = "description";
            required.event = "E1";
            required.certainty = "reported";
            required.eligible = true;
            required.injuryEntity = "target-injury";
            evidence.facts.push_back(std::move(required));
            sourceText += "必要证据。";
            for (auto& clause : standard.document["clauses"])
                if (clause.at("id") == "5.1.4.a")
                    clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                        {"op", "all"}, {"children", Json::array({
                            Json{{"op", "any"}, {"children", alternatives}},
                            Json{{"op", "condition"}, {"sourceText", "必要证据"}, {"conditionText", "必要证据"},
                                 {"factMatch", {{"field", "clinical_finding"}, {"values", Json::array({"必要证据"})}}}}
                        })}}}};
            Material material(std::vector<Source>{{"description", normalize(sourceText)}}, "");
            if (checkClause(standard, "5.1.4.a", material, evidence) != true) {
                std::cerr << "A coherent proof beyond the previous 256-path limit must remain discoverable\n";
                return 1;
            }
        }
        {
            const auto& standard = catalog("injury");
            for (const auto& [text, expected] : std::vector<std::pair<std::string, bool>>{
                     {"检查示鼻骨及左侧上颌骨额突骨折", true},
                     {"颅内未见其它异常，鼻骨及左侧上颌骨额突骨折", true},
                     {"检查未见鼻骨及左侧上颌骨额突骨折", false},
                     {"检查示鼻骨及左侧上颌骨额突疑似骨折", false}}) {
                std::vector<Source> sources{{"description", normalize(text)}};
                Material material(sources, "");
                auto evidence = verify(material, sources, Json::array(), true, &standard);
                if ((checkClause(standard, "5.2.4.o", material, evidence) == true) != expected) {
                    std::cerr << "Coordinated fracture sites must preserve the shared diagnosis: " << text << "\n";
                    return 1;
                }
            }
        }
        {
            auto standard = catalog("injury");
            for (auto& clause : standard.document["clauses"])
                if (clause.at("id") == "5.3.4.b")
                    clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                        {"op", "condition"}, {"sourceText", "神经系统症状和体征"},
                        {"conditionText", "神经系统症状和体征"},
                        {"factMatch", {{"field", "clinical_finding"},
                                       {"values", Json::array({"神经系统症状和体征"})}}}}}};
            const std::string quote = "左侧第6-12肋骨骨折";
            Material material(std::vector<Source>{{"description", normalize(quote)}}, "");
            Evidence evidence;
            Json checks = Json::array({{{"status", "satisfied"}, {"quote", quote},
                {"conditionId", "5.3.4.b:0"}, {"passageId", material.passages.front().id()},
                {"factIds", Json::array()}, {"rationale", "肋骨骨折为胸部损伤，非神经系统损伤。"},
                {"relation", "subtype"}}});
            if (confirmModelClause(standard, material, evidence, "5.3.4.b", checks, true).status == "preliminary") {
                std::cerr << "A rationale explicitly denying the required medical system cannot support it\n";
                return 1;
            }
        }
        const Json pending = Json::array({{{"reason", "semantic_unresolved"}}});
        const Json contradicted = Json::array({{{"reason", "objective_contradicted"}}});
        const Json invalidCitation = Json::array({{{"reason", "citation_outside_input"}}});
        const Json duplicate = Json::array({{{"reason", "duplicate_condition_id"}}});
        const Json measurement = Json::array({{{"reason", "measurement_threshold_unconfirmed"}}});
        if (!unresolvedGradeProposal(pending, true) || unresolvedGradeProposal(pending, false) ||
            !unresolvedGradeProposal(invalidCitation, true) || !unresolvedGradeProposal(duplicate, true) ||
            !unresolvedGradeProposal(measurement, false) ||
            unresolvedGradeProposal(contradicted, true)) {
            std::cerr << "Unverified primary grades must remain pending across batches\n";
            return 1;
        }
    }
    if (argc == 3 && std::string(argv[1]) == "--inspect") {
        Json request;
        std::cin >> request;
        const auto& standard = catalog(argv[2]);
        std::vector<Source> sources{{"description", normalize(request.at("description").get<std::string>())}};
        Material material(sources, "");
        auto evidence = verify(material, sources, request.value("extractions", Json::array()), true, &standard);
        std::map<std::string, std::string> snapshotIds;
        // Offline snapshots do not expose internal eligibility. Locate every
        // restored quote and conservatively infer eligibility for diagnostics.
        if (request.contains("snapshotFacts")) {
            for (const auto& item : request.at("snapshotFacts")) {
                Fact f{};
                const auto savedId = item.value("id", std::string{});
                if (savedId.empty()) continue;
                f.id = "snapshot-" + savedId;
                f.field = item.value("field", std::string{});
                f.evidence = item.value("evidence", std::string{});
                f.certainty = item.value("certainty", std::string{});
                f.source = item.value("source", "") == "description" ? "description" : "";
                f.event = item.contains("eventId") && item.at("eventId").is_string() ? item.at("eventId").get<std::string>() : "";
                f.injuryEntity = item.value("injuryId", std::string{});
                f.value = item.at("value");
                f.refs = item.value("sourceRefs", Json::array());
                f.parents = item.value("derivedFrom", Strings{});
                if (item.contains("dimensions")) {
                    const auto& dims = item.at("dimensions");
                    if (dims.contains("magnitude") && dims.at("magnitude").is_object()) {
                        const auto& m = dims.at("magnitude");
                        if (m.contains("value") && m.at("value").is_number()) f.number = m.at("value").get<double>();
                        f.unit = m.value("unit", std::string{});
                    }
                    if (dims.contains("anatomy") && dims.at("anatomy").is_object())
                        f.side = dims.at("anatomy").value("side", std::string{});
                    for (const char* key : {"anatomy", "injury", "function", "temporal", "causality"})
                        if (dims.contains(key) && dims.at(key).is_object() && dims.at(key).contains("quote"))
                            f.attributes[key] = dims.at(key).at("quote");
                }
                const bool located = !f.evidence.empty() && std::any_of(material.passages.begin(), material.passages.end(),
                    [&](const Passage& p) { return p.source == f.source && material.inScope(p) && contains(p.text, f.evidence); });
                f.eligible = located && (f.certainty == "reported" || f.certainty == "observed" || f.certainty == "derived");
                if (!located) continue;
                // Reuse an identical current fact so conflicts also cover the
                // parser's copy. Other snapshot IDs occupy a separate namespace.
                Strings matches;
                for (const auto& other : evidence.facts)
                    if (other.field == f.field && other.source == f.source &&
                        (other.event == f.event || (f.event.empty() && !other.event.empty() && other.event.front() == 'U')) &&
                        other.evidence == f.evidence && other.value == f.value)
                        matches.push_back(other.id);
                if (matches.size() == 1) snapshotIds[savedId] = matches.front();
                else {
                    snapshotIds[savedId] = f.id;
                    evidence.facts.push_back(std::move(f));
                }
            }
            for (auto& fact : evidence.facts)
                if (fact.id.rfind("snapshot-", 0) == 0)
                    for (auto& parent : fact.parents) {
                        const auto mapped = snapshotIds.find(parent);
                        parent = mapped == snapshotIds.end() ? "snapshot-" + parent : mapped->second;
                    }
        }
        // Optional conflict-only snapshot for offline diagnostic replay. Restore
        // only quotes located in the supplied source; never mark them eligible.
        if (request.contains("conflictedFacts")) {
            for (const auto& saved : request.at("conflictedFacts")) {
                if (saved.value("certainty", "") != "conflicted" || saved.value("source", "") != "description")
                    continue;
                if (snapshotIds.count(saved.at("id").get<std::string>())) continue;
                const auto quote = saved.value("evidence", std::string{});
                if (quote.empty()) continue;
                for (const auto& p : material.passages) {
                    if (!material.inScope(p) || !contains(p.text, quote)) continue;
                    Fact fact{};
                    fact.id = "snapshot-" + saved.at("id").get<std::string>();
                    fact.field = saved.value("field", std::string{"clinical_finding"});
                    fact.source = p.source; fact.event = p.event; fact.evidence = quote;
                    fact.value = quote; fact.certainty = "conflicted"; fact.eligible = false;
                    fact.refs = Json::array({{{"passageId", p.id()}}});
                    evidence.facts.push_back(std::move(fact));
                    break;
                }
            }
        }
        if (request.contains("conflicts"))
            for (const auto& conflict : request.at("conflicts")) {
                Strings ids;
                for (const auto& id : conflict.at("factIds")) {
                    const auto saved = id.get<std::string>();
                    const auto mapped = snapshotIds.find(saved);
                    ids.push_back(mapped == snapshotIds.end() ? "snapshot-" + saved : mapped->second);
                }
                evidence.conflicts.push_back({{"factIds", ids}, {"reason", conflict.value("reason", std::string{})}});
            }
        Strings evidenceIds;
        Json deferred = Json::array();
        Json retrievalStages = Json::object();
        auto evidenceOptions = evidenceCandidates(standard, material, evidence, evidenceIds, &retrievalStages, &deferred);
        Json replayCandidates = evidenceOptions;
        for (const auto& candidate : deferred) replayCandidates.push_back(candidate);
        // Historical snapshots use the unexpanded catalog's condition indices.
        // Match complete leaf definitions, never infer a new index from position.
        size_t legacyRemapped = 0, legacyUnmapped = 0;
        std::map<std::string, std::map<std::string, std::string>> legacyMaps;
        auto remapLegacy = [&](Json checks) {
            if (!request.value("legacyConditionIds", false)) return checks;
            for (auto it = checks.begin(); it != checks.end();) {
                if (!it->is_object()) { it = checks.erase(it); ++legacyUnmapped; continue; }
                const auto key = it->value("conditionId", std::string{});
                const auto split = key.rfind(':');
                if (split == std::string::npos) { it = checks.erase(it); ++legacyUnmapped; continue; }
                const auto clauseId = key.substr(0, split);
                auto [mapping, fresh] = legacyMaps.try_emplace(clauseId);
                if (fresh) {
                    auto leaves = [](const Json& root) {
                        Json result = Json::array();
                        std::function<void(const Json&)> visit = [&](const Json& node) {
                            const auto op = node.value("op", std::string{});
                            if ((op == "all" || op == "any") && node.contains("children"))
                                for (const auto& child : node.at("children")) visit(child);
                            else result.push_back(node);
                        };
                        visit(root);
                        return result;
                    };
                    const auto* current = standard.findClause(clauseId);
                    if (current) {
                        for (const auto& original : standard.sourceDocument.at("clauses")) {
                            if (original.at("id") != clauseId) continue;
                            const auto before = leaves(Json(original.at("conditionLogic").at("logic")));
                            const auto after = leaves(current->at("conditionLogic").at("logic"));
                            for (size_t i = 0; i < before.size(); ++i) {
                                size_t count = 0, match = 0;
                                for (size_t j = 0; j < after.size(); ++j)
                                    if (before[i] == after[j]) { ++count; match = j; }
                                if (count == 1)
                                    mapping->second[clauseId + ":" + std::to_string(i)] =
                                        clauseId + ":" + std::to_string(match);
                            }
                            break;
                        }
                    }
                }
                const auto found = mapping->second.find(key);
                if (found == mapping->second.end()) { it = checks.erase(it); ++legacyUnmapped; continue; }
                if (found->second != key) ++legacyRemapped;
                (*it)["conditionId"] = found->second;
                ++it;
            }
            return checks;
        };
        Json replay = Json::array();
        Json exclusionReplay = nullptr;
        if (request.contains("exclusionChecks")) {
            const auto checks = remapLegacy(request.at("exclusionChecks"));
            // Match the production global scope, including source-only clauses.
            auto allCandidates = replayCandidates;
            Strings sourceIds, scopeIds;
            for (auto& candidate : sourceExclusionCandidates(standard, material, evidence)) {
                sourceIds.push_back(candidate.at("clauseId").get<std::string>());
                auto existing = std::find_if(allCandidates.begin(), allCandidates.end(), [&](const Json& item) {
                    return item.at("clauseId") == candidate.at("clauseId");
                });
                if (existing == allCandidates.end()) allCandidates.push_back(std::move(candidate));
                else (*existing)["sourceExclusionCandidate"] = true;
            }
            const auto scope = exclusionScope(allCandidates, checks, &evidence, &material);
            for (const auto& candidate : scope)
                scopeIds.push_back(candidate.at("clauseId").get<std::string>());
            Json validation = Json::array();
            const bool accepted = confirmExclusions(material, scope, checks, &evidence, true, &validation);
            exclusionReplay = {{"accepted", accepted}, {"scopeCount", scope.size()}, {"validation", validation},
                               {"scopeClauseIds", scopeIds}, {"sourceClauseIds", sourceIds}};
        }
        if (request.contains("proposals") && request.at("proposals").is_array()) {
            for (const auto& proposal : request.at("proposals")) {
                auto trial = evidence;
                auto checks = remapLegacy(proposal.at("checks"));
                // The original extraction is unavailable in this offline path.
                // Rebind quotations to source passages without trusting old fact IDs.
                for (auto& check : checks)
                    check["factIds"] = Json::array();
                const auto originalChecks = checks;
                checks = selectUnresolvedChecks(replayCandidates, proposal.at("clauseId").get<std::string>(),
                                                checks, material, trial);
                auto result = confirmModelClause(standard, material, trial,
                    proposal.at("clauseId").get<std::string>(), checks, true);
                const auto candidate = std::find_if(replayCandidates.begin(), replayCandidates.end(), [&](const Json& c) {
                    return c.at("clauseId") == proposal.at("clauseId");
                });
                const auto validation = result.diagnostics.value("conditionValidation", Json::array());
                const bool pendingSupport = candidate != replayCandidates.end() &&
                    medicalPendingSupport(*candidate, validation, checks, material, trial);
                Json bindingReplay = nullptr;
                Json unresolvedCause = nullptr;
                if (std::any_of(validation.begin(), validation.end(), [](const Json& item) {
                        const auto reason = item.value("reason", std::string{});
                        return reason == "condition_or_injury_binding_unresolved" || reason == "condition_evidence_incomplete";
                    })) {
                    unresolvedCause = candidate == replayCandidates.end() ? "candidate_not_retrieved" : "condition_evidence_incomplete";
                    if (candidate != replayCandidates.end()) {
                    std::set<std::string> proven;
                    for (const auto& item : validation) {
                        const auto reason = item.value("reason", std::string{});
                        if (reason == "objective_satisfied" || reason == "semantic_supported" || reason == "measurement_verified")
                            proven.insert(item.value("conditionId", std::string{}));
                    }
                    std::function<bool(const Json&)> complete = [&](const Json& node) {
                        if (!node.contains("children")) return proven.count(node.value("conditionId", std::string{})) != 0;
                        const auto& children = node.at("children");
                        return node.at("op") == "any" ? std::any_of(children.begin(), children.end(), complete) :
                            !children.empty() && std::all_of(children.begin(), children.end(), complete);
                    };
                    if (complete(candidate->at("logic"))) {
                        unresolvedCause = "injury_binding";
                        auto scoped = Json::array({*candidate});
                        scoped.front()["bindingPending"] = true;
                        auto bindingTrial = evidence;
                        const auto alternatives = selectUnresolvedChecks(scoped, proposal.at("clauseId").get<std::string>(),
                                                                       originalChecks, material, bindingTrial);
                        const auto rebound = confirmModelClause(standard, material, bindingTrial,
                            proposal.at("clauseId").get<std::string>(), alternatives, true);
                        bindingReplay = rebound.status;
                    }
                    }
                }
                replay.push_back({{"clauseId", proposal.at("clauseId")}, {"status", result.status},
                                  {"unresolvedCause", unresolvedCause}, {"bindingReplayStatus", bindingReplay},
                                  {"grade", result.grade}, {"references", result.refs}, {"validation", result.diagnostics},
                                  {"medicalPendingSupport", pendingSupport}});
            }
        }
        auto ids = request.at("clauses").get<Strings>();
        auto checks = checkClauses(standard, ids, material, evidence);
        // Diagnostic reference clauses are supplied by the caller only.
        // Validate each against an independent copy of the same evidence.
        Json objectiveProofAudit = Json::object();
        if (request.value("objectiveProofAudit", false))
            for (const auto& id : ids) {
                auto trial = evidence;
                const auto proof = confirmModelClause(standard, material, trial, id, Json::array(), true);
                objectiveProofAudit[id] = {{"status", proof.status},
                    {"validation", proof.diagnostics.value("conditionValidation", Json::array())},
                    {"references", proof.refs}};
            }
        Strings candidates;
        auto options = modelCandidates(standard, material, evidence, request.at("description").get<std::string>(), candidates);
        auto candidateChecks = checkClauses(standard, candidates, material, evidence);
        Strings deferredIds;
        for (const auto& candidate : deferred)
            deferredIds.push_back(candidate.at("clauseId").get<std::string>());
        size_t reviewOnly = 0;
        for (const auto& candidate : evidenceOptions)
            reviewOnly += candidate.value("reviewOnly", false);
        Json facts = Json::array();
        for (const auto& fact : evidence.facts)
            facts.push_back(fact.json());
        std::cout << Json{{"legacyRemappedChecks", legacyRemapped}, {"legacyUnmappedChecks", legacyUnmapped},
                          {"checks", checks}, {"objectiveProofAudit", objectiveProofAudit}, {"facts", facts},
                          {"replay", replay}, {"exclusionReplay", exclusionReplay},
                          {"candidateCount", candidates.size()},
                          {"candidateBytes", options.dump().size()}, {"candidateChecks", candidateChecks},
                          {"evidenceCandidateIds", evidenceIds}, {"evidenceCandidateBytes", evidenceOptions.dump().size()},
                          {"evidenceRetrievalStages", retrievalStages},
                          {"deferredCandidateIds", deferredIds},
                          {"evidenceReviewOnlyCount", reviewOnly}}.dump();
        return 0;
    }
    int failures = 0;
    {
        Material material(std::vector<Source>{{"description", normalize("右股骨骨折。左肋骨骨折。")}}, "");
        Evidence first, second;
        recordSemanticQuote(first, material, "右股骨骨折", material.passages.front().id());
        const auto a = recordSemanticQuote(first, material, "左肋骨骨折", material.passages.back().id());
        const auto b = recordSemanticQuote(second, material, "左肋骨骨折", material.passages.back().id());
        if (a.empty() || a != b) {
            std::cerr << "Recorded witnesses must retain identity across independent trials\n";
            ++failures;
        }
    }
    {
        auto standard = catalog("injury");
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.1.2.c")
                clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                    {"op", "condition"}, {"sourceText", "肋骨骨折"}, {"conditionText", "肋骨骨折"},
                    {"factMatch", {{"field", "clinical_finding"}, {"values", Json::array({"肋骨骨折"})}}}}}};
        Material material(std::vector<Source>{{"description", normalize("检查未见肋骨骨折。")}}, "");
        Evidence evidence;
        Json check = {{"conditionId", "5.1.2.c:0"}, {"status", "contradicted"}, {"relation", "contradiction"},
                      {"quote", "未见肋骨骨折"}, {"passageId", material.passages.front().id()},
                      {"factIds", Json::array()}, {"rationale", "原文明确排除该骨折"}};
        const auto result = confirmModelClause(standard, material, evidence, "5.1.2.c", Json::array({check}), true);
        const auto verified = result.diagnostics.value("validatedConditionProofs", Json::array());
        if (result.status == "preliminary" || verified.size() != 1 || verified.front().at("state") != "contradicted" ||
            verified.front().at("check").at("status") != "contradicted") {
            std::cerr << "A verified negative witness must be retained without establishing a grade\n";
            ++failures;
        }
    }
    {
        Json scope = Json::array({{{"clauseId", "A"}, {"text", "肋骨骨折"}, {"logic", {
            {"op", "condition"}, {"conditionId", "A:0"}, {"text", "肋骨骨折"}, {"locked", false}}}}});
        for (const auto& [statement, expected] : std::vector<std::pair<std::string, bool>>{
                 {"全身无明显外伤。", true}, {"各部位未见损伤。", true}, {"胸部检查未见外伤。", false}, {"", false}}) {
            Material material(std::vector<Source>{{"description", normalize(statement + "未见肋骨骨折。")}}, "");
            Evidence evidence;
            const auto passage = material.passages.back().id();
            Json checks = Json::array({{{"conditionId", "A:0"}, {"status", "contradicted"},
                {"relation", "contradiction"}, {"quote", "未见肋骨骨折"}, {"passageId", passage},
                {"rationale", "明确阴性"}}});
            if (confirmExclusions(material, scope, checks, &evidence, true) != expected) {
                std::cerr << "Whole-case exclusion requires an explicit scope beyond local findings\n";
                ++failures;
            }
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [reading, expected] : std::vector<std::pair<std::string, bool>>{
                 {"0.8", false}, {"0.6", true}}) {
            const auto quote = "双眼矫正视力" + reading;
            Material material(std::vector<Source>{{"description", normalize(quote + "。")}}, "");
            Evidence evidence;
            Json checks = Json::array({{{"conditionId", "5.4.4.f:2"}, {"status", "satisfied"},
                {"relation", "synonym"}, {"quote", quote}, {"passageId", material.passages.front().id()},
                {"factIds", Json::array()}, {"rationale", "对应双眼矫正视力"}}});
            const auto result = confirmModelClause(standard, material, evidence, "5.4.4.f", checks, true);
            if ((result.status == "preliminary") != expected) {
                std::cerr << "Unitless decimal thresholds must be independently checked\n";
                ++failures;
            }
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [negative, expected] : std::vector<std::pair<std::string, bool>>{
                 {"未见股骨头坏死", true}, {"不能排除股骨头坏死", false}}) {
            const std::string text = "2020年1月1日因车祸受伤，左股骨颈骨折并已行假体置换，复查" + negative + "。";
            Material material(std::vector<Source>{{"description", normalize(text)}}, "");
            auto passage = std::find_if(material.passages.begin(), material.passages.end(),
                [&](const Passage& p) { return contains(p.text, negative); });
            if (passage == material.passages.end()) { ++failures; continue; }
            Evidence evidence;
            for (const auto& [id, quote] : std::array<std::pair<std::string, std::string>, 2>{{
                     {"F1", "左股骨颈骨折"}, {"F2", "已行假体置换"}}}) {
                Fact fact{};
                fact.id = id; fact.field = "clinical_finding"; fact.value = quote; fact.evidence = quote;
                fact.source = "description"; fact.event = passage->event; fact.injuryEntity = "I1";
                fact.refs = Json::array({{{"passageId", passage->id()}}});
                fact.eligible = true; fact.certainty = "reported";
                evidence.facts.push_back(std::move(fact));
            }
            const auto quote = normalize(text.substr(0, text.size() - std::string("。").size()));
            Json checks = Json::array({{{"conditionId", "5.9.3.g:1"}, {"status", "satisfied"},
                {"relation", "direct"}, {"quote", quote}, {"passageId", passage->id()},
                {"factIds", Json::array()}, {"rationale", "核对同一损伤的复查记录"}}});
            const auto result = confirmModelClause(standard, material, evidence, "5.9.3.g", checks, true);
            if (expected && result.status == "preliminary") {
                const auto proofs = result.diagnostics.value("validatedConditionProofs", Json::array());
                const bool retained = std::any_of(proofs.begin(), proofs.end(), [](const Json& proof) {
                    return proof.at("check").at("conditionId") == "5.9.3.g:1" &&
                           proof.at("state") == "satisfied" && !proof.at("facts").empty();
                });
                if (!retained) {
                    std::cerr << "A satisfied negation must retain its source-backed negative witness\n";
                    ++failures;
                }
            }
            if ((result.status == "preliminary") != expected) {
                std::cerr << "Negated conditions require explicit, scoped exclusion evidence "
                          << result.diagnostics.value("conditionValidation", Json::array()).dump() << '\n';
                ++failures;
            }
        }
    }
    {
        const auto& standard = catalog("injury");
        const std::string first = "四肢长骨骨折不愈合";
        const std::string second = "四肢长骨骨折并发慢性骨髓炎";
        Material material(std::vector<Source>{{"description", normalize(first + "。" + second + "。")}}, "");
        Evidence evidence;
        for (const auto& [id, text, injury] : std::vector<std::tuple<std::string, std::string, std::string>>{
                 {"F1", first, "I1"}, {"F2", second, "I2"}}) {
            Fact fact{};
            fact.id = id; fact.field = "clinical_finding"; fact.value = text; fact.evidence = text;
            fact.source = "description"; fact.event = "E1"; fact.injuryEntity = injury;
            fact.eligible = true; fact.certainty = "reported";
            evidence.facts.push_back(std::move(fact));
        }
        const auto result = confirmModelClause(standard, material, evidence, "5.9.2.l", Json::array(), true);
        if (result.status != "preliminary" || !result.refs.front().contains("proofAlternatives") ||
            result.refs.front().at("proofAlternatives").empty()) {
            std::cerr << "Independent root alternatives must remain available for global comparison\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [quote, source, expected] : std::vector<std::tuple<std::string, std::string, bool>>{
                 {"右大腿骨骨折不愈合", "大腿骨", true}, {"右肋骨骨折不愈合", "肋骨", false}}) {
            Material material(std::vector<Source>{{"description", normalize(quote)}}, "");
            Evidence evidence;
            Json checks = Json::array({{{"conditionId", "5.9.2.l:0"}, {"status", "satisfied"}, {"relation", "subtype"},
                {"quote", quote}, {"passageId", material.passages.front().id()}, {"factIds", Json::array()},
                {"rationale", "部位对应"}, {"siteMapping", {{"source", source}, {"standard", "四肢长骨"}}}}});
            const Json candidate = {{"text", "四肢长骨骨折不愈合"}, {"logic", {
                {"conditionId", "5.9.2.l:0"}, {"text", "四肢长骨骨折不愈合"}}}};
            const Json validation = Json::array({{{"conditionId", "5.9.2.l:0"}, {"reason", "site_unconfirmed"}}});
            if (!unresolvedGradeProposal(validation, false) ||
                medicalPendingSupport(candidate, validation, checks, material, evidence) != expected) {
                std::cerr << "Only grounded plausible mappings may hold a candidate for review\n";
                ++failures;
            }
            const auto unreviewed = confirmModelClause(standard, material, evidence, "5.9.2.l", checks, true);
            if (unreviewed.status == "preliminary") {
                std::cerr << "An unreviewed anatomical mapping cannot establish a grade\n";
                ++failures;
            }
            checks[0]["siteMappingVerified"] = true;
            const auto result = confirmModelClause(standard, material, evidence, "5.9.2.l", checks, true);
            if (result.status == "preliminary") {
                std::cerr << "Repeated model mappings cannot establish an anatomical proof\n";
                ++failures;
            }
        }
    }
    {
        auto standard = catalog("injury");
        for (auto& clause : standard.document.at("clauses")) {
            clause["category"] = "同一类别";
            clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                {"op", "condition"}, {"sourceText", "受伤时年龄"}, {"conditionText", "受伤时年龄"},
                {"predicate", {{"field", "age_at_injury_years"}, {"operator", "gte"}, {"value", 18}, {"unit", "岁"}}}}}};
        }
        std::vector<Source> sources{{"description", normalize("左膝关节骨折。受伤时年龄30岁。")}};
        Material material(sources, "");
        Fact age{};
        age.id = "F1"; age.field = "age_at_injury_years"; age.value = 30; age.number = 30; age.unit = "岁";
        age.source = "description"; age.event = material.passages.back().event; age.evidence = "受伤时年龄30岁";
        age.eligible = true; age.certainty = "reported";
        Evidence evidence;
        evidence.facts.push_back(age);
        Strings ids;
        Json deferred = Json::array();
        const auto initial = evidenceCandidates(standard, material, evidence, ids, nullptr, &deferred);
        const bool ageVerified = !deferred.empty() &&
            checkClause(standard, deferred.front().at("clauseId").get<std::string>(), material, evidence) == true;
        if (initial.size() > 1 || !ageVerified) {
            std::cerr << "Age alone must not promote unrelated clauses or discard deferred candidates\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [clause, condition, quote, expected] :
             std::vector<std::tuple<std::string, std::string, std::string, bool>>{
                 {"5.10.2.d", "5.10.2.d:1", "右拇指损伤", false},
                 {"5.10.2.d", "5.10.2.d:1", "右拇指缺失超过指间关节", true},
                 {"5.6.4.h", "5.6.4.h:0", "呼吸困难", false},
                 {"5.6.4.h", "5.6.4.h:0", "胸部挤压出现窒息征象", true}}) {
            Material material(std::vector<Source>{{"description", normalize(quote)}}, "");
            Evidence evidence;
            Json checks = Json::array({{{"conditionId", condition}, {"status", "satisfied"}, {"relation", "synonym"},
                {"quote", quote}, {"passageId", material.passages.front().id()}, {"factIds", Json::array()},
                {"rationale", "医学语义对应"}}});
            if ((confirmModelClause(standard, material, evidence, clause, checks, true).status == "preliminary") != expected) {
                std::cerr << "Semantic support must retain explicit boundaries and occurrence context\n";
                ++failures;
            }
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize(
            "左正中神经肘部以上损伤。右正中神经肘部以上损伤。右手遗留肌瘫（肌力2级）。左手遗留肌瘫（肌力2级）。")}};
        Material material(sources, "");
        Evidence evidence;
        const std::vector<std::string> quotes{"左正中神经肘部以上损伤", "右正中神经肘部以上损伤", "右手遗留肌瘫(肌力2级)",
                                              "左手遗留肌瘫(肌力2级)"};
        for (size_t i = 0; i < quotes.size(); ++i) {
            Fact fact{};
            fact.id = "F" + std::to_string(i + 1); fact.field = "other";
            fact.value = quotes[i]; fact.evidence = quotes[i]; fact.source = "description";
            fact.event = "E1"; fact.injuryEntity = i == 0 || i == 3 ? "I1" : "I2";
            fact.eligible = true; fact.certainty = "reported";
            fact.refs.push_back({{"passageId", material.passages[i].id()}});
            evidence.facts.push_back(std::move(fact));
        }
        evidence.facts[0].field = "clinical_finding";
        evidence.facts[0].value = "正中神经肘部以上损伤";
        Json checks = Json::array();
        for (size_t i = 0; i < 3; ++i)
            checks.push_back({{"conditionId", i == 2 ? "5.9.2.c:1" : "5.9.2.c:0"},
                {"status", "satisfied"}, {"relation", "synonym"}, {"quote", quotes[i]},
                {"passageId", material.passages[i].id()}, {"factIds", Json::array()}, {"rationale", "核对损伤证据"}});
        {
            Json candidate = Json::array({{{"clauseId", "5.9.2.c"}, {"bindingPending", true}, {"logic", {
                {"op", "all"}, {"children", Json::array({
                    Json{{"conditionId", "5.9.2.c:0"}, {"state", "satisfied"}},
                    Json{{"conditionId", "5.9.2.c:1"}, {"state", "unknown"}}
                })}}}}});
            auto selected = selectUnresolvedChecks(candidate, "5.9.2.c", Json::array({checks[1], checks[2]}), material, evidence);
            auto trial = evidence;
            const auto bound = confirmModelClause(standard, material, trial, "5.9.2.c", selected, true);
            if (selected.size() != 2 || bound.status != "preliminary" ||
                bound.refs.front().at("conditions").at(0).at("factIds") != Json::array({"F2"})) {
                std::cerr << "An independently verified leaf must retain a grounded alternative for injury binding\n";
                ++failures;
            }
        }
        const auto result = confirmModelClause(standard, material, evidence, "5.9.2.c", checks, true);
        if (result.status != "preliminary" || result.refs.front().at("conditions").at(0).at("factIds") != Json::array({"F2"})) {
            std::cerr << "Semantic alternatives must retain the witness linked to the required injury\n";
            ++failures;
        }
        checks.push_back({{"conditionId", "5.9.2.c:1"}, {"status", "satisfied"}, {"relation", "synonym"},
            {"quote", quotes[3]}, {"passageId", material.passages[3].id()}, {"factIds", Json::array()}, {"rationale", "核对另一侧损伤"}});
        const auto both = confirmModelClause(standard, material, evidence, "5.9.2.c", checks, true);
        if (both.status != "preliminary" || !both.refs.front().contains("proofAlternatives") ||
            both.refs.front().at("proofAlternatives").empty()) {
            std::cerr << "Independent complete proofs must reach global comparison\n";
            ++failures;
        }
    }
    {
        auto standard = catalog("injury");
        for (auto& clause : standard.document["clauses"]) {
            if (clause.at("id") != "5.3.4.b") continue;
            clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                {"op", "not"}, {"confirmedBy", {{"field", "diagnosis"}, {"values", Json::array({"右股骨骨折"})}}},
                {"children", Json::array({{{"op", "condition"}, {"conditionText", "右膝骨折"},
                    {"sourceText", "右膝骨折"}, {"factMatch", {{"field", "diagnosis"},
                        {"values", Json::array({"右膝骨折"})}}}}})}}}};
        }
        std::vector<Source> sources{{"description", normalize("右膝骨折。右股骨骨折。")}};
        Material material(sources, "");
        Evidence evidence;
        for (const std::string finding : {"右膝骨折", "右股骨骨折"}) {
            Fact fact{};
            fact.id = finding; fact.field = "diagnosis"; fact.value = finding; fact.evidence = finding;
            fact.source = "description"; fact.event = "E1"; fact.eligible = true; fact.certainty = "reported";
            evidence.facts.push_back(fact);
        }
        if (checkClause(standard, "5.3.4.b", material, evidence) != false) {
            std::cerr << "A confirmed excluded finding must not be overridden by a broader confirmation\n";
            ++failures;
        }
        evidence.facts.erase(evidence.facts.begin());
        if (checkClause(standard, "5.3.4.b", material, evidence) != true) {
            std::cerr << "Explicit alternative confirmation must remain available for unknown findings\n";
            ++failures;
        }
    }
    {
        std::vector<Source> sources{{"description", normalize("右手无名指骨折。")}};
        Material material(sources, "");
        Json candidates = Json::array({{{"clauseId", "C"}, {"reviewOnly", false}, {"logic", {
            {"op", "condition"}, {"conditionId", "C:0"}, {"text", "右手无名指骨折"}, {"locked", false}}}}});
        Json checks = Json::array({{{"conditionId", "C:0"}, {"status", "contradicted"}, {"relation", "contradiction"},
            {"quote", "右手无名指骨折"}, {"passageId", material.passages.front().id()}, {"rationale", "核对骨折"}}});
        if (confirmExclusions(material, candidates, checks, nullptr)) {
            std::cerr << "An anatomical name containing 无 is not a negative finding\n";
            ++failures;
        }
    }
    {
        std::vector<Source> sources{{"description", normalize("检查未见右膝骨折。查体未见右膝骨折。")}};
        Material material(sources, "");
        Json candidates = Json::array({{{"clauseId", "C"}, {"reviewOnly", false}, {"logic", {
            {"op", "condition"}, {"conditionId", "C:0"}, {"text", "右膝骨折"}, {"locked", false}}}}});
        Json checks = Json::array();
        for (const auto& passage : material.passages)
            checks.push_back({{"conditionId", "C:0"}, {"status", "contradicted"}, {"relation", "contradiction"},
                {"quote", passage.text}, {"passageId", passage.id()}, {"rationale", "核对骨折检查"}});
        if (checks.size() != 2 || !confirmExclusions(material, candidates, checks, nullptr)) {
            std::cerr << "Independent negative quotations may support the same exclusion\n";
            ++failures;
        }
        checks.back()["status"] = "satisfied";
        if (confirmExclusions(material, candidates, checks, nullptr)) {
            std::cerr << "Opposing exclusion verdicts must remain unresolved\n";
            ++failures;
        }
    }
    {
        auto standard = catalog("injury");
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.3.4.b")
                clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                    {"op", "condition"}, {"sourceText", "开放性颞骨骨折"}, {"conditionText", "开放性颞骨骨折"},
                    {"factMatch", {{"field", "diagnosis"}, {"values", Json::array({"开放性颞骨骨折"})}}}
                }}};
        std::vector<Source> sources{{"description", normalize("开放性颞骨骨折")}};
        Material material(sources, "");
        Evidence evidence;
        Fact fact{};
        fact.id = "F1"; fact.field = "clinical_finding"; fact.value = "开放性颞骨骨折";
        fact.evidence = "开放性颞骨骨折"; fact.source = "description"; fact.event = "E1";
        fact.eligible = true; fact.certainty = "reported";
        evidence.facts.push_back(fact);
        if (checkClause(standard, "5.3.4.b", material, evidence) != true) {
            std::cerr << "A complete literal finding must survive a different extraction field\n";
            return 1;
        }
        evidence.facts.front().eligible = false;
        if (checkClause(standard, "5.3.4.b", material, evidence) == true) {
            std::cerr << "An ineligible literal finding cannot establish a condition\n";
            return 1;
        }
    }
    {
        auto standard = catalog("injury");
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.9.3.e") {
                auto leaf = clause.at("conditionLogic").at("logic").at("children").at(0);
                clause["conditionLogic"]["logic"] = leaf;
            }
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"股骨粉碎性骨折", true}, {"肱骨粉碎性骨折", true}, {"肋骨粉碎性骨折", false}}) {
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            Evidence evidence;
            Json checks = Json::array({{{"status", "satisfied"}, {"quote", quote}, {"conditionId", "5.9.3.e:0"},
                {"passageId", material.passages.front().id()}, {"factIds", Json::array()},
                {"rationale", "核对长骨及骨折形态"}, {"relation", "direct"}}});
            if ((confirmModelClause(standard, material, evidence, "5.9.3.e", checks, true).status == "preliminary") != expected) {
                std::cerr << "Long-bone criteria must accept specific long bones only\n";
                ++failures;
            }
        }
    }
    {
        auto standard = catalog("injury");
        Material material(std::vector<Source>{{"description", normalize("测量甲3cm。测量乙4cm。")}}, "");
        Evidence evidence;
        Fact first{}, second{};
        first.id = "F1"; first.field = "test_a"; first.number = 3; first.unit = "cm";
        first.evidence = "测量甲3cm"; first.source = "description"; first.event = "E1"; first.eligible = true;
        second = first; second.id = "F2"; second.field = "test_b"; second.number = 4; second.evidence = "测量乙4cm";
        evidence.facts = {first, second};
        auto leaf = [](const char* field) {
            return Json{{"op", "condition"}, {"predicate", {{"field", field}, {"operator", "gte"},
                {"value", 2}, {"unit", "cm"}}}};
        };
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.1.4.a")
                clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                    {"op", "any"}, {"children", Json::array({leaf("test_a"), leaf("test_b")})}}}};
        evidence.conflicts.push_back({{"factIds", Json::array({"F1", "disputed"})}, {"reason", "原文冲突"}});
        const auto decision = confirmModelClause(standard, material, evidence, "5.1.4.a", Json::array(), true);
        if (decision.status != "preliminary" || decision.refs.empty() ||
            decision.refs.front().at("conditions").size() != 1 ||
            decision.refs.front().at("conditions").front().at("factIds") != Json::array({"F2"})) {
            std::cerr << "A complete undisputed alternative must remain available\n";
            ++failures;
        }
        evidence.conflicts.push_back({{"factIds", Json::array({"F2", "disputed2"})}, {"reason", "原文冲突"}});
        if (confirmModelClause(standard, material, evidence, "5.1.4.a", Json::array(), true).status == "preliminary") {
            std::cerr << "Disputed alternatives cannot establish a grade\n";
            ++failures;
        }
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.1.4.a")
                clause["conditionLogic"]["logic"] = leaf("test_a");
        evidence.facts[1].field = "test_a";
        evidence.conflicts.erase(evidence.conflicts.begin() + 1);
        const auto single = confirmModelClause(standard, material, evidence, "5.1.4.a", Json::array(), true);
        if (single.status != "preliminary" || single.refs.empty() ||
            single.refs.front().at("conditions").front().at("factIds") != Json::array({"F2"})) {
            std::cerr << "An undisputed measurement must remain available for a single condition\n";
            ++failures;
        }
    }
    {
        auto standard = catalog("injury");
        const Strings labels{"临床证据甲", "临床证据乙", "临床证据丙", "临床证据丁", "临床证据戊"};
        std::vector<Source> sources{{"description", normalize(join(labels, "。") + "。")}};
        Material material(sources, "");
        Json children = Json::array();
        Evidence evidence;
        for (const auto& label : labels) {
            children.push_back({{"op", "condition"}, {"sourceText", label}, {"conditionText", label},
                {"factMatch", {{"field", "clinical_finding"}, {"values", Json::array({label})}}}});
            for (int i = 0; i < 6; ++i) {
                Fact fact{};
                fact.id = "F" + std::to_string(evidence.facts.size() + 1);
                fact.field = "clinical_finding"; fact.value = label; fact.evidence = label;
                fact.source = "description"; fact.event = "E1"; fact.injuryEntity = "I1";
                fact.certainty = "reported"; fact.eligible = true;
                evidence.facts.push_back(fact);
            }
        }
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.3.4.b")
                clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                    {"op", "all"}, {"children", children}}}};
        auto first = confirmModelClause(standard, material, evidence, "5.3.4.b", Json::array(), true);
        evidence.conflicts.push_back({{"factIds", Json::array({"F1", "F-disputed"})}, {"reason", "原文冲突"}});
        auto alternate = confirmModelClause(standard, material, evidence, "5.3.4.b", Json::array(), true);
        bool disputed = false;
        if (!alternate.refs.empty())
            for (const auto& condition : alternate.refs.front().at("conditions"))
                for (const auto& id : condition.at("factIds"))
                    disputed |= id == "F1";
        if (first.status != "preliminary" || alternate.status != "preliminary" || disputed) {
            std::cerr << "Complete proofs and undisputed alternatives must remain available\n";
            return 1;
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"面部创口长4cm，左颊部创口长4cm。", false},
                 {"左面颊创口长4cm，左颊部创口长4cm。", false},
                 {"左颊部创口长4cm，右颊部创口长4cm。", true}}) {
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            auto evidence = verify(material, sources, Json::array(), true, &standard);
            const bool total = std::any_of(evidence.facts.begin(), evidence.facts.end(), [](const Fact& f) {
                return f.field == "aggregate_wound_length_cm" && f.aggregateRegion == "face";
            });
            if (total != expected) {
                std::cerr << "Overlapping facial sites cannot establish separate wounds\n";
                ++failures;
            }
            if ((checkClause(standard, "5.2.4.a", material, evidence) == true) != expected) {
                std::cerr << "A verified facial total must satisfy the cumulative condition\n";
                ++failures;
            }
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"头皮创口长4cm，头顶部创口长4cm。", false},
                 {"头皮创口长4cm，头顶部创口长4cm，另见枕部创口长0.1cm。", false},
                 {"后枕部创口长4cm，枕部创口长4cm。", false},
                 {"左颞部创口长4cm，右颞部创口长4cm。", true},
                 {"头顶部创口长4cm，另见枕部创口长4cm。", true},
                 {"头顶部创口长4cm，右枕部创口长4cm。", true}}) {
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            auto evidence = verify(material, sources, Json::array(), true, &standard);
            const bool reaches = checkClause(standard, "5.1.4.a", material, evidence) == true;
            if (reaches != expected) {
                std::cerr << "Overlapping scalp locations cannot establish separate wounds\n";
                ++failures;
            }
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("头皮两处创口分别长3.995cm、4cm。")}};
        Material material(sources, "");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        bool exactTotal = false;
        for (const auto& fact : evidence.facts)
            if (fact.field == "aggregate_wound_length_cm" && fact.number &&
                std::abs(*fact.number - 7.995) < 1e-10 && scalpParentsSupportTotal(fact, evidence.facts))
                exactTotal = true;
        if (!exactTotal || checkClause(standard, "5.1.4.a", material, evidence) == true) {
            std::cerr << "Accumulated measurements must retain source precision\n";
            ++failures;
        }
    }
    {
        auto standard = catalog("injury");
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.1.4.a")
                clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                    {"op", "condition"}, {"predicate", {{"field", "test_measurement"},
                    {"operator", "gte"}, {"value", 3}, {"unit", "cm"}}}}}};
        std::vector<Source> sources{{"description", normalize("左侧测量1cm。")}};
        Material material(sources, "");
        Evidence evidence;
        Fact fact{};
        fact.id = "F1"; fact.field = "test_measurement"; fact.number = 1; fact.unit = "cm";
        fact.evidence = "左侧测量1cm"; fact.source = "description"; fact.event = "E1"; fact.eligible = true;
        evidence.facts = {fact};
        if (checkClause(standard, "5.1.4.a", material, evidence).has_value()) {
            std::cerr << "An unscoped measurement cannot exclude all injuries\n";
            ++failures;
        }
    }
    {
        auto standard = catalog("injury");
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.1.4.d")
                clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                    {"op", "condition"}, {"sourceText", "颅骨骨折伴脱位"}, {"conditionText", "颅骨骨折伴脱位"}}}};
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"颅骨骨折", false}, {"颅骨骨折伴脱位", true},
                 {"颅骨骨折伴肩关节脱位", false}, {"颅骨骨折。肩关节脱位", false},
                 {"颅骨骨折，另见颅骨脱位", false}}) {
            std::vector<Source> sources{{"description", normalize(quote + "。")}};
            Material material(sources, "");
            Evidence evidence;
            Json checks = Json::array({{{"status", "satisfied"}, {"quote", quote},
                {"conditionId", "5.1.4.d:0"}, {"passageId", material.passages.front().id()},
                {"factIds", Json::array()}, {"rationale", "核对损伤性质"}, {"relation", "synonym"}}});
            const bool accepted = confirmModelClause(standard, material, evidence, "5.1.4.d", checks, true).status == "preliminary";
            if (accepted != expected) {
                std::cerr << "Conjoined injury types must each be supported\n";
                ++failures;
            }
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("右股骨骨折。")}};
        Material material(sources, "");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        const auto decision = confirmModelClause(standard, material, evidence, "5.9.4.f", Json::array(), true);
        if (decision.status != "preliminary" || decision.refs.empty() ||
            !decision.refs.front().at("conditions").front().contains("verifiedRequirement")) {
            std::cerr << "Unitless scoped predicates must retain their verified requirement\n";
            ++failures;
        }
    }
    {
        auto standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("受伤时年龄12岁。测量2.4cm。受伤时年龄25岁。复测3.2cm。")}};
        Material material(sources, "");
        Evidence evidence;
        Fact age{};
        age.id = "F1"; age.field = "age_at_injury_years"; age.value = 12; age.number = 12;
        age.evidence = "受伤时年龄12岁"; age.source = "description"; age.event = "E1"; age.eligible = true;
        Fact measure{};
        measure.id = "F2"; measure.field = "test_measurement"; measure.number = 2.4; measure.unit = "cm";
        measure.evidence = "测量2.4cm"; measure.source = "description"; measure.event = "E1"; measure.eligible = true;
        evidence.facts = {age, measure};
        for (const auto& [op, value, expected] : std::vector<std::tuple<std::string, double, bool>>{
                 {"gte", 2.4, true}, {"lte", 2.4, true}, {"eq", 2.4, true}, {"gt", 2.4, false},
                 {"lt", 2.4, false}, {"gte", 2.3999, false}, {"gt", 2.4001, true}}) {
            for (auto& clause : standard.document["clauses"])
                if (clause.at("id") == "5.1.4.a")
                    clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                        {"op", "condition"}, {"ageAdjustment", "injury_standard_6_18"},
                        {"predicate", {{"field", "test_measurement"}, {"operator", op}, {"value", 3}, {"unit", "cm"}}}}}};
            evidence.facts[1].number = value;
            if ((checkClause(standard, "5.1.4.a", material, evidence) == true) != expected) {
                std::cerr << "Age-adjusted decimal thresholds must preserve boundary comparisons\n";
                ++failures;
            }
        }
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.1.4.a")
                clause["conditionLogic"]["logic"]["predicate"]["operator"] = "gte";
        evidence.facts[1].number = 2.4;
        const auto decision = confirmModelClause(standard, material, evidence, "5.1.4.a", Json::array(), true);
        if (decision.status != "preliminary" || decision.refs.empty() ||
            !decision.refs.front().at("conditions").front().contains("verifiedRequirement") ||
            std::abs(decision.refs.front().at("conditions").front().at("verifiedRequirement").at("value").get<double>() - 2.4) > 1e-9) {
            std::cerr << "Verified requirements must retain the age-adjusted threshold\n";
            ++failures;
        }
        Fact adultAge = age; adultAge.id = "F3"; adultAge.event = "E2"; adultAge.value = 25;
        adultAge.number = 25; adultAge.evidence = "受伤时年龄25岁";
        Fact adultMeasure = measure; adultMeasure.id = "F4"; adultMeasure.event = "E2";
        adultMeasure.number = 3.2; adultMeasure.evidence = "复测3.2cm";
        evidence.facts = {age, evidence.facts[1], adultAge, adultMeasure};
        const auto firstPath = confirmModelClause(standard, material, evidence, "5.1.4.a", Json::array(), true);
        if (firstPath.status != "preliminary" || firstPath.refs.empty() ||
            firstPath.refs.front().at("conditions").front().at("factIds") != Json::array({"F2"})) {
            std::cerr << "Independent measurements must remain separate proof alternatives\n";
            ++failures;
        }
        evidence.conflicts.push_back({{"factIds", Json::array({"F2", "disputed"})}});
        const auto alternative = confirmModelClause(standard, material, evidence, "5.1.4.a", Json::array(), true);
        if (alternative.status != "preliminary" || alternative.refs.empty() ||
            std::abs(alternative.refs.front().at("conditions").front().at("verifiedRequirement").at("value").get<double>() - 3) > 1e-9) {
            std::cerr << "The selected proof must retain its own age-adjusted threshold\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("左股骨软组织损伤伴右肱骨骨折。左股骨骨裂。")}};
        Material material(sources, "");
        Json facts = Json::array({
            {{"id", "M1"}, {"field", "diagnosis"}, {"value", "左股骨骨折损伤"},
             {"evidence", "左股骨软组织损伤伴右肱骨骨折"}, {"source", "description"}, {"certainty", "reported"}},
            {{"id", "M2"}, {"field", "diagnosis"}, {"value", "左股骨骨折"},
             {"evidence", "左股骨骨裂"}, {"source", "description"}, {"certainty", "reported"}}});
        Json extracted = Json::array({{{"sourceId", "description"}, {"output", {
            {"facts", facts}, {"missingMaterials", Json::array()}, {"conflicts", Json::array()}, {"requiresReview", false}}}}});
        const auto evidence = verify(material, sources, extracted, true, &standard);
        if (evidence.audit.size() != 2 || evidence.audit[0].value("gradeEligible", true) ||
            !evidence.audit[1].value("gradeEligible", false)) {
            std::cerr << "Diagnosis normalization must bind the complete injury to one site\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("左膝骨折。右肩疼痛。")}};
        Material material(sources, "");
        Json facts = Json::array({
            {{"id", "M1"}, {"field", "diagnosis"}, {"value", "颅骨粉碎性骨折"}, {"evidence", "右肩疼痛"},
             {"source", "description"}, {"certainty", "reported"}},
            {{"id", "M2"}, {"field", "diagnosis"}, {"value", "左膝骨折"}, {"evidence", "左膝骨折"},
             {"source", "description"}, {"certainty", "reported"}}});
        Json extracted = Json::array({{{"sourceId", "description"}, {"output", {
            {"facts", facts}, {"missingMaterials", Json::array()}, {"conflicts", Json::array()}, {"requiresReview", false}}}}});
        auto evidence = verify(material, sources, extracted, true, &standard);
        const bool invented = std::any_of(evidence.facts.begin(), evidence.facts.end(), [](const Fact& f) {
            return f.eligible && f.value == "颅骨粉碎性骨折";
        });
        const bool rejected = !evidence.audit.empty() && evidence.audit.front().value("status", "") == "excluded" &&
            evidence.audit.front().value("reasonCode", Json(nullptr)) == "canonicalization_rejected";
        if (invented || !rejected || checkClause(standard, "5.1.3.c", material, evidence) == true) {
            std::cerr << "Rejected model diagnoses must remain audit-only\n";
            ++failures;
        }
    }
    {
        auto standard = catalog("disability");
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.6.2.2")
                clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                    {"op", "condition"}, {"sourceText", "宽度达0.3cm"}, {"conditionText", "面部中心区条状瘢痕宽度达0.3cm"},
                    {"predicate", {{"field", "facial_scar_width_cm"}, {"operator", "gte"}, {"value", 0.3},
                        {"unit", "cm"}, {"evidenceGroups", Json::array({Json::array({"面部中心区"}),
                            Json::array({"条状瘢痕"}), Json::array({"宽度"})})}}}}}};
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"面部中心区条状瘢痕宽度0.4cm", true}, {"面部中心区条状瘢痕长0.4cm宽度未测", false}}) {
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            Evidence evidence;
            Fact f{};
            f.id = "F1"; f.field = "measurement"; f.evidence = quote; f.source = "description";
            f.event = "E1"; f.number = 0.4; f.unit = "cm"; f.eligible = true; f.certainty = "reported";
            evidence.facts = {f};
            const bool actual = checkClause(standard, "5.6.2.2", material, evidence) == true;
            if (actual != expected) {
                std::cerr << "A length cannot establish scar width: expected " << expected << " got " << actual << "\n";
                ++failures;
            }
        }
    }
    {
        const Json groups = Json::array({Json::array({"颈部"}), Json::array({"创口"})});
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"颈部擦伤4cm、右手创口4cm", false}, {"颈部创口4cm、右手擦伤4cm", true},
                 {"颈部擦伤4cm、右手创口5cm", false}}) {
            Fact fact{};
            fact.evidence = quote; fact.number = 4; fact.unit = "cm";
            if (woundMatchesPredicate(fact, groups) != expected) {
                std::cerr << "Wound measurements must bind site and lesion in one local observation\n";
                ++failures;
            }
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [quote, expectedTotal] : std::vector<std::pair<std::string, double>>{
                 {"头皮两处创口各长4cm。", 8}, {"头皮两处创口各长3cm。", 6},
                 {"头皮两处创口长4cm。", 0}}) {
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            auto evidence = verify(material, sources, Json::array(), true, &standard);
            bool total = false;
            for (const auto& fact : evidence.facts)
                if (fact.field == "aggregate_wound_length_cm" && fact.number && *fact.number == expectedTotal &&
                    fact.aggregateRegion == "scalp" && scalpParentsSupportTotal(fact, evidence.facts))
                    total = true;
            const auto clause = checkClause(standard, "5.1.4.a", material, evidence);
            if ((expectedTotal == 8 && clause != true) || (expectedTotal != 8 && clause == true)) {
                std::cerr << "Per-wound totals must reach only the supported threshold\n";
                ++failures;
            }
            if ((expectedTotal > 0 && !total) || (expectedTotal == 0 && std::any_of(evidence.facts.begin(), evidence.facts.end(),
                [](const Fact& f) { return f.field == "aggregate_wound_length_cm" && f.number && *f.number >= 8; }))) {
                std::cerr << "Only explicit per-wound lengths may be multiplied\n";
                ++failures;
            }
        }
    }
    {
        std::vector<Source> sources{{"description", normalize("左膝活动受限。左膝活动正常。右膝活动正常。")}};
        Material material(sources, "");
        Evidence evidence;
        Json candidates = Json::array({{{"clauseId", "C"}, {"logic", {
            {"conditionId", "C:0"}, {"state", "semantic_pending"}}}}});
        Json unknown = {{"conditionId", "C:0"}, {"status", "unknown"}, {"quote", ""},
                        {"passageId", ""}, {"factIds", Json::array()}, {"relation", "unknown"}, {"rationale", ""}};
        Json supported = {{"conditionId", "C:0"}, {"status", "satisfied"}, {"quote", "左膝活动受限"},
                          {"passageId", material.passages.front().id()}, {"factIds", Json::array()},
                          {"relation", "direct"}, {"rationale", "原文记载"}};
        Json opposed = supported;
        opposed["status"] = "contradicted"; opposed["relation"] = "contradiction";
        for (const auto& checks : {Json::array({unknown, supported}), Json::array({supported, unknown})}) {
            const auto selected = selectUnresolvedChecks(candidates, "C", checks, material, evidence);
            if (selected.size() != 1 || selected.front().at("status") != "satisfied") {
                std::cerr << "Unknown checks must not override grounded verdicts\n";
                ++failures;
            }
        }
        if (selectUnresolvedChecks(candidates, "C", Json::array({supported, opposed}), material, evidence).size() != 2) {
            std::cerr << "Opposing verdicts must remain unresolved\n";
            ++failures;
        }
        Json negativeA = opposed, negativeB = opposed;
        negativeA["quote"] = "左膝活动正常";
        negativeB["quote"] = "右膝活动正常";
        for (const auto& passage : material.passages) {
            if (passage.text.find("左膝活动正常") != std::string::npos) negativeA["passageId"] = passage.id();
            if (passage.text.find("右膝活动正常") != std::string::npos) negativeB["passageId"] = passage.id();
        }
        if (selectUnresolvedChecks(candidates, "C", Json::array({negativeA, negativeB}), material, evidence).size() != 2) {
            std::cerr << "Independent counterevidence must survive condition selection\n";
            ++failures;
        }
        Json alternatives = Json::array({{{"clauseId", "C"}, {"logic", {
            {"op", "any"}, {"children", Json::array({
                {{"conditionId", "C:0"}, {"state", "satisfied"}},
                {{"conditionId", "C:1"}, {"state", "semantic_pending"}}})}}}}});
        const auto retained = selectUnresolvedChecks(alternatives, "C", Json::array({supported}), material, evidence);
        if (retained.size() != 1 || retained.front().at("conditionId") != "C:0") {
            std::cerr << "Grounded alternative citations must reach condition rebinding\n";
            ++failures;
        }
        supported["relation"] = "unknown";
        if (!selectUnresolvedChecks(alternatives, "C", Json::array({supported}), material, evidence).empty()) {
            std::cerr << "Ungrounded alternative citations must not be retained\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("咽部损伤。")}};
        Material material(sources, "");
        Evidence evidence;
        auto decision = confirmModelClause(standard, material, evidence, "5.5.2.e", Json::array(), true);
        const auto trace = decision.diagnostics.value("conditionValidation", Json::array());
        if (std::none_of(trace.begin(), trace.end(), [](const Json& item) {
                return item.value("reason", std::string{}) == "condition_evidence_incomplete";
            })) {
            std::cerr << "Unresolved proposals must expose a review reason\n";
            ++failures;
        }
    }
    {
        auto standard = catalog("injury");
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.9.2.l")
                clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                    {"op", "all"}, {"children", Json::array({
                        Json{{"op", "condition"}, {"conditionText", "股骨骨折"}, {"sourceText", "股骨骨折"}, {"factMatch", {{"field", "clinical_finding"}, {"values", Json::array({"股骨骨折"})}}}},
                        Json{{"op", "condition"}, {"conditionText", "右股骨骨折"}, {"sourceText", "右股骨骨折"}, {"factMatch", {{"field", "clinical_finding"}, {"values", Json::array({"右股骨骨折"})}}}}
                    })}}}};
        Material material(std::vector<Source>{{"description", normalize("右股骨骨折。")}}, "");
        Evidence evidence;
        Json checks = Json::array({{{"conditionId", "5.9.2.l:0"}, {"status", "satisfied"},
            {"relation", "direct"}, {"quote", "右股骨骨折"}, {"passageId", material.passages.front().id()},
            {"factIds", Json::array()}, {"rationale", "原文记载右股骨骨折"}}});
        if (confirmModelClause(standard, material, evidence, "5.9.2.l", checks, true).status != "preliminary") {
            std::cerr << "One explicit finding must support compatible conditions\n";
            ++failures;
        }
    }
    {
        auto standard = catalog("injury");
        Json leaf = {{"op", "condition"}, {"sourceText", "右股骨骨折"}, {"conditionText", "右股骨骨折"},
                     {"factMatch", {{"field", "diagnosis"}, {"values", Json::array({"右股骨骨折"})}}}};
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.9.2.l" || clause.at("id") == "5.9.3.e")
                clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", leaf}};
        Json checks = Json::array({{{"conditionId", "5.9.2.l:0"}, {"status", "satisfied"},
            {"relation", "direct"}, {"quote", "右股骨骨折"}, {"passageId", "description@0"},
            {"factIds", Json::array({"F1"})}}});
        auto reused = reusableConditionChecks(standard, "5.9.2.l", "5.9.3.e", checks);
        if (reused.size() != 1 || reused[0].at("conditionId") != "5.9.3.e:0" ||
            !reused[0].at("factIds").empty()) {
            std::cerr << "Identical conditions must retain source witnesses for revalidation\n";
            ++failures;
        }
        auto invalid = checks;
        invalid[0]["relation"] = "unknown";
        if (!reusableConditionChecks(standard, "5.9.2.l", "5.9.3.e", invalid).empty()) {
            std::cerr << "Unknown relations cannot be reused as proof\n";
            ++failures;
        }
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.9.3.e")
                clause["conditionLogic"]["logic"]["sourceText"] = "股骨骨折";
        const auto equivalent = reusableConditionChecks(standard, "5.9.2.l", "5.9.3.e", checks);
        Material material(std::vector<Source>{{"description", normalize("右股骨骨折。")}}, "");
        Evidence evidence;
        const auto validated = confirmModelClause(standard, material, evidence, "5.9.3.e", equivalent, true);
        if (equivalent.size() != 1 || validated.status != "preliminary") {
            std::cerr << "Identical complete conditions must revalidate across source fragments\n";
            ++failures;
        }
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.9.3.e")
                clause["conditionLogic"]["logic"]["sourceText"] = "左股骨骨折";
        if (!reusableConditionChecks(standard, "5.9.2.l", "5.9.3.e", checks).empty()) {
            std::cerr << "An incompatible source qualifier cannot be ignored\n";
            ++failures;
        }
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.9.3.e") {
                auto& target = clause["conditionLogic"]["logic"];
                target["sourceText"] = "股骨骨折";
                target["conditionText"] = "股骨骨折";
                target["factMatch"]["values"] = Json::array({"股骨骨折"});
            }
        const auto broader = reusableConditionChecks(standard, "5.9.2.l", "5.9.3.e", checks);
        Evidence broaderEvidence;
        const auto broaderProof = confirmModelClause(standard, material, broaderEvidence, "5.9.3.e", broader, true);
        if (broader.size() != 1 || broaderProof.status != "preliminary") {
            std::cerr << "A specific finding must revalidate a compatible broader condition\n";
            ++failures;
        }
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.9.3.e") {
                clause["conditionLogic"]["logic"]["sourceText"] = "左股骨骨折";
                clause["conditionLogic"]["logic"]["conditionText"] = "左股骨骨折";
                clause["conditionLogic"]["logic"]["factMatch"]["values"] = Json::array({"左股骨骨折"});
            }
        if (!reusableConditionChecks(standard, "5.9.2.l", "5.9.3.e", checks).empty()) {
            std::cerr << "Different conditions cannot inherit a proof\n";
            ++failures;
        }
    }
    {
        Evidence current, saved;
        Fact fact{};
        fact.id = "F1"; fact.source = "description"; fact.event = "E1";
        fact.injuryEntity = "I1"; fact.evidence = "右股骨骨折"; fact.field = "diagnosis";
        current.facts.push_back(fact);
        current.conflicts = Json::array({{{"factIds", Json::array({"F1"})}}});
        saved.facts.push_back(fact);
        Fact other = fact;
        other.id = "F2"; other.injuryEntity = "I2";
        saved.facts.push_back(other);
        Json first = Json::array({{{"factIds", Json::array({"F1"})}}});
        Json second = Json::array({{{"factIds", Json::array({"F2"})}}});
        Json reference = {{"conditions", first}, {"proofAlternatives", Json::array({second})}};
        if (allProofPathsDisputed(current, saved, reference)) {
            std::cerr << "An independent alternative must survive a scoped conflict\n";
            ++failures;
        }
        if (reference.at("conditions") != second || reference.contains("proofAlternatives")) {
            std::cerr << "A valid alternative must replace the disputed primary path\n";
            ++failures;
        }
        reference["conditions"] = first;
        reference["proofAlternatives"] = Json::array();
        if (!allProofPathsDisputed(current, saved, reference)) {
            std::cerr << "A disputed sole witness must be revoked\n";
            ++failures;
        }
        reference["conditions"] = second;
        if (allProofPathsDisputed(current, saved, reference)) {
            std::cerr << "A different injury must not be revoked\n";
            ++failures;
        }
        Evidence unbound, unboundSaved;
        Fact single = fact;
        single.injuryEntity.clear();
        unbound.facts.push_back(single);
        unboundSaved.facts.push_back(single);
        unbound.conflicts = Json::array({{{"factIds", Json::array({"F1"})}}});
        Json singleRef = {{"conditions", first}};
        if (!allProofPathsDisputed(unbound, unboundSaved, singleRef)) {
            std::cerr << "A uniquely identified source injury can be disputed without an entity ID\n";
            ++failures;
        }
        single.evidence += "，左肋骨骨折";
        unbound.facts.front() = single;
        unboundSaved.facts.front() = single;
        singleRef = {{"conditions", first}};
        if (allProofPathsDisputed(unbound, unboundSaved, singleRef)) {
            std::cerr << "An ambiguous multi-injury quotation must not revoke a specific proof\n";
            ++failures;
        }
    }
    {
        const Strings order{"重伤一级", "重伤二级", "轻伤一级", "轻伤二级", "轻微伤"};
        if (gradeSelectionConsistent(order, "重伤一级", {"轻伤二级"}) ||
            gradeSelectionConsistent(order, "轻微伤", {"轻伤二级", "轻微伤"}) ||
            !gradeSelectionConsistent(order, "轻伤二级", {"轻伤二级", "轻微伤"}) ||
            gradeSelectionConsistent(order, "未知", {"轻微伤"})) {
            std::cerr << "Global selection must agree with verified grade ordering\n";
            ++failures;
        }
    }
    {
        for (const auto& [description, certainty, expected] :
             std::vector<std::tuple<std::string, std::string, bool>>{
                 {"检查见左膝骨折。", "unknown", true}, {"未见左膝骨折。", "unknown", false},
                 {"考虑左膝骨折。", "unknown", false}, {"父亲左膝骨折。", "unknown", false},
                 {"若发现左膝骨折。", "unknown", false}, {"左膝骨折。", "conflicted", false}}) {
            std::vector<Source> sources{{"description", normalize(description)}};
            Material material(sources, "");
            Json raw = {{"id", "R1"}, {"field", "diagnosis"}, {"value", "左膝骨折"},
                        {"certainty", certainty}, {"source", "description"}, {"evidence", "左膝骨折"}};
            Json extraction = Json::array({{{"sourceId", "description"}, {"output", {
                {"facts", Json::array({raw})}, {"missingMaterials", Json::array()},
                {"conflicts", Json::array()}, {"requiresReview", false}}}}});
            const auto evidence = verify(material, sources, extraction, true);
            const bool reported = std::any_of(evidence.facts.begin(), evidence.facts.end(), [](const Fact& f) {
                return f.eligible && std::find(f.sourceFactIds.begin(), f.sourceFactIds.end(), "R1") != f.sourceFactIds.end();
            });
            if (reported != expected) {
                std::cerr << "Literal source assertions must retain polarity and subject\n";
                ++failures;
            }
        }
    }
    {
        Evidence evidence;
        auto finding = [](const std::string& id, const std::string& field, const std::string& text, int start) {
            Fact f{};
            f.id = id; f.field = field; f.value = text; f.evidence = text; f.source = "description";
            f.eligible = true; f.certainty = "reported";
            f.refs = Json::array({{{"normalizedStart", start}}});
            return f;
        };
        evidence.facts = {finding("F1", "diagnosis", "颅骨粉碎性骨折", 0),
                          finding("F2", "clinical_finding", "颅骨粉碎性骨折", 0),
                          finding("F3", "diagnosis", "股骨粉碎性骨折", 12),
                          finding("F4", "clinical_finding", "颅骨骨折伴股骨骨折", 30)};
        auto wound = finding("F5", "wound_length_cm", "左腕掌侧挫裂伤长8cm", 50);
        wound.number = 8; wound.unit = "cm"; wound.value = 8;
        evidence.facts.push_back(wound);
        auto diagnosis = finding("F6", "diagnosis", "左腕掌侧挫裂伤", 50);
        diagnosis.evidence = wound.evidence;
        evidence.facts.push_back(diagnosis);
        auto cross = evidence;
        cross.facts[4].event = "E1";
        cross.facts[5].event = "E1";
        cross.facts[4].evidence = "左腕掌侧斜行挫裂伤长8cm";
        cross.facts[5].evidence = cross.facts[4].evidence;
        cross.facts[5].value = "左腕掌侧斜行挫裂伤";
        auto report = finding("F7", "imaging_finding", "左腕掌侧斜行挫裂伤", 100);
        report.source = "image-1"; report.event = "E1";
        cross.facts.push_back(report);
        auto differentEvent = cross;
        differentEvent.facts.back().event = "E2";
        mergeClinicalFindings(cross);
        mergeClinicalFindings(differentEvent);
        auto linked = [](const Evidence& e, const std::string& a, const std::string& b) {
            std::string first, second;
            for (const auto& f : e.facts) {
                if (f.id == a) first = f.injuryEntity;
                if (f.id == b) second = f.injuryEntity;
            }
            return !first.empty() && first == second;
        };
        if (!linked(cross, "F6", "F7") || linked(differentEvent, "F6", "F7")) {
            std::cerr << "Cross-report injuries require the same established event and signature\n";
            ++failures;
        }
        Evidence variants;
        auto first = finding("F8", "diagnosis", "左颞骨粉碎性骨折", 0);
        first.event = "E1";
        auto second = finding("F9", "imaging_finding", "左颞骨粉碎性骨裂", 10);
        second.source = "image-1"; second.event = "E1";
        variants.facts = {first, second};
        auto differentType = variants;
        differentType.facts[1].value = "左颞骨凹陷性骨裂";
        differentType.facts[1].evidence = "左颞骨凹陷性骨裂";
        mergeClinicalFindings(variants);
        mergeClinicalFindings(differentType);
        if (!linked(variants, "F8", "F9") || linked(differentType, "F8", "F9")) {
            std::cerr << "Injury synonyms must retain diagnostic qualifiers\n";
            ++failures;
        }
        Evidence generic;
        auto genericFirst = finding("F10", "diagnosis", "左股骨骨折", 0);
        genericFirst.event = "E1";
        auto genericSecond = finding("F11", "imaging_finding", "左股骨骨折", 10);
        genericSecond.source = "image-1"; genericSecond.event = "E1";
        generic.facts = {genericFirst, genericSecond};
        mergeClinicalFindings(generic);
        if (linked(generic, "F10", "F11")) {
            std::cerr << "A generic site and injury type cannot identify the same injury\n";
            ++failures;
        }
        mergeClinicalFindings(evidence);
        const auto entity = [&](const std::string& id) {
            auto f = std::find_if(evidence.facts.begin(), evidence.facts.end(), [&](const Fact& x) { return x.id == id; });
            return f == evidence.facts.end() ? std::string{} : f->injuryEntity;
        };
        if (entity("F1").empty() || entity("F1") != entity("F2") || entity("F3").empty() ||
            entity("F1") == entity("F3") || !entity("F4").empty() || entity("F5").empty() ||
            entity("F5") == entity("F1") || entity("F5") != entity("F6")) {
            std::cerr << "Injury entities must use explicit, distinct source occurrences\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("disability");
        std::vector<Source> sources{{"description", normalize("左眼睑严重畸形。左眼盲目3级。右眼盲目3级。")}};
        Material material(sources, "");
        Evidence evidence;
        for (size_t i = 0; i < material.passages.size(); ++i) {
            Fact f{};
            f.id = "F" + std::to_string(i + 1); f.field = "clinical_finding";
            f.evidence = material.passages[i].text; f.value = f.evidence; f.source = "description";
            f.event = "E1"; f.eligible = true; f.certainty = "reported";
            f.injuryEntity = "I" + std::to_string(i + 1);
            f.refs = Json::array({{{"passageId", material.passages[i].id()}}});
            evidence.facts.push_back(f);
        }
        auto check = [&](size_t eye) {
            Json checks = Json::array();
            for (const auto& [condition, passage] : std::vector<std::pair<std::string, size_t>>{
                     {"5.7.2.8:0", 0}, {"5.7.2.8:3", eye}})
                checks.push_back({{"conditionId", condition}, {"status", "satisfied"},
                    {"passageId", material.passages[passage].id()}, {"quote", material.passages[passage].text},
                    {"factIds", Json::array({evidence.facts[passage].id})}, {"rationale", "核对同眼"},
                    {"relation", "synonym"}});
            auto trial = evidence;
            auto decision = confirmModelClause(standard, material, trial, "5.7.2.8", checks, true);
            if (eye == 1 && decision.status != "preliminary")
                std::cerr << decision.diagnostics.dump() << '\n';
            return decision.status == "preliminary";
        };
        if (!check(1) || check(2)) {
            std::cerr << "Explicit same-organ relations must retain laterality\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("既往左膝骨折。此次右膝挫伤。")}};
        Material material(sources, "");
        Json output = {{"facts", Json::array({{{"id", "F1"}, {"field", "diagnosis"},
            {"value", "左膝骨折"}, {"certainty", "reported"}, {"source", "description"},
            {"evidence", "右膝挫伤。"}}})}, {"missingMaterials", Json::array()},
            {"conflicts", Json::array()}, {"requiresReview", false}};
        auto evidence = verify(material, sources, Json::array({{{"sourceId", "description"}, {"output", output}}}), true);
        if (std::any_of(evidence.facts.begin(), evidence.facts.end(), [](const Fact& f) {
                return f.eligible && f.field == "diagnosis" && f.value == "左膝骨折";
            })) {
            std::cerr << "An extracted diagnosis cannot borrow a different passage's quotation\n";
            ++failures;
        }
    }
    {
        Evidence evidence;
        Fact diagnosis{};
        diagnosis.id = "F1"; diagnosis.event = "E1"; diagnosis.injuryEntity = "I1";
        diagnosis.eligible = true; diagnosis.evidence = "左膝骨折";
        diagnosis.refs = Json::array({{{"passageId", "description@0"}}});
        Fact examination = diagnosis;
        examination.id = "F2"; examination.evidence = "左膝骨折后活动受限";
        examination.refs = Json::array({{{"passageId", "image-1@0"}}});
        evidence.facts = {diagnosis, examination};
        if (linkedFactForPassage(evidence, "F1", "description@0", "右眼挫伤")) {
            std::cerr << "A shared passage cannot support an unrelated quotation\n";
            ++failures;
        }
        if (!linkedFactForPassage(evidence, "F1", "image-1@0", "左膝骨折后活动受限")) {
            std::cerr << "A linked injury may reference another report\n";
            ++failures;
        }
        evidence.facts[1].injuryEntity = "I2";
        if (linkedFactForPassage(evidence, "F1", "image-1@0", "左膝骨折后活动受限")) {
            std::cerr << "Different injuries cannot link report evidence\n";
            ++failures;
        }
        evidence.facts[1].injuryEntity = "I1";
        evidence.facts[1].event = "E2";
        if (linkedFactForPassage(evidence, "F1", "image-1@0", "左膝骨折后活动受限")) {
            std::cerr << "Different events cannot link report evidence\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("左侧肋骨骨折共两处。右股骨骨折共两处。")}};
        Material material(sources, "");
        Evidence evidence;
        Fact rib{};
        rib.id = "F1"; rib.field = "injury_type"; rib.value = "rib_fracture";
        rib.evidence = "左侧肋骨骨折"; rib.source = "description"; rib.event = "E1";
        rib.certainty = "reported"; rib.eligible = true;
        Fact count = rib;
        count.id = "F2"; count.field = "fracture_site_count"; count.value = 2;
        count.number = 2; count.unit = "处"; count.evidence = "右股骨骨折共两处";
        evidence.facts = {rib, count};
        if (checkClause(standard, "5.6.4.b", material, evidence) == true) {
            std::cerr << "An event alone cannot link a rib fracture to another injury's count\n";
            ++failures;
        }
        evidence.facts[0].evidence = "左侧肋骨骨折共两处";
        evidence.facts[1].evidence = evidence.facts[0].evidence;
        if (checkClause(standard, "5.6.4.b", material, evidence) != true) {
            std::cerr << "A count in the same fracture statement must remain usable\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [quote, ribs, enough] : std::vector<std::tuple<std::string, int, bool>>{
                 {"左第3、4肋骨骨折", 2, true}, {"左第3肋骨骨折", 1, false}}) {
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            Evidence evidence;
            Fact injury{};
            injury.id = "F1"; injury.field = "injury_type"; injury.value = "rib_fracture";
            injury.evidence = quote; injury.source = "description"; injury.event = "E1";
            injury.certainty = "reported"; injury.eligible = true;
            Fact count = injury;
            count.id = "F2"; count.field = "fractured_rib_count"; count.value = ribs;
            count.number = ribs; count.unit = "根";
            evidence.facts = {injury, count};
            const auto result = checkClause(standard, "5.6.4.b", material, evidence);
            if ((result == true) != enough || (!enough && result == false)) {
                std::cerr << "Distinct ribs give a lower bound on fracture sites\n";
                ++failures;
            }
        }
    }
    {
        const auto& standard = catalog("disability");
        std::vector<Source> sources{{"description", normalize("本次双下肢长度相差8cm。")}};
        Material material(sources, "");
        Evidence evidence;
        const auto decision = confirmModelClause(standard, material, evidence, "5.7.6.1", Json::array(), true);
        if (decision.status == "preliminary" || decision.diagnostics.contains("targetedMeasurements")) {
            std::cerr << "A measurement alone cannot establish injury causation\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"颌下腺", false}, {"颌下腺肿大", false}, {"颌下腺周围软组织挫伤", false},
                 {"颌下腺实质性损伤", true}, {"颌下腺破裂", true}}) {
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            Evidence evidence;
            Json checks = Json::array({{{"conditionId", "5.2.4.r:1"}, {"status", "satisfied"},
                {"relation", "subtype"}, {"quote", quote}, {"passageId", material.passages.front().id()},
                {"factIds", Json::array()}, {"rationale", "组织损伤关系"}}});
            const bool accepted = confirmModelClause(standard, material, evidence, "5.2.4.r", checks, true).status == "preliminary";
            if (accepted != expected) {
                std::cerr << "An organ mention cannot establish parenchymal injury\n";
                ++failures;
            }
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"面部瘢痕长1.6cm，另一处瘢痕长5.2cm。", false},
                 {"面部瘢痕长5.2cm。", true}}) {
            Material material(std::vector<Source>{{"description", normalize(quote)}}, "");
            Evidence evidence;
            const auto decision = confirmModelClause(standard, material, evidence, "5.2.4.a", Json::array(), true);
            if ((decision.status == "preliminary") != expected) {
                std::cerr << "A different wound must not inherit the first wound's site\n";
                ++failures;
            }
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"颈部划伤长6cm。", true}, {"颈部检查，划伤6cm。", false},
                 {"颈部检查，前臂划伤6cm。", false}}) {
            Material material(std::vector<Source>{{"description", normalize(quote)}}, "");
            Evidence evidence;
            const auto decision = confirmModelClause(standard, material, evidence, "5.5.5.d", Json::array(), true);
            if ((decision.status == "preliminary") != expected) {
                std::cerr << "A measurement must belong to the same anatomical finding\n";
                ++failures;
            }
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"颈部擦伤面积5cm2。", true}, {"颈部擦伤面积3cm2。", false},
                 {"未见颈部擦伤面积5cm2。", false}, {"前臂擦伤面积5cm2。", false},
                 {"颈部擦伤面积5cm2。颈部擦伤面积3cm2。", false}}) {
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            Evidence evidence;
            const auto decision = confirmModelClause(standard, material, evidence, "5.5.5.b", Json::array(), true);
            if ((decision.status == "preliminary") != expected) {
                std::cerr << "Targeted measurement recovery must be unique and scoped\n";
                ++failures;
            }
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"肋骨骨折共四处", true}, {"肋骨骨折共一处", false}, {"肋骨骨折约四处", false}}) {
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            Evidence evidence;
            Json checks = Json::array();
            for (const auto* id : {"5.6.4.b:0", "5.6.4.b:1"})
                checks.push_back({{"status", "satisfied"}, {"quote", quote}, {"conditionId", id},
                    {"passageId", material.passages.front().id()}, {"factIds", Json::array()},
                    {"rationale", "骨折及处数"}, {"relation", "synonym"}});
            if ((confirmModelClause(standard, material, evidence, "5.6.4.b", checks, true).status == "preliminary") != expected) {
                std::cerr << "Explicit fracture counts must be verified before grading\n";
                ++failures;
            }
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("左侧肋骨骨折。")}};
        Material material(sources, "");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        auto initial = confirmModelClause(standard, material, evidence, "5.6.5.a", Json::array(), true);
        if (initial.status != "preliminary" || initial.refs.empty()) {
            std::cerr << "Conflict test requires a verified initial condition\n";
            ++failures;
        } else {
            const auto id = initial.refs.front().at("conditions").front().at("factIds").front();
            evidence.conflicts.push_back({{"factIds", Json::array({id, "F-disputed"})}, {"reason", "原文冲突"}});
            if (confirmModelClause(standard, material, evidence, "5.6.5.a", Json::array(), true).status == "preliminary") {
                std::cerr << "A disputed supporting fact cannot establish a grade\n";
                ++failures;
            }
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"左侧第2前肋骨折", false}, {"腰椎骨折", true}}) {
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            Evidence evidence;
            Json checks = Json::array({{{"status", "satisfied"}, {"quote", quote},
                {"conditionId", "5.9.4.d:0"}, {"passageId", material.passages.front().id()},
                {"factIds", Json::array()}, {"rationale", "核对骨折部位"}, {"relation", "synonym"}}});
            if ((confirmModelClause(standard, material, evidence, "5.9.4.d", checks, true).status == "preliminary") != expected) {
                std::cerr << "Fracture evidence must establish the required anatomical site\n";
                ++failures;
            }
        }
    }
    {
        std::vector<Source> sources{{"description", normalize("血压128/90mmHg，体温36.9°C。右前臂创口长2cm。")}};
        Material material(sources, "");
        auto evidence = verify(material, sources, Json::array(), true);
        for (const auto& fact : evidence.facts)
            if (fact.field == "measurement" && (contains(fact.evidence, "mmHg") || contains(fact.evidence, "°C"))) {
                std::cerr << "Vital signs must not be interpreted as anatomical measurements\n";
                ++failures;
                break;
            }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("右膝皮肤挫伤。")}};
        Material material(sources, "");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        Strings ids;
        auto candidates = evidenceCandidates(standard, material, evidence, ids);
        if (std::find(ids.begin(), ids.end(), "5.11.4.a") == ids.end() ||
            checkClause(standard, "5.11.4.a", material, evidence) == true) {
            std::cerr << "A finding should retrieve its pending measurement without proving the threshold\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize(
            "外伤后胸痛3小时。2年前因跌倒致右侧肋骨骨折。此次左胸肋骨骨折。")}};
        Material material(sources, "");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        const bool current = std::any_of(evidence.facts.begin(), evidence.facts.end(), [](const Fact& f) {
            return f.field == "injury_type" && contains(f.evidence, "此次左胸") && !contains(f.evidence, "2年前");
        });
        const bool oldAsCurrent = std::any_of(evidence.facts.begin(), evidence.facts.end(), [](const Fact& f) {
            return f.field == "injury_type" && contains(f.evidence, "2年前");
        });
        if (!current || oldAsCurrent) {
            std::cerr << "Repeated findings must retain their own occurrence and event\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"右胫骨两处骨折", true}, {"右胫骨一处骨折", false}, {"肋骨两处骨折", false}}) {
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            Evidence evidence;
            Json checks = Json::array({{{"status", "satisfied"}, {"quote", quote},
                {"conditionId", "5.9.3.e:1"}, {"passageId", material.passages.front().id()},
                {"factIds", Json::array()}, {"rationale", "骨折处数"}, {"relation", "synonym"}}});
            const bool accepted = confirmModelClause(standard, material, evidence, "5.9.3.e", checks, true).status == "preliminary";
            if (accepted != expected) {
                std::cerr << "Explicit count threshold must be checked against the quotation\n";
                ++failures;
            }
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("外伤后胸痛3小时。2年前因跌倒致右侧肋骨骨折。")}};
        Material material(sources, "");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        if (checkClause(standard, "5.6.5.a", material, evidence) == true ||
            std::none_of(evidence.facts.begin(), evidence.facts.end(), [](const Fact& f) { return f.field == "prior_injury"; })) {
            std::cerr << "An earlier injury must not establish the acute injury clause\n";
            ++failures;
        }
    }
    const auto check = [&](const std::string& type, const std::string& text, const std::string& clause, bool expected) {
        const auto& standard = catalog(type);
        std::vector<Source> sources{{"description", normalize(text)}};
        Material material(sources, "");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        auto result = checkClause(standard, clause, material, evidence);
        if ((result == true) != expected) {
            std::cerr << "Condition check failed: " << clause << '\n';
            ++failures;
        }
    };
    check("disability", "本次外伤后检查明确双眼盲目3级。", "5.4.2.4", true);
    check("disability", "本次外伤后检查未见双眼盲目3级。", "5.4.2.4", false);
    check("disability", "本次外伤后疑似双眼盲目3级。", "5.4.2.4", false);
    check("disability", "既往双眼盲目3级，本次外伤后视力检查正常。", "5.4.2.4", false);
    check("disability", "本次外伤后双耳听力障碍≥81dBHL。", "5.5.2.6", true);
    check("disability", "本次外伤后双耳听力障碍≥81dBHL。", "5.4.2.6", false);
    check("injury", "本次外伤后检查明确外伤性脑脓肿。", "5.1.2.j", true);
    check("injury", "本次外伤后检查未见外伤性脑脓肿。", "5.1.2.j", false);
    check("injury", "本次外伤后疑似外伤性脑脓肿。", "5.1.2.j", false);
    check("injury", "本次检查无外伤性脑脓肿。", "5.1.2.j", false);
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("本次病历未记载外伤性脑脓肿。")}};
        Material material(sources, "");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        if (checkClause(standard, "5.1.2.j", material, evidence).has_value()) {
            std::cerr << "Missing documentation must remain unknown, not a clinical exclusion\n";
            ++failures;
        }
    }
    check("injury", "本次检查左眼球钝挫伤。", "5.2.5.e", true);
    check("injury", "本次检查左下睑下方至左唇角见瘢痕，长6.8cm。", "5.2.3.a", true);
    check("injury", "本次检查腹部见长13.7cm的手术创口。", "5.11.3.b", false);
    check("injury", "本次检查腹部见外伤创口，长13.7cm。", "5.11.3.b", true);
    check("disability", "本次检查无双眼盲目3级。", "5.4.2.4", false);
    const auto semantic = [&](const std::string& text, bool expected) {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize(text)}};
        Material material(sources, "");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        auto checks = Json::array({{{"index", size_t(0)}, {"status", "satisfied"}, {"quote", "创伤性脑脓肿"}}});
        auto decision = confirmModelClause(standard, material, evidence, "5.1.2.j", checks);
        if ((decision.status == "preliminary") != expected) {
            std::cerr << "Semantic evidence check failed\n";
            ++failures;
        }
    };
    // A source-grounded medical paraphrase may have no shared clinical bigram.
    const auto paraphrase = [&]() {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("本次外伤致脑实质感染形成脓腔。")}};
        Material material(sources, "");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        auto checks = Json::array({{{"status", "satisfied"}, {"quote", "脑实质感染形成脓腔"},
                                   {"conditionId", "5.1.2.j:0"}, {"passageId", material.passages.front().id()},
                                   {"factIds", Json::array()}, {"rationale", "模型判定该描述支持条件"},
                                   {"relation", "synonym"}}});
        const bool unverified = confirmModelClause(standard, material, evidence, "5.1.2.j", checks, true).status != "preliminary";
        checks[0]["passageId"] = "description@999";
        const bool rejected = confirmModelClause(standard, material, evidence, "5.1.2.j", checks, true).status != "preliminary";
        std::vector<Source> ambiguousSources{{"description", normalize("本次外伤致颅内感染形成脓腔。")}};
        Material ambiguous(ambiguousSources, "");
        auto ambiguousEvidence = verify(ambiguous, ambiguousSources, Json::array(), true, &standard);
        checks[0]["quote"] = "颅内感染形成脓腔";
        checks[0]["passageId"] = ambiguous.passages.front().id();
        const bool ambiguousRejected = confirmModelClause(standard, ambiguous, ambiguousEvidence, "5.1.2.j", checks, true).status != "preliminary";
        return unverified && rejected && ambiguousRejected;
    };
    if (!paraphrase()) {
        std::cerr << "Unverified medical paraphrases must remain unknown\n";
        ++failures;
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("外伤后检查左耳鼓膜穿孔。")}};
        Material material(sources, "");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        auto checks = Json::array({{{"status", "satisfied"}, {"quote", "左耳鼓膜穿孔"},
            {"conditionId", "5.3.5.a:0"}, {"passageId", material.passages.front().id()},
            {"factIds", Json::array()}, {"rationale", "外伤后发现"}, {"relation", "synonym"}}});
        if (confirmModelClause(standard, material, evidence, "5.3.5.a", checks, true).status == "preliminary") {
            std::cerr << "Temporal sequence must not establish traumatic causation\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        auto hearingThreshold = [&](const std::string& text) {
            std::vector<Source> sources{{"description", normalize(text)}};
            Material material(sources, "");
            auto evidence = verify(material, sources, Json::array(), true, &standard);
            auto checks = Json::array({{{"status", "satisfied"}, {"quote", material.passages.front().text},
                {"conditionId", "5.3.4.c:0"}, {"passageId", material.passages.front().id()},
                {"factIds", Json::array()}, {"rationale", "单耳听力阈值"}, {"relation", "synonym"}}});
            return confirmModelClause(standard, material, evidence, "5.3.4.c", checks, true).status == "preliminary";
        };
        if (!hearingThreshold("左耳听力障碍(45dBHL)。") || hearingThreshold("左耳听力障碍(35dBHL)。") ||
            hearingThreshold("左耳听力障碍(约45dBHL)。") || hearingThreshold("左耳听力障碍(35～45dBHL)。") ||
            hearingThreshold("左耳听力阈值45dBHL。")) {
            std::cerr << "Textual numeric thresholds must be checked against source measurements\n";
            ++failures;
        }
    }
    {
        std::vector<Source> sources{{"description", normalize("右股骨骨折导致右膝关节功能障碍。")}};
        Material material(sources, "");
        Evidence evidence;
        Fact cause{};
        cause.id = "F1"; cause.field = "diagnosis"; cause.source = "description";
        cause.evidence = "右股骨骨折"; cause.eligible = true;
        cause.refs = Json::array({{{"passageId", material.passages.front().id()}}});
        evidence.facts.push_back(cause);
        auto id = recordSemanticQuote(evidence, material, "右股骨骨折导致右膝关节功能障碍", material.passages.front().id());
        if (id.empty() || evidence.facts.back().parents != Strings{"F1"}) {
            std::cerr << "Explicit causal evidence must retain its unique unnumbered cause\n";
            return 1;
        }
        auto standard = catalog("injury");
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.3.4.b")
                clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                    {"op", "all"}, {"sourceText", "右股骨骨折致右膝关节功能障碍"}, {"children", Json::array({
                        {{"op", "condition"}, {"sourceText", "右股骨骨折"}, {"conditionText", "右股骨骨折"},
                         {"factMatch", {{"field", "diagnosis"}, {"values", Json::array({"右股骨骨折"})}}}},
                        {{"op", "condition"}, {"sourceText", "右膝关节功能障碍"}, {"conditionText", "右膝关节功能障碍"},
                         {"factMatch", {{"field", "clinical_finding"}, {"values", Json::array({"右膝关节功能障碍"})}}}}
                    })}}}};
        evidence.facts.front().value = "右股骨骨折";
        evidence.facts.front().certainty = "reported";
        Json checks = Json::array({{{"conditionId", "5.3.4.b:1"}, {"status", "satisfied"},
            {"relation", "causal"}, {"quote", "右股骨骨折导致右膝关节功能障碍"},
            {"passageId", material.passages.front().id()}, {"factIds", Json::array()}, {"rationale", "原文明示因果"}}});
        Evidence unlinked;
        unlinked.facts.push_back(evidence.facts.front());
        Fact effect = unlinked.facts.front();
        effect.id = "F2"; effect.field = "clinical_finding"; effect.evidence = "右膝关节功能障碍";
        effect.value = effect.evidence;
        unlinked.facts.push_back(effect);
        auto baseline = unlinked;
        Json candidate = Json::array({{{"clauseId", "5.3.4.b"}, {"bindingPending", true}, {"logic", {
            {"op", "all"}, {"children", Json::array({
                {{"conditionId", "5.3.4.b:0"}, {"state", "satisfied"}},
                {{"conditionId", "5.3.4.b:1"}, {"state", "satisfied"}}})}}}}});
        const auto selected = selectUnresolvedChecks(candidate, "5.3.4.b", checks, material, unlinked);
        if (confirmModelClause(standard, material, baseline, "5.3.4.b", Json::array(), true).status == "preliminary" ||
            selected.size() != 1 ||
            confirmModelClause(standard, material, unlinked, "5.3.4.b", selected, true).status != "preliminary") {
            std::cerr << "Explicit causal parent must bind the proof without an extracted injury ID\n";
            return 1;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("本次检查左膝活动受限。")}};
        Material material(sources, "");
        Evidence evidence;
        Fact fact{};
        fact.id = "F1";
        fact.evidence = "左膝活动受限";
        fact.eligible = true;
        fact.injuryEntity = "description:0:I1";
        fact.refs = Json::array({{{"passageId", material.passages.front().id()}}});
        evidence.facts.push_back(fact);
        const auto id = recordSemanticQuote(evidence, material, fact.evidence, material.passages.front().id());
        Evidence expanded = evidence;
        const auto longer = recordSemanticQuote(expanded, material, "本次检查左膝活动受限", material.passages.front().id());
        if (longer.empty() || expanded.facts.back().injuryEntity != fact.injuryEntity) {
            std::cerr << "A single linked injury must survive a longer source quotation\n";
            ++failures;
        }
        Fact other = fact;
        other.id = "F2";
        other.injuryEntity = "description:0:I2";
        evidence.facts.push_back(other);
        const auto ambiguous = recordSemanticQuote(evidence, material, fact.evidence, material.passages.front().id());
        if (id != "F1" || !ambiguous.empty() || evidence.facts.size() != 2) {
            std::cerr << "Semantic quotes must preserve unambiguous injury identities\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("检查外伤性鼓膜穿孔未愈合。")}};
        Material material(sources, "");
        Evidence evidence;
        Fact fact{};
        fact.id = "F1";
        fact.field = "clinical_finding";
        fact.value = "外伤性鼓膜穿孔6周不能自行愈合";
        fact.evidence = "外伤性鼓膜穿孔未愈合";
        fact.source = "description";
        fact.event = "E1";
        fact.certainty = "reported";
        fact.eligible = true;
        evidence.facts.push_back(fact);
        if (checkClause(standard, "5.3.4.a", material, evidence) == true) {
            std::cerr << "An unmeasured follow-up must not satisfy a six-week requirement\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("本次心脏损伤后遗留心脏功能不全。")}};
        Material material(sources, "");
        Json output = {{"facts", Json::array({
            {{"id", "F1"}, {"field", "clinical_finding"}, {"value", "心脏损伤"}, {"certainty", "reported"},
             {"source", "description"}, {"evidence", "心脏损伤"}, {"injuryId", "I1"}, {"eventId", "E99"},
             {"dimensions", {{"anatomy", "心脏"}, {"injury", "损伤"}}}},
            {{"id", "F2"}, {"field", "functional_impairment"}, {"value", "心功能不全"}, {"certainty", "reported"},
             {"source", "description"}, {"evidence", "心脏损伤后遗留心脏功能不全"}, {"injuryId", "I1"}, {"eventId", "E99"},
             {"dimensions", {{"anatomy", "心脏"}}}}})},
            {"missingMaterials", Json::array()}, {"conflicts", Json::array()}, {"requiresReview", false}};
        auto ungrounded = output;
        for (auto& fact : ungrounded["facts"]) fact.erase("dimensions");
        auto unlinked = verify(material, sources, Json::array({{{"sourceId", "description"}, {"output", ungrounded}}}),
                               true, &standard);
        if (std::any_of(unlinked.facts.begin(), unlinked.facts.end(), [](const Fact& f) {
                return f.injuryEntity == "description:0:I1";
            })) {
            std::cerr << "Model IDs without anatomical and injury evidence must not bind facts\n";
            ++failures;
        }
        auto evidence = verify(material, sources, Json::array({{{"sourceId", "description"}, {"output", output}}}),
                               true, &standard);
        if (std::any_of(evidence.facts.begin(), evidence.facts.end(), [](const Fact& f) { return f.event == "E99"; })) {
            std::cerr << "A model event ID cannot establish an event\n";
            ++failures;
        }
        size_t linked = 0;
        for (const auto& fact : evidence.facts)
            if (fact.injuryEntity == "description:0:I1")
                ++linked;
        if (linked < 2) {
            std::cerr << "Extracted facts lost their shared injury identity\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("心脏损伤。遗留心功能不全（心功能IV级）。")}};
        Material material(sources, "");
        Evidence evidence;
        Fact injury{};
        injury.id = "F1";
        injury.field = "clinical_finding";
        injury.value = "心脏损伤";
        injury.evidence = "心脏损伤";
        injury.source = "description";
        injury.event = "E1";
        injury.certainty = "reported";
        injury.eligible = true;
        injury.injuryEntity = "description:0:I1";
        Fact consequence = injury;
        consequence.id = "F2";
        consequence.value = "遗留心功能不全（心功能IV级）";
        consequence.evidence = normalize(consequence.value.get<std::string>());
        evidence.facts = {injury, consequence};
        const bool linked = checkClause(standard, "5.6.1.a", material, evidence) == true;
        auto neutralWording = standard;
        for (auto& clause : neutralWording.document["clauses"])
            if (clause.at("id") == "5.6.1.a")
                clause["conditionLogic"]["logic"]["children"][1]["sourceText"] = "心功能不全";
        const bool neutralLinked = checkClause(neutralWording, "5.6.1.a", material, evidence) == true;
        evidence.facts[1].injuryEntity = "description:0:I2";
        const bool separated = checkClause(standard, "5.6.1.a", material, evidence) != true;
        const bool neutralSeparated = checkClause(neutralWording, "5.6.1.a", material, evidence) != true;
        if (!linked || !separated || !neutralLinked || !neutralSeparated) {
            std::cerr << "Linked injury consequences must not combine distinct injuries\n";
            ++failures;
        }
        std::vector<Source> causalSources{{"description", normalize("心脏损伤遗留心功能不全（心功能IV级）。")}};
        Material causalMaterial(causalSources, "");
        evidence.facts[1].evidence = normalize("心脏损伤遗留心功能不全（心功能IV级）");
        evidence.facts[1].parents = {"F1"};
        const bool explicitlyLinked = checkClause(standard, "5.6.1.a", causalMaterial, evidence) == true;
        evidence.facts[1].parents.clear();
        const bool unlinked = checkClause(standard, "5.6.1.a", causalMaterial, evidence) != true;
        if (!explicitlyLinked || !unlinked) {
            std::cerr << "Distinct injury entities require an explicit sourced causal edge: " << explicitlyLinked << ", " << unlinked << "\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("本次外伤后检查明确外伤性脑脓肿。")}};
        Material material(sources, "");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        const auto decision = confirmModelClause(standard, material, evidence, "5.1.2.j", Json::array(), true);
        if (decision.status != "preliminary" || decision.refs.empty() ||
            decision.refs.front().at("conditions").front().at("factIds").empty()) {
            std::cerr << "Verified objective condition must retain its proof without model repetition\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("本次外伤后右膝软组织挫伤。")}};
        Material material(sources, "");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        auto checks = Json::array({{{"status", "satisfied"}, {"quote", "右膝软组织挫伤"},
            {"conditionId", "5.2.5.e:0"}, {"passageId", material.passages.front().id()},
            {"factIds", Json::array()}, {"rationale", "支持条款"}, {"relation", "synonym"}}});
        if (confirmModelClause(standard, material, evidence, "5.2.5.e", checks, true).status == "preliminary") {
            std::cerr << "An authentic quote from a different anatomical region must not satisfy the condition\n";
            ++failures;
        }
    }
    {
        std::vector<Source> sources{{"description", normalize("右膝活动正常。左膝活动受限。")}};
        Material material(sources, "");
        Json candidates = Json::array({{{"reviewOnly", false}, {"logic", {
            {"op", "any"}, {"children", Json::array({
                {{"op", "condition"}, {"conditionId", "C:0"}, {"locked", false}},
                {{"op", "condition"}, {"conditionId", "C:1"}, {"locked", false}}
            })}}}}});
        Json checks = Json::array({{{"conditionId", "C:0"}, {"status", "contradicted"},
            {"relation", "contradiction"}, {"rationale", "对应部位检查正常"}, {"quote", "右膝活动正常"},
            {"passageId", material.passages.front().id()}}});
        if (confirmExclusions(material, candidates, checks, nullptr)) {
            std::cerr << "Unknown alternative incorrectly excluded\n";
            ++failures;
        }
    }
    {
        Json candidates = Json::array({
            {{"clauseId", "A"}, {"logic", {{"conditionId", "A:0"}, {"state", "semantic_pending"}}}},
            {{"clauseId", "B"}, {"logic", {{"conditionId", "B:0"}, {"state", "semantic_pending"}}}}
        });
        Json checks = Json::array({{{"conditionId", "A:0"}, {"status", "contradicted"}}});
        auto scoped = exclusionScope(candidates, checks);
        if (scoped.size() != 1 || scoped[0].at("clauseId") != "A") {
            std::cerr << "Unrelated clauses must not require exclusion checks\n";
            ++failures;
        }
        candidates[1]["logic"] = {{"op", "all"}, {"children", Json::array({
            {{"op", "condition"}, {"conditionId", "B:0"}, {"locked", true},
             {"state", "satisfied"}, {"factIds", Json::array({"F1"})}},
            {{"op", "condition"}, {"conditionId", "B:1"}, {"locked", false}, {"state", "semantic_pending"}}
        })}};
        if (exclusionScope(candidates, checks).size() != 2) {
            std::cerr << "Partially supported alternatives must remain in exclusion review\n";
            ++failures;
        }
        candidates[1]["logic"] = {{"conditionId", "B:0"}, {"state", "semantic_pending"}};
        candidates[1]["logic"]["state"] = "satisfied";
        candidates[1]["logic"]["locked"] = true;
        candidates[1]["logic"]["factIds"] = Json::array({"F1"});
        if (!exclusionScope(candidates, checks).empty()) {
            std::cerr << "A proven candidate must block a negative conclusion\n";
            ++failures;
        }
        Evidence evidence;
        Fact age{}; age.id = "F1"; age.field = "age_at_injury_years"; age.eligible = true;
        Fact injury{}; injury.id = "F2"; injury.field = "injury_type"; injury.eligible = true;
        evidence.facts = {age, injury};
        {
            Fact negative = injury;
            negative.eligible = false;
            negative.certainty = "excluded";
            negative.evidence = "未见肋骨骨折";
            Evidence negativeEvidence;
            negativeEvidence.facts = {negative};
            Json grounded = Json::array({{{"clauseId", "B"}, {"logic", {
                {"conditionId", "B:0"}, {"text", "肋骨骨折"}, {"locked", true}, {"state", "contradicted"},
                {"factIds", Json::array({"F2"})}
            }}}});
            negativeEvidence.facts[0].evidence = "未见相关损伤";
            if (!exclusionScope(grounded, Json::array(), &negativeEvidence).empty()) {
                std::cerr << "An unrelated generic negative cannot identify a clause\n";
                ++failures;
            }
            negativeEvidence.facts[0].evidence = negative.evidence;
            if (exclusionScope(grounded, Json::array(), &negativeEvidence).size() != 1) {
                std::cerr << "Grounded negative conditions must be available for initial exclusion review\n";
                ++failures;
            }
            negativeEvidence.facts[0].field = "age_at_injury_years";
            if (!exclusionScope(grounded, Json::array(), &negativeEvidence).empty()) {
                std::cerr << "Age alone must not initiate injury exclusion review\n";
                ++failures;
            }
        }
        candidates[1]["logic"] = {{"op", "all"}, {"children", Json::array({
            Json{{"conditionId", "B:0"}, {"locked", true}, {"state", "satisfied"}, {"factIds", Json::array({"F1"})}},
            Json{{"conditionId", "B:1"}, {"locked", false}, {"state", "semantic_pending"}}
        })}};
        auto ageScoped = exclusionScope(candidates, checks, &evidence);
        if (ageScoped.size() != 1 || ageScoped[0].at("clauseId") != "A") {
            std::cerr << "Age alone must not bring an unrelated clause into exclusion scope\n";
            ++failures;
        }
        candidates[1]["logic"]["children"][0]["factIds"] = Json::array({"F2"});
        if (exclusionScope(candidates, checks, &evidence).size() != 2) {
            std::cerr << "A partially supported injury must remain in exclusion scope\n";
            ++failures;
        }
        candidates[1]["logic"] = {{"op", "any"}, {"children", Json::array({
            Json{{"conditionId", "B:0"}, {"locked", true}, {"state", "satisfied"}, {"factIds", Json::array({"F1"})}},
            Json{{"op", "all"}, {"children", Json::array({
                Json{{"conditionId", "B:1"}, {"locked", true}, {"state", "satisfied"}, {"factIds", Json::array({"F2"})}},
                Json{{"conditionId", "B:2"}, {"locked", false}, {"state", "semantic_pending"}}
            })}}
        })}};
        if (exclusionScope(candidates, checks, &evidence).size() != 2) {
            std::cerr << "Medical support on an incomplete alternative cannot prove another path\n";
            ++failures;
        }
        auto& last = candidates[1]["logic"]["children"][1]["children"][1];
        last["locked"] = true; last["state"] = "satisfied"; last["factIds"] = Json::array({"F2"});
        if (!exclusionScope(candidates, checks, &evidence).empty()) {
            std::cerr << "A complete medical alternative must prevent exclusion\n";
            ++failures;
        }
    }
    {
        std::vector<Source> sources{{"description", normalize("本次右膝活动正常。")}};
        Material material(sources, "");
        Json candidates = Json::array({{{"reviewOnly", false}, {"logic", {
            {"op", "condition"}, {"conditionId", "E:0"}, {"locked", true},
            {"state", "contradicted"}, {"factIds", Json::array({"F1"})}
        }}}});
        if (!confirmExclusions(material, candidates, Json::array(), nullptr)) {
            std::cerr << "Verified contradictions must not require repeated model evidence\n";
            ++failures;
        }
        Evidence evidence;
        Fact negative{};
        negative.id = "F1"; negative.certainty = "excluded"; negative.injuryEntity = "I1"; negative.evidence = "右膝活动正常";
        Evidence covered;
        covered.facts = {negative};
        Material withImage(std::vector<Source>{{"description", normalize("本次右膝活动正常。")},
                                              {"image-1", normalize("左膝活动受限。")}}, "");
        if (confirmExclusions(material, candidates, Json::array(), &covered, true) ||
            confirmExclusions(withImage, candidates, Json::array(), &covered, true)) {
            std::cerr << "Whole-case exclusion must cover unverified image material\n";
            ++failures;
        }
        Fact independent{};
        independent.id = "F2"; independent.eligible = true; independent.injuryEntity = "I2";
        evidence.facts = {negative, independent};
        if (!confirmExclusions(material, candidates, Json::array(), &evidence) ||
            confirmExclusions(material, candidates, Json::array(), &evidence, true)) {
            std::cerr << "Clause exclusion and whole-case coverage must have separate scopes\n";
            ++failures;
        }
        candidates[0]["logic"]["factIds"] = Json::array();
        if (confirmExclusions(material, candidates, Json::array(), nullptr)) {
            std::cerr << "A contradiction without proof must remain unknown\n";
            ++failures;
        }
    }
    {
        Material material(std::vector<Source>{{"description", normalize("右膝关节未见骨折。")}}, "");
        Json candidates = Json::array({{{"reviewOnly", false}, {"logic", {
            {"op", "condition"}, {"conditionId", "E:0"}, {"text", "右膝关节骨折"}, {"locked", false}
        }}}});
        Json checks = Json::array({{{"conditionId", "E:0"}, {"status", "satisfied"}, {"relation", "direct"},
            {"quote", "未见骨折"}, {"passageId", material.passages.front().id()}, {"rationale", "直接记载未见骨折"}}});
        Strings quotes;
        if (!confirmExclusions(material, candidates, checks, nullptr, false, nullptr, &quotes) ||
            quotes != Strings{"未见骨折"}) {
            std::cerr << "A direct negative quote must retain its local anatomical scope\n";
            ++failures;
        }
        Material image(std::vector<Source>{{"image-1", normalize("右膝关节未见骨折。")}}, "");
        auto imageChecks = checks;
        imageChecks[0]["passageId"] = image.passages.front().id();
        if (confirmExclusions(image, candidates, imageChecks, nullptr)) {
            std::cerr << "Unverified image transcription cannot establish an exclusion\n";
            ++failures;
        }
        candidates[0]["logic"]["text"] = "右膝关节无骨折";
        if (confirmExclusions(material, candidates, checks, nullptr)) {
            std::cerr << "A negative finding cannot exclude a condition requiring absence\n";
            ++failures;
        }
    }
    {
        Material material(std::vector<Source>{{"description", normalize("右膝活动正常。左膝活动正常。")}}, "");
        Evidence evidence;
        Fact first{}, second{};
        first.id = "F1"; first.evidence = "右膝活动正常";
        second.id = "F2"; second.evidence = "左膝活动正常";
        evidence.facts = {first, second};
        Json left = {{"op", "condition"}, {"locked", true}, {"state", "contradicted"}, {"factIds", Json::array({"F1"})}};
        Json right = left;
        right["factIds"] = Json::array({"F2"});
        Json unknown = {{"op", "condition"}, {"locked", false}, {"state", "not_extracted"}};
        Json logic = {{"op", "all"}, {"children", Json::array({
            {{"op", "any"}, {"children", Json::array({left, unknown})}}, right})}};
        Json candidates = Json::array({{{"reviewOnly", false}, {"logic", logic}}});
        Strings quotes;
        if (!confirmExclusions(material, candidates, Json::array(), &evidence, false, nullptr, &quotes) ||
            quotes != Strings{"左膝活动正常"}) {
            std::cerr << "Exclusion quotes must come from the successful proof branch\n";
            ++failures;
        }
    }
    {
        for (const auto& [text, expected] : std::vector<std::pair<std::string, bool>>{
                 {"右膝关节未见骨折。", false}, {"右膝关节未见感染。", false}, {"右膝关节未见活动受限。", true}}) {
            std::vector<Source> sources{{"description", normalize(text)}};
            Material material(sources, "");
            Json candidates = Json::array({{{"reviewOnly", false}, {"logic", {
                {"op", "condition"}, {"conditionId", "E:0"}, {"text", "右膝关节活动受限"}, {"locked", false}
            }}}});
            Json checks = Json::array({{{"conditionId", "E:0"}, {"status", "contradicted"},
                {"relation", "contradiction"}, {"rationale", "核对活动受限"},
                {"quote", normalize(text.substr(0, text.size() - std::string("。").size()))},
                {"passageId", material.passages.front().id()}}});
            if (confirmExclusions(material, candidates, checks, nullptr) != expected) {
                std::cerr << "A negative finding must address the condition, not only its site\n";
                ++failures;
            }
            if (expected) {
                candidates[0]["logic"]["text"] = "右膝关节无活动受限";
                if (confirmExclusions(material, candidates, checks, nullptr)) {
                    std::cerr << "A negative finding cannot contradict an absence condition\n";
                    ++failures;
                }
            }
        }
    }
    {
        for (const auto& [text, quote, expected] : std::vector<std::tuple<std::string, std::string, bool>>{
                 {"不能排除右膝关节骨折。", "排除右膝关节骨折", false}, {"未见右膝关节骨折。", "未见右膝关节骨折", true},
                 {"右膝关节未见骨折。", "未见骨折", true},
                 {"右膝关节检查右踝关节未见骨折。", "未见骨折", false}}) {
            std::vector<Source> sources{{"description", normalize(text)}};
            Material material(sources, "");
            Json candidates = Json::array({{{"reviewOnly", false}, {"logic", {
                {"op", "condition"}, {"conditionId", "E:0"}, {"text", "右膝关节骨折"}, {"locked", false}
            }}}});
            Json checks = Json::array({{{"conditionId", "E:0"}, {"status", "contradicted"},
                {"relation", "contradiction"}, {"rationale", "核对骨折"}, {"quote", quote},
                {"passageId", material.passages.front().id()}}});
            if (confirmExclusions(material, candidates, checks, nullptr) != expected) {
                std::cerr << "Uncertain findings cannot establish clinical exclusion\n";
                ++failures;
            }
            checks.push_back(checks.front());
            if (confirmExclusions(material, candidates, checks, nullptr) != expected) {
                std::cerr << "Repeated identical exclusions must not change the verdict\n";
                ++failures;
            }
            checks.back()["status"] = "satisfied";
            if (confirmExclusions(material, candidates, checks, nullptr)) {
                std::cerr << "Opposing verdicts must remain unresolved\n";
                ++failures;
            }
        }
    }
    {
        std::vector<Source> sources{{"description", normalize("本次右膝活动正常。")}};
        Material material(sources, "");
        Json candidates = Json::array({{{"reviewOnly", false}, {"logic", {
            {"op", "condition"}, {"conditionId", "E:0"}, {"text", "左眼球损伤"}, {"locked", false}
        }}}});
        Json checks = Json::array({{{"conditionId", "E:0"}, {"status", "contradicted"},
            {"relation", "contradiction"}, {"rationale", "查体正常"}, {"quote", "右膝活动正常"},
            {"passageId", material.passages.front().id()}}});
        if (confirmExclusions(material, candidates, checks, nullptr)) {
            std::cerr << "An authentic unrelated-site quote must not exclude a clause\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("检查左耳鼓膜穿孔。")}};
        Material material(sources, "");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        auto checks = Json::array({{{"status", "satisfied"}, {"quote", "左耳鼓膜穿孔"},
            {"conditionId", "5.3.5.a:0"}, {"passageId", material.passages.front().id()},
            {"factIds", Json::array()}, {"rationale", "鼓膜穿孔"}, {"relation", "synonym"}}});
        if (confirmModelClause(standard, material, evidence, "5.3.5.a", checks, true).status == "preliminary") {
            std::cerr << "A perforation without trauma evidence must not establish traumatic perforation\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"盆腔内异物存留", true}, {"坐于地面上", false}}) {
            std::vector<Source> sources{{"description", normalize(quote + "。")}};
            Material material(sources, "");
            Evidence evidence;
            Json checks = Json::array({{{"status", "satisfied"}, {"quote", quote},
                {"conditionId", "5.12.4.i:2"}, {"passageId", material.passages.front().id()},
                {"factIds", Json::array()}, {"rationale", "核对条件"}, {"relation", "synonym"}}});
            const bool accepted = confirmModelClause(standard, material, evidence, "5.12.4.i", checks, true).status == "preliminary";
            if (accepted != expected) {
                std::cerr << "Unrelated quotations cannot establish medical conditions\n";
                ++failures;
            }
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"颅骨骨折", true}, {"颅骨挫伤", false}}) {
            std::vector<Source> sources{{"description", normalize(quote + "。")}};
            Material material(sources, "");
            Evidence evidence;
            Json checks = Json::array({{{"status", "satisfied"}, {"quote", quote},
                {"conditionId", "5.1.4.d:0"}, {"passageId", material.passages.front().id()},
                {"factIds", Json::array()}, {"rationale", "核对损伤性质"}, {"relation", "synonym"}}});
            const bool accepted = confirmModelClause(standard, material, evidence, "5.1.4.d", checks, true).status == "preliminary";
            if (accepted != expected) {
                std::cerr << "A different injury type cannot establish the condition\n";
                ++failures;
            }
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [text, quote, expected] : std::vector<std::tuple<std::string, std::string, bool>>{
                 {"左眼眶内壁骨折致眼球内陷0.6cm。", "左眼眶内壁骨折致眼球内陷0.6cm", true},
                 {"左眼眶内壁骨折致眼球内陷0.3cm。", "左眼眶内壁骨折致眼球内陷0.3cm", false},
                 {"左眼眶内壁骨折致眼球内陷约0.6cm。", "左眼眶内壁骨折致眼球内陷约0.6cm", false}}) {
            std::vector<Source> sources{{"description", normalize(text)}};
            Material material(sources, "");
            Evidence evidence;
            Json checks = Json::array({{{"status", "satisfied"}, {"quote", quote},
                {"conditionId", "5.2.2.h:0"}, {"passageId", material.passages.front().id()},
                {"factIds", Json::array()}, {"rationale", "眼球内陷测量"}, {"relation", "synonym"}}});
            const bool accepted = confirmModelClause(standard, material, evidence, "5.2.2.h", checks, true).status == "preliminary";
            const bool recorded = std::any_of(evidence.facts.begin(), evidence.facts.end(), [](const Fact& f) {
                return f.field == "orbital_enophthalmos_cm" && f.number && f.unit == "cm" && !f.parents.empty();
            });
            if (accepted != expected || recorded != expected) {
                std::cerr << "Targeted measurement verification failed: accepted=" << accepted
                          << " recorded=" << recorded << " expected=" << expected << '\n';
                ++failures;
            }
        }
    }
    {
        std::vector<Source> sources{{"description", normalize("左眼球损伤。")}};
        Material material(sources, "");
        Json candidates = Json::array({{{"reviewOnly", false}, {"logic", {
            {"op", "condition"}, {"conditionId", "E:0"}, {"text", "左眼球损伤"}, {"locked", false}
        }}}});
        Json checks = Json::array({{{"conditionId", "E:0"}, {"status", "contradicted"},
            {"relation", "contradiction"}, {"rationale", "排除损伤"}, {"quote", "左眼球损伤"},
            {"passageId", material.passages.front().id()}}});
        if (confirmExclusions(material, candidates, checks, nullptr)) {
            std::cerr << "A positive finding cannot prove exclusion\n";
            ++failures;
        }
    }
    {
        std::vector<Source> sources{{"description", normalize("本次右膝活动受限。复查右膝屈曲80度。")}};
        Material material(sources, "");
        const auto& standard = catalog("disability");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        for (const auto& p : material.passages) {
            if (p.id() != p.source + "@" + std::to_string(p.start)) {
                std::cerr << "Unstable passage identifier\\n";
                ++failures;
            }
        }
        for (const auto& f : evidence.facts) {
            auto dimensions = f.json().at("dimensions");
            if (!dimensions.contains("assertion") || !dimensions.contains("provenance")) {
                std::cerr << "Missing fact provenance dimensions\\n";
                ++failures;
            }
        }
    }
    {
        Fact a{};
        a.id = "F1"; a.field = "diagnosis"; a.value = "左桡骨远端骨折";
        a.evidence = "诊断左桡骨远端骨折"; a.source = "description"; a.event = "E1";
        a.injuryEntity = "description:0:I1"; a.eligible = true; a.certainty = "reported";
        Fact b = a;
        b.id = "F2"; b.field = "imaging_finding"; b.evidence = "影像提示左桡骨远端骨折";
        b.source = "image-1"; b.injuryEntity = "image-1:0:I1";
        Evidence linked;
        linked.facts = {a, b};
        mergeClinicalFindings(linked);
        if (linked.facts[0].injuryEntity != linked.facts[1].injuryEntity) {
            std::cerr << "Identical localized diagnoses should link across reports\n";
            ++failures;
        }
        Fact structured = b;
        structured.value = "左桡骨远端粉碎性骨折";
        structured.evidence = "影像提示左桡骨远端粉碎性骨折";
        a.attributes = {{"anatomy", "左桡骨远端"}, {"injury", "骨折"}};
        structured.attributes = a.attributes;
        Evidence structuredLinks;
        structuredLinks.facts = {a, structured};
        mergeClinicalFindings(structuredLinks);
        if (structuredLinks.facts[0].injuryEntity != structuredLinks.facts[1].injuryEntity) {
            std::cerr << "Matching explicit injury dimensions should link across reports\n";
            ++failures;
        }
        for (const auto& [firstType, secondType, shouldLink] :
             std::vector<std::tuple<std::string, std::string, bool>>{
                 {"骨折", "骨裂", true}, {"开放性骨折", "闭合性骨折", false}}) {
            Fact first = a, second = b;
            first.evidence = "左桡骨远端" + firstType;
            second.evidence = "影像左桡骨远端" + secondType;
            first.attributes = {{"anatomy", "左桡骨远端"}, {"injury", firstType}};
            second.attributes = {{"anatomy", "左桡骨远端"}, {"injury", secondType}};
            Evidence variants;
            variants.facts = {first, second};
            mergeClinicalFindings(variants);
            if ((variants.facts[0].injuryEntity == variants.facts[1].injuryEntity) != shouldLink) {
                std::cerr << "Injury synonyms must preserve explicit modifiers\n";
                ++failures;
            }
        }
        for (bool sharedId : {false, true}) {
            Fact first = a, second = b;
            first.evidence = "左桡骨远端开放性骨折";
            second.evidence = "左桡骨远端闭合性骨折";
            first.attributes = second.attributes = {{"anatomy", "左桡骨远端"}, {"injury", "骨折"}};
            if (sharedId) second.injuryEntity = first.injuryEntity;
            Evidence conflict;
            conflict.facts = {first, second};
            mergeClinicalFindings(conflict);
            const bool incorrectlyLinked = sharedId
                ? (!conflict.facts[0].injuryEntity.empty() || !conflict.facts[1].injuryEntity.empty())
                : conflict.facts[0].injuryEntity == conflict.facts[1].injuryEntity;
            if (incorrectlyLinked) {
                std::cerr << "Generic injury attributes must not hide conflicting source qualifiers\n";
                ++failures;
            }
        }
        a.attributes = Json::object();
        Fact c = a;
        c.id = "F3"; c.injuryEntity = "description:0:I2"; c.evidence = "另记左桡骨远端骨折";
        Evidence ambiguous;
        ambiguous.facts = {a, b, c};
        mergeClinicalFindings(ambiguous);
        if (ambiguous.facts.size() != 3 || (!ambiguous.facts[0].injuryEntity.empty() &&
            ambiguous.facts[0].injuryEntity == ambiguous.facts[1].injuryEntity)) {
            std::cerr << "Ambiguous injuries must remain separate\n";
            ++failures;
        }
    }
    {
        Evidence evidence;
        Fact a{};
        a.id = "F1";
        a.field = "functional_impairment";
        a.value = "右膝活动受限";
        a.evidence = "右膝活动受限";
        a.source = "description";
        a.event = "E1";
        a.certainty = "reported";
        a.eligible = true;
        a.refs = Json::array({{{"sourceId", "description"}}});
        Fact b = a;
        b.id = "F2";
        b.source = "image-1";
        b.refs = Json::array({{{"sourceId", "image-1"}}});
        Fact c = b;
        c.id = "F3";
        c.event = "E2";
        evidence.facts = {a, b, c};
        mergeClinicalFindings(evidence);
        if (evidence.facts.size() != 2 || evidence.facts.front().refs.size() != 2) {
            std::cerr << "Cross-report deduplication or event isolation failed\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("本次事故后接受治疗。")}};
        Material material(sources, "");
        Evidence evidence;
        Fact fact{};
        fact.id = "F1";
        fact.field = "other";
        fact.value = "finding-001";
        fact.evidence = "神经系统感染灶";
        fact.source = "description";
        fact.event = "E1";
        fact.certainty = "reported";
        fact.eligible = true;
        fact.attributes["injury"] = "外伤性脑脓肿";
        evidence.facts.push_back(fact);
        Strings ids;
        const auto candidates = evidenceCandidates(standard, material, evidence, ids);
        if (std::find(ids.begin(), ids.end(), "5.1.2.j") == ids.end()) {
            std::cerr << "Verified injury dimensions must retrieve matching conditions without source overlap\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("本次外伤后检查明确外伤性脑脓肿。另见左眼球钝挫伤。")}};
        Material material(sources, "");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        Strings ids;
        auto candidates = evidenceCandidates(standard, material, evidence, ids);
        if (candidates.empty() || std::find(ids.begin(), ids.end(), "5.1.2.j") == ids.end() ||
            std::find(ids.begin(), ids.end(), "5.2.5.e") == ids.end()) {
            std::cerr << "Independent clause retrieval failed\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("本次外伤后检查明确外伤性脑脓肿。另见眼部挫伤。")}};
        Material material(sources, "");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        const auto hits = standard.searchEvidence(sources.front().text, 1, evidence.facts);
        const auto& clauses = standard.document.at("clauses");
        auto found = [&](const std::string& id) {
            return std::any_of(hits.begin(), hits.end(), [&](size_t i) { return clauses.at(i).at("id") == id; });
        };
        if (!found("5.1.2.j") || !found("5.2.5.e")) {
            std::cerr << "Structured retrieval must preserve distinct supported injuries beyond the lexical limit\n";
            ++failures;
        }
    }
    {
        auto standard = catalog("injury");
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.3.4.b") {
                const auto fracture = clause.at("conditionLogic").at("logic").at("children").at(0);
                clause["conditionLogic"]["logic"] = fracture;
            }
        std::vector<Source> sources{{"description", normalize("未见左侧听骨骨折。右侧听骨骨折。")}};
        Material material(sources, "");
        auto finding = [](const std::string& id, const std::string& quote, bool eligible) {
            Fact f{};
            f.id = id; f.field = "clinical_finding"; f.value = quote; f.evidence = quote;
            f.source = "description"; f.event = "E1"; f.eligible = eligible;
            f.certainty = eligible ? "reported" : "excluded";
            return f;
        };
        Evidence evidence;
        evidence.facts = {finding("F1", "未见左侧听骨骨折", false)};
        const auto oneSide = checkClause(standard, "5.3.4.b", material, evidence);
        evidence.facts.push_back(finding("F2", "右侧听骨骨折", true));
        const auto otherSide = checkClause(standard, "5.3.4.b", material, evidence);
        evidence.facts[1] = finding("F2", "左侧听骨骨折", true);
        const auto conflictingSide = checkClause(standard, "5.3.4.b", material, evidence);
        evidence.facts = {finding("F3", "未见听骨骨折", false)};
        std::vector<Source> globalSources{{"description", normalize("未见听骨骨折。")}};
        Material globalMaterial(globalSources, "");
        const auto global = checkClause(standard, "5.3.4.b", globalMaterial, evidence);
        if (oneSide.has_value() || otherSide != true || conflictingSide.has_value() || global != false) {
            std::cerr << "A unilateral negative cannot exclude an unsided injury: "
                      << (oneSide ? (*oneSide ? "true" : "false") : "unknown") << ", "
                      << (otherSide ? (*otherSide ? "true" : "false") : "unknown") << ", "
                      << (global ? (*global ? "true" : "false") : "unknown") << "\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const bool multiple : {false, true}) {
            const std::string quote = multiple ? "额骨粉碎性骨折伴右肋骨骨折，脑组织受压，须手术治疗" :
                                                 "额骨粉碎性骨折，脑组织受压，须手术治疗";
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            Evidence evidence;
            Json checks = Json::array();
            for (const std::string id : {"5.1.2.c:1", "5.1.2.c:2", "5.1.2.c:3"})
                checks.push_back({{"conditionId", id}, {"status", "satisfied"}, {"relation", "direct"},
                    {"quote", quote}, {"passageId", material.passages.front().id()},
                    {"factIds", Json::array()}, {"rationale", "原文定位"}});
            const auto result = confirmModelClause(standard, material, evidence, "5.1.2.c", checks, true);
            if ((result.status == "preliminary") == multiple) {
                std::cerr << "Unbound multi-injury quotations must not join independent conditions\n";
                ++failures;
            }
        }
    }
    {
        auto standard = catalog("injury");
        const Json leaf = {{"op", "condition"}, {"sourceText", "额骨粉碎性骨折"},
            {"conditionText", "额骨粉碎性骨折"}, {"factMatch", {
                {"field", "clinical_finding"}, {"values", Json::array({"额骨粉碎性骨折"})}}}};
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.1.2.c")
                clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                    {"op", "all"}, {"sourceText", "额骨粉碎性骨折"}, {"conditionText", "额骨粉碎性骨折"},
                    {"children", Json::array({leaf, leaf})}}}};
        Material material(std::vector<Source>{{"description", normalize("检查见额骨粉碎性骨折。")}}, "");
        for (const int answered : {0, 1}) {
            Evidence evidence;
            Json checks = Json::array({{{"conditionId", "5.1.2.c:" + std::to_string(answered)},
                {"status", "satisfied"}, {"relation", "direct"}, {"quote", "额骨粉碎性骨折"},
                {"passageId", material.passages.front().id()}, {"factIds", Json::array()}, {"rationale", "原文记载"}}});
            const auto result = confirmModelClause(standard, material, evidence, "5.1.2.c", checks, true);
            if (result.status != "preliminary") {
                std::cerr << "A verified fact must be reusable independently of leaf order\n";
                ++failures;
            }
        }
    }
    {
        auto standard = catalog("injury");
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.1.2.c")
                clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                    {"op", "any"}, {"sourceText", "颅骨粉碎性骨折或者肋骨骨折"},
                    {"conditionText", "颅骨粉碎性骨折或者肋骨骨折"},
                    {"children", Json::array({
                        Json{{"op", "condition"}, {"sourceText", "颅骨粉碎性骨折"},
                             {"conditionText", "颅骨粉碎性骨折"}, {"factMatch", {
                                 {"field", "clinical_finding"}, {"evidenceAliases", Json::array({"额骨粉碎性骨折"})}}}},
                        Json{{"op", "condition"}, {"sourceText", "肋骨骨折"},
                             {"conditionText", "肋骨骨折"}, {"factMatch", {
                                 {"field", "clinical_finding"}, {"values", Json::array({"肋骨骨折"})}}}}
                    })}}}};
        Material material(std::vector<Source>{{"description", normalize("检查见颅骨粉碎性骨折。")}}, "");
        Evidence evidence;
        Json checks = Json::array({{{"conditionId", "5.1.2.c:1"}, {"status", "satisfied"},
            {"relation", "direct"}, {"quote", "颅骨粉碎性骨折"}, {"passageId", material.passages.front().id()},
            {"factIds", Json::array()}, {"rationale", "原文完整记载"}}});
        const auto result = confirmModelClause(standard, material, evidence, "5.1.2.c", checks, true);
        const auto bindings = result.diagnostics.value("conditionRebindings", Json::array());
        if (result.status != "preliminary" || bindings.size() != 1 ||
            bindings.front().value("to", "") != "5.1.2.c:0") {
            std::cerr << "Complete condition text must remain a unique match when aliases exist\n";
            ++failures;
        }
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.1.2.c")
                clause["conditionLogic"]["logic"]["op"] = "all";
        Evidence conjunctive;
        const auto required = confirmModelClause(standard, material, conjunctive, "5.1.2.c", checks, true);
        const auto repaired = required.diagnostics.value("conditionRebindings", Json::array());
        if (required.status == "preliminary" || repaired.size() != 1 ||
            repaired.front().value("to", "") != "5.1.2.c:0") {
            std::cerr << "A unique sibling correction must preserve other required conditions\n";
            ++failures;
        }
    }
    {
        auto standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("影像见额骨粉碎性骨折。另见肋骨骨折。")}};
        Material material(sources, "");
        Evidence evidence;
        Json checks = Json::array({
            {{"conditionId", "5.1.2.c:0"}, {"status", "satisfied"}, {"relation", "direct"},
             {"quote", "额骨粉碎性骨折"}, {"passageId", material.passages[0].id()},
             {"factIds", Json::array()}, {"rationale", "骨折类型"}},
            {{"conditionId", "5.1.2.c:1"}, {"status", "satisfied"}, {"relation", "direct"},
             {"quote", "肋骨骨折"}, {"passageId", material.passages[1].id()},
             {"factIds", Json::array()}, {"rationale", "另一处骨折"}}});
        auto result = confirmModelClause(standard, material, evidence, "5.1.2.c", checks, true);
        auto trace = result.diagnostics.value("conditionValidation", Json::array());
        bool supported = std::any_of(trace.begin(), trace.end(), [](const Json& item) {
            return item.value("conditionId", "") == "5.1.2.c:1" && item.value("reason", "") == "semantic_supported";
        });
        if (!supported || result.diagnostics.value("conditionRebindings", Json::array()).size() != 1 ||
            result.status == "preliminary") {
            std::cerr << "An exact source alias may repair a misassigned leaf without proving the whole clause\n";
            ++failures;
        }
        auto competing = checks;
        auto invalidWitness = checks[1];
        invalidWitness["factIds"] = Json::array({"missing-fact"});
        competing.push_back(invalidWitness);
        Evidence competingEvidence;
        const auto checked = confirmModelClause(standard, material, competingEvidence, "5.1.2.c", competing, true);
        const auto witnesses = checked.diagnostics.value("validatedConditionProofs", Json::array());
        if (witnesses.empty() || std::any_of(witnesses.begin(), witnesses.end(), [](const Json& witness) {
                return witness.at("check").value("factIds", Json::array()) == Json::array({"missing-fact"});
            })) {
            std::cerr << "Only individually verified witnesses may be retained\n";
            ++failures;
        }
        checks[0]["conditionId"] = "5.1.2.c:999";
        auto invalid = confirmModelClause(standard, material, evidence, "5.1.2.c", checks, true);
        if (invalid.diagnostics.value("conditionValidation", Json::array()).empty() ||
            invalid.diagnostics.at("conditionValidation").front().value("reason", "") != "invalid_condition_id") {
            std::cerr << "An invalid condition identifier must not be repaired\n";
            ++failures;
        }
        checks[0]["conditionId"] = "5.1.2.c:0";
        checks[0]["passageId"] = material.passages[1].id();
        auto ungrounded = confirmModelClause(standard, material, evidence, "5.1.2.c", checks, true);
        if (!ungrounded.diagnostics.value("conditionRebindings", Json::array()).empty()) {
            std::cerr << "An ungrounded quote must not be rebound\n";
            ++failures;
        }
        checks[0]["passageId"] = material.passages[0].id();
        checks[1]["conditionId"] = "5.1.2.c:3";
        checks[1]["quote"] = "额骨粉碎性骨折";
        checks[1]["passageId"] = material.passages[0].id();
        auto independent = confirmModelClause(standard, material, evidence, "5.1.2.c", checks, true);
        const auto rebindings = independent.diagnostics.value("conditionRebindings", Json::array());
        const auto validation = independent.diagnostics.value("conditionValidation", Json::array());
        if (independent.status == "preliminary" || rebindings.size() != 1 ||
            rebindings.front().value("from", "") != "5.1.2.c:0" ||
            std::any_of(validation.begin(), validation.end(), [](const Json& item) {
                return item.value("reason", "") == "duplicate_condition_id";
            })) {
            std::cerr << "An independent required condition must not be rebound to an alternative\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [clause, description, expected] : std::vector<std::tuple<std::string, std::string, bool>>{
                 {"5.5.1.a", "检查见颈内静脉破裂。", true}, {"5.5.1.a", "未见颈内静脉破裂。", false},
                 {"5.5.1.a", "检查见颈部软组织破裂。", false},
                 {"5.1.3.c", "影像提示颅骨粉碎性骨折。", true},
                 {"5.1.3.c", "影像提示颞骨粉碎性骨折。", true},
                 {"5.1.3.c", "影像提示未见颞骨粉碎性骨折。", false},
                 {"5.1.3.c", "影像提示未见颅骨粉碎性骨折。", false},
                 {"5.1.3.c", "影像提示股骨粉碎性骨折。", false}}) {
            std::vector<Source> sources{{"description", normalize(description)}};
            Material material(sources, "");
            const auto evidence = verify(material, sources, Json::array(), true, &standard);
            if ((checkClause(standard, clause, material, evidence) == true) != expected) {
                std::cerr << "Literal clinical conditions must retain scope and polarity\n";
                ++failures;
            }
        }
    }
    {
        Fact fact{};
        fact.id = "F1"; fact.field = "diagnosis"; fact.value = "骨折";
        fact.evidence = "左侧骨折待排"; fact.certainty = "uncertain"; fact.event = "E1";
        fact.injuryEntity = "I1"; fact.side = "left"; fact.number = 12; fact.unit = "cm";
        const auto linked = modelFact(fact, {"description@0"});
        const auto unlinked = modelFact(fact, {});
        if (linked.at("assertion") != "uncertain" || linked.at("number") != 12 ||
            linked.at("unit") != "cm" || linked.at("eventId") != "E1" ||
            linked.at("injuryId") != "I1" || linked.at("finding") != "骨折" ||
            linked.contains("dimensions") || unlinked.at("evidence") != fact.evidence) {
            std::cerr << "Compact model facts must preserve clinical attributes and provenance\n";
            ++failures;
        }
        Fact literal{};
        literal.id = "F2"; literal.field = "clinical_finding"; literal.value = "左膝骨折";
        literal.evidence = "左膝骨折"; literal.certainty = "reported";
        const auto compact = modelFact(literal, {"description@0"});
        const auto exact = modelFact(literal, {"description@0"}, true);
        const auto multiple = modelFact(literal, {"description@0", "description@8"}, true);
        literal.field = "symptom"; literal.value = "疼痛"; literal.evidence = "左膝疼痛";
        const auto symptom = modelFact(literal, {"description@0"});
        const auto wholePassage = modelFact(literal, {"description@0"}, true);
        if (exact.contains("finding") || exact.contains("quote") || !multiple.contains("finding") ||
            compact.value("finding", std::string{}) != "左膝骨折" ||
            symptom.value("quote", std::string{}) != "左膝疼痛" || wholePassage.contains("quote") ||
            !wholePassage.contains("passageIds")) {
            std::cerr << "Compact facts must identify their exact local finding within a passage\n";
            ++failures;
        }
    }
    {
        auto standard = catalog("injury");
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"病情需手术治疗", true}, {"已行手术治疗", false}, {"无需手术治疗", false},
                 {"已行手术治疗，需复查", false}, {"未见手术指征", false}}) {
            for (auto& clause : standard.document["clauses"])
                if (clause.at("id") == "5.3.4.b")
                    clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                        {"op", "condition"}, {"sourceText", "须手术治疗"}, {"conditionText", "须手术治疗"},
                        {"factMatch", {{"field", "clinical_finding"}, {"values", Json::array({"手术治疗"})}}}
                    }}};
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            Evidence evidence;
            Fact fact{};
            fact.id = "F1"; fact.field = "clinical_finding"; fact.value = quote;
            fact.evidence = quote; fact.source = "description"; fact.event = "E1";
            fact.eligible = true; fact.certainty = "reported";
            evidence.facts.push_back(fact);
            Json checks = Json::array({{{"status", "satisfied"}, {"quote", quote},
                {"conditionId", "5.3.4.b:0"}, {"passageId", material.passages.front().id()},
                {"factIds", Json::array()}, {"rationale", "手术必要性"}, {"relation", "synonym"}}});
            if ((checkClause(standard, "5.3.4.b", material, evidence) == true) != expected ||
                (confirmModelClause(standard, material, evidence, "5.3.4.b", checks, true).status == "preliminary") != expected) {
                std::cerr << "A performed operation cannot alone establish surgical necessity\n";
                ++failures;
            }
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"蛛网膜下腔出血", false}, {"外伤性蛛网膜下腔出血", true},
                 {"外伤导致蛛网膜下腔出血", true}, {"外伤性肋骨骨折伴蛛网膜下腔出血", false}}) {
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            Evidence evidence;
            Fact fact{};
            fact.id = "F1"; fact.field = "diagnosis"; fact.value = quote;
            fact.evidence = quote; fact.source = "description"; fact.event = "E1";
            fact.eligible = true; fact.certainty = "reported";
            evidence.facts.push_back(fact);
            if ((checkClause(standard, "5.1.4.e", material, evidence) == true) != expected) {
                std::cerr << "Traumatic findings require linked causation evidence\n";
                ++failures;
            }
        }
    }
    {
        auto standard = catalog("injury");
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.3.4.b")
                clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                    {"op", "condition"}, {"sourceText", "两处以上不同眶壁骨折"},
                    {"conditionText", "两处以上不同眶壁骨折"},
                    {"factMatch", {{"field", "clinical_finding"},
                                   {"values", Json::array({"眶内壁"})},
                                   {"valueIncludes", Json::array({"眶壁骨折"})}}}
                }}};
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"眶内壁骨折", false}, {"两处不同眶壁骨折", true}}) {
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            Evidence evidence;
            Fact fact{};
            fact.id = "F1"; fact.field = "clinical_finding"; fact.value = quote;
            fact.evidence = quote; fact.source = "description"; fact.event = "E1";
            fact.eligible = true; fact.certainty = "reported";
            evidence.facts.push_back(fact);
            if ((checkClause(standard, "5.3.4.b", material, evidence) == true) != expected) {
                std::cerr << "A partial alias must not satisfy a quantitative condition\n";
                ++failures;
            }
        }
    }
    {
        auto standard = catalog("injury");
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.1.2.c")
                clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                    {"op", "condition"}, {"sourceText", "粉碎性骨折"},
                    {"conditionText", "颅骨粉碎性骨折"},
                    {"factMatch", {{"field", "clinical_finding"}, {"values", Json::array({"粉碎性骨折"})}}}
                }}};
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"股骨粉碎性骨折", false}, {"颅骨粉碎性骨折", true}}) {
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            Evidence evidence;
            Fact fact;
            fact.id = "F1"; fact.field = "clinical_finding"; fact.value = quote;
            fact.evidence = quote; fact.source = "description"; fact.event = "E1";
            fact.eligible = true; fact.certainty = "reported";
            evidence.facts.push_back(fact);
            if ((checkClause(standard, "5.1.2.c", material, evidence) == true) != expected) {
                std::cerr << "Elided condition qualifiers must retain anatomical scope\n";
                ++failures;
            }
        }
    }
    {
        auto standard = catalog("injury");
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"前臂挫裂伤", false}, {"脑组织受压伴前臂挫裂伤", false}, {"脑挫裂伤", true}}) {
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            Evidence evidence;
            Fact fact;
            fact.id = "F1"; fact.field = "clinical_finding"; fact.value = quote;
            fact.evidence = quote; fact.source = "description"; fact.event = "E1";
            fact.eligible = true; fact.certainty = "reported";
            evidence.facts.push_back(fact);
            if ((checkClause(standard, "5.1.3.e", material, evidence) == true) != expected) {
                std::cerr << "Generic injury aliases must retain anatomical scope\n";
                ++failures;
            }
        }
    }
    {
        auto standard = catalog("injury");
        for (const auto& [condition, quote, expected] :
             std::vector<std::tuple<std::string, std::string, bool>>{
                 {"脑挫(裂)伤", "颅骨粉碎性骨折伴颅内积气", false},
                 {"脑挫(裂)伤", "硬脑膜挫伤", false},
                 {"脑挫(裂)伤", "脑挫裂伤", true},
                 {"颅底骨折", "颞骨粉碎性骨折", false},
                 {"颅底骨折", "颞骨岩部骨折", true}}) {
            for (auto& clause : standard.document["clauses"])
                if (clause.at("id") == "5.3.4.b")
                    clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                        {"op", "condition"}, {"sourceText", condition}, {"conditionText", condition},
                        {"factMatch", {{"field", "clinical_finding"}, {"values", Json::array({condition})}}}
                    }}};
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            Evidence evidence;
            Json checks = Json::array({{{"status", "satisfied"}, {"quote", quote},
                {"conditionId", "5.3.4.b:0"}, {"passageId", material.passages.front().id()},
                {"factIds", Json::array()}, {"rationale", "医学下位关系"}, {"relation", "subtype"}}});
            if ((confirmModelClause(standard, material, evidence, "5.3.4.b", checks, true).status == "preliminary") != expected) {
                std::cerr << "Anatomical proximity cannot establish a different injury or subsite\n";
                ++failures;
            }
        }
    }
    {
        auto standard = catalog("injury");
        auto& clauses = standard.document.at("clauses");
        const size_t first = 0, second = 1;
        auto leaf = [](const std::string& text) -> Json {
            return {{"op", "condition"}, {"sourceText", text},
                    {"factMatch", {{"field", "clinical_finding"}, {"values", Json::array({text})}}}};
        };
        clauses[first]["conditionLogic"] = {{"logic", {{"op", "all"},
            {"children", Json::array({leaf("颅骨骨折"), leaf("其他损伤")})}}}};
        clauses[second]["conditionLogic"] = {{"logic", {{"op", "all"},
            {"children", Json::array({leaf("颅骨骨折"), leaf("粉碎性")})}}}};
        standard.conditionFields["clinical_finding"].push_back(first);
        standard.conditionFields["clinical_finding"].push_back(second);
        Fact fact{};
        fact.field = "clinical_finding"; fact.evidence = "颅骨骨折伴粉碎性改变"; fact.eligible = true;
        const auto hits = standard.searchEvidence("", clauses.size(), {fact});
        const auto a = std::find(hits.begin(), hits.end(), first);
        const auto b = std::find(hits.begin(), hits.end(), second);
        if (a == hits.end() || b == hits.end() || b >= a) {
            std::cerr << "Retrieval should prefer coverage of multiple required conditions\n";
            ++failures;
        }
        auto& diagnosisIndex = standard.conditionFields["diagnosis"];
        diagnosisIndex.erase(std::remove(diagnosisIndex.begin(), diagnosisIndex.end(), second), diagnosisIndex.end());
        diagnosisIndex.push_back(first);
        fact.id = "F1"; fact.injuryEntity = "I1";
        Fact duplicate = fact;
        duplicate.id = "F2"; duplicate.field = "diagnosis";
        const auto repeated = standard.searchEvidence("", clauses.size(), {fact, duplicate});
        const auto repeatedA = std::find(repeated.begin(), repeated.end(), first);
        const auto repeatedB = std::find(repeated.begin(), repeated.end(), second);
        if (repeatedA == repeated.end() || repeatedB == repeated.end() || repeatedB >= repeatedA) {
            std::cerr << "Duplicate fields cannot outweigh coverage of distinct conditions\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("左侧肋骨骨折。右侧肋骨骨折共两处。")}};
        Material material(sources, "");
        Evidence evidence;
        Fact left{};
        left.id = "F1"; left.field = "injury_type"; left.value = "rib_fracture";
        left.evidence = "左侧肋骨骨折"; left.source = "description"; left.event = "E1";
        left.injuryEntity = "I1"; left.eligible = true; left.certainty = "reported";
        Fact right = left;
        right.id = "F2"; right.injuryEntity = "I2"; right.evidence = "右侧肋骨骨折共两处";
        Fact count = right;
        count.id = "F3"; count.field = "fracture_site_count"; count.value = 2; count.number = 2; count.unit = "处";
        evidence.facts = {left, right, count};
        auto result = confirmModelClause(standard, material, evidence, "5.6.4.b", Json::array(), true);
        if (result.status != "preliminary" || result.refs.front().at("conditions").at(0).at("factIds") != Json::array({"F2"}) ||
            result.refs.front().at("conditions").at(1).at("factIds") != Json::array({"F3"})) {
            std::cerr << "Condition references must identify the selected injury witnesses\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("本次左侧肋骨骨折。右侧肋软骨骨折。")}};
        Material material(sources, "");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        auto result = confirmModelClause(standard, material, evidence, "5.6.5.a", Json::array(), true);
        if (result.status != "preliminary" || result.refs.front().at("conditions").size() != 1) {
            std::cerr << "Alternative conditions must retain only the selected proof branch\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("颈部创口长2cm。颈部创口长0.5cm。")}};
        Material material(sources, "");
        Evidence evidence;
        Fact a{};
        a.id = "F1"; a.field = "wound_length_cm"; a.value = 2; a.number = 2; a.unit = "cm";
        a.evidence = "颈部创口长2cm"; a.source = "description"; a.event = "E1";
        a.injuryEntity = "I1"; a.eligible = true; a.certainty = "reported";
        Fact b = a;
        b.id = "F2"; b.number = 0.5; b.value = 0.5; b.evidence = "颈部创口长0.5cm"; b.injuryEntity = "I2";
        Fact age{};
        age.id = "F3"; age.field = "age_at_injury_years"; age.value = 30; age.number = 30;
        age.evidence = "受伤时年龄30岁"; age.source = "description"; age.event = "E1";
        age.eligible = true; age.certainty = "reported";
        evidence.facts = {a, b, age};
        const auto separate = checkClause(standard, "5.5.5.a", material, evidence);
        evidence.facts[1].injuryEntity = "I1";
        const auto same = checkClause(standard, "5.5.5.a", material, evidence);
        if (separate != true || same.has_value()) {
            std::cerr << "Measurements must distinguish separate injuries from conflicting readings\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("纵隔血肿。纵隔气肿。须手术治疗。")}};
        Material material(sources, "");
        Evidence evidence;
        auto observation = [](const std::string& id, const std::string& text, const std::string& entity) {
            Fact f{};
            f.id = id; f.field = "clinical_finding"; f.value = text; f.evidence = text;
            f.source = "description"; f.event = "E1"; f.injuryEntity = entity;
            f.eligible = true; f.certainty = "reported";
            return f;
        };
        evidence.facts = {observation("F1", "纵隔血肿", "I1"), observation("F2", "纵隔气肿", "I2"),
                          observation("F3", "须手术治疗", "I2")};
        auto result = confirmModelClause(standard, material, evidence, "5.6.2.d", Json::array(), true);
        const bool matched = result.status == "preliminary" &&
            result.refs.front().at("conditions").at(0).at("factIds") == Json::array({"F2"});
        evidence.facts[2].injuryEntity = "I3";
        const auto unbound = confirmModelClause(standard, material, evidence, "5.6.2.d", Json::array(), true);
        const auto trace = unbound.diagnostics.value("conditionValidation", Json::array());
        const bool bindingReason = std::any_of(trace.begin(), trace.end(), [](const Json& item) {
            return item.value("reason", std::string{}) == "condition_or_injury_binding_unresolved";
        });
        if (!matched || unbound.status == "preliminary" || !bindingReason) {
            std::cerr << "Nested alternatives must share a coherent injury with the required condition\n";
            ++failures;
        }
        evidence.facts[2].injuryEntity = "I2";
        auto otherTreatment = observation("F4", "须手术治疗", "I1");
        evidence.facts.push_back(std::move(otherTreatment));
        const auto both = confirmModelClause(standard, material, evidence, "5.6.2.d", Json::array(), true);
        auto proofSets = [](const Decision& decision) {
            std::set<std::set<std::string>> paths;
            if (decision.status != "preliminary") return paths;
            const auto& ref = decision.refs.front();
            auto collect = [&](const Json& path) {
                std::set<std::string> facts;
                for (const auto& condition : path)
                    for (const auto& id : condition.at("factIds")) facts.insert(id.get<std::string>());
                paths.insert(std::move(facts));
            };
            collect(ref.at("conditions"));
            if (ref.contains("proofAlternatives"))
                for (const auto& path : ref.at("proofAlternatives")) collect(path);
            return paths;
        };
        std::reverse(evidence.facts.begin(), evidence.facts.end());
        const auto reversed = confirmModelClause(standard, material, evidence, "5.6.2.d", Json::array(), true);
        if (both.status != "preliminary" || !both.refs.front().contains("proofAlternatives") ||
            both.refs.front().at("proofAlternatives").empty() || proofSets(both) != proofSets(reversed)) {
            std::cerr << "Independent objective proofs must reach global comparison\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        Fact fact{};
        fact.field = "other"; fact.value = "颅骨凹陷性骨折"; fact.evidence = "颅骨凹陷性骨折";
        fact.eligible = true; fact.attributes["anatomy"] = "颅骨"; fact.attributes["injury"] = "凹陷性骨折";
        const auto hits = standard.searchEvidence("", 1, {fact});
        const auto& clauses = standard.document.at("clauses");
        if (std::none_of(hits.begin(), hits.end(), [&](size_t i) { return clauses.at(i).at("id") == "5.1.3.c"; })) {
            std::cerr << "Structured dimensions must retrieve a condition despite a different extracted field\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> single{{"description", normalize("本次左侧肋骨骨折。")}};
        std::vector<Source> repeated{{"description", normalize("本次左侧肋骨骨折。本次左侧肋骨骨折。")}};
        Material a(single, ""), b(repeated, "");
        Evidence evidence;
        Strings first, second;
        evidenceCandidates(standard, a, evidence, first);
        evidenceCandidates(standard, b, evidence, second);
        if (first.empty() || first != second) {
            std::cerr << "Repeated report text must not change retrieval voting\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("纵隔血肿另有股骨骨折须手术治疗。")}};
        Material material(sources, "");
        Evidence evidence;
        Fact fact{};
        fact.id = "F1"; fact.field = "clinical_finding"; fact.value = "纵隔血肿另有股骨骨折须手术治疗";
        fact.evidence = "纵隔血肿另有股骨骨折须手术治疗"; fact.source = "description"; fact.event = "E1";
        fact.eligible = true; fact.certainty = "reported";
        evidence.facts = {fact};
        if (confirmModelClause(standard, material, evidence, "5.6.2.d", Json::array(), true).status == "preliminary") {
            std::cerr << "An unbound broad fact cannot establish multiple injury conditions\n";
            ++failures;
        }
    }
    {
        std::vector<Source> sources{{"description", normalize("纵隔血肿另有股骨骨折须手术治疗。")}};
        Material material(sources, "");
        Evidence evidence;
        Fact broad{};
        broad.id = "F1"; broad.field = "clinical_finding"; broad.source = "description";
        broad.event = material.passages.front().event; broad.evidence = material.passages.front().text;
        broad.eligible = true; broad.certainty = "reported";
        broad.refs = Json::array({{{"passageId", material.passages.front().id()}}});
        evidence.facts.push_back(broad);
        const auto id = recordSemanticQuote(evidence, material, "纵隔血肿", material.passages.front().id());
        const auto found = std::find_if(evidence.facts.begin(), evidence.facts.end(), [&](const Fact& f) { return f.id == id; });
        if (found == evidence.facts.end() || found->evidence != "纵隔血肿" || !found->injuryEntity.empty()) {
            std::cerr << "Semantic evidence must retain the cited span without inheriting unrelated findings\n";
            ++failures;
        }
    }
    {
        for (int scenario = 0; scenario < 3; ++scenario) {
            const auto text = scenario == 2 ? "颅骨粉碎性骨折，颅内积气。未见颅骨粉碎性骨折。" : "颅骨粉碎性骨折，颅内积气。";
            std::vector<Source> sources{{"description", normalize(text)}};
            Material material(sources, "");
            Evidence evidence;
            Fact broad{};
            broad.id = "F1"; broad.field = "clinical_finding"; broad.source = "description";
            broad.evidence = material.passages.front().text; broad.certainty = "conflicted";
            broad.refs = Json::array({{{"passageId", material.passages.front().id()}}});
            evidence.facts = {broad};
            if (scenario == 1)
                evidence.conflicts.push_back({{"factIds", Json::array({"F1", "F2"})}, {"reason", "明确冲突"}});
            const auto id = recordSemanticQuote(evidence, material, "颅骨粉碎性骨折", material.passages.front().id());
            if ((!id.empty()) != (scenario == 0)) {
                std::cerr << "Broad unlinked conflict must be checked against local and opposing assertions\n";
                ++failures;
            }
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("颈部软组织伤，颈总动脉破裂。")}};
        Material material(sources, "");
        for (bool linked : {false, true}) {
            Evidence evidence;
            Fact broad{};
            broad.id = "F1"; broad.field = "clinical_finding"; broad.source = "description";
            broad.evidence = material.passages.front().text; broad.certainty = "conflicted";
            broad.refs = Json::array({{{"passageId", material.passages.front().id()}}});
            evidence.facts = {broad};
            if (linked) evidence.conflicts.push_back({{"factIds", Json::array({"F1", "F2"})}, {"reason", "明确冲突"}});
            Json checks = Json::array({{{"status", "satisfied"}, {"relation", "direct"},
                {"conditionId", "5.5.1.a:0"}, {"quote", broad.evidence},
                {"passageId", material.passages.front().id()}, {"factIds", Json::array()}, {"rationale", "颈部血管破裂"}}});
            const bool accepted = confirmModelClause(standard, material, evidence, "5.5.1.a", checks, true).status == "preliminary";
            if (accepted == linked) {
                std::cerr << "A specific standard alias may narrow an unlinked broad conflict only\n";
                ++failures;
            }
        }
    }
    {
        Evidence evidence;
        Fact narrow{};
        narrow.id = "F1"; narrow.field = "clinical_finding"; narrow.value = "纵隔血肿";
        narrow.evidence = "纵隔血肿"; narrow.source = "description"; narrow.event = "E1";
        narrow.eligible = true; narrow.certainty = "reported";
        Fact broad = narrow;
        broad.id = "F2"; broad.evidence = "纵隔血肿另有股骨骨折须手术治疗";
        evidence.facts = {narrow, broad};
        mergeClinicalFindings(evidence);
        if (evidence.facts.size() != 2) {
            std::cerr << "Overlapping quotations must not merge distinct evidence scopes\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("2020年1月1日车祸致左膝骨折。2022年2月2日车祸致右眼球挫伤。")}};
        Material material(sources, "2022-02-02");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        bool oldEligible = false, currentEligible = false;
        for (const auto& fact : evidence.facts) {
            oldEligible |= fact.eligible && contains(fact.evidence, "左膝骨折");
            currentEligible |= fact.eligible && contains(fact.evidence, "右眼球挫伤");
        }
        if (material.selectedEvent.empty() || oldEligible || !currentEligible) {
            std::cerr << "Only the selected injury event may supply grading evidence\n";
            ++failures;
        }
        Material unmatched(sources, "2021-03-04");
        if (unmatched.reviewReason.empty() || unmatched.passages.size() != material.passages.size()) {
            std::cerr << "An unmatched selected date must require event review\n";
            ++failures;
        }
    }
    {
        std::vector<Source> multiple{{"description", normalize("本次车祸致左膝骨折。另一次事故致右眼挫伤。")}};
        std::vector<Source> negative{{"description", normalize("本次车祸致左膝骨折。否认再次受伤。")}};
        Material ambiguous(multiple, ""), single(negative, "");
        if (ambiguous.reviewReason.empty() || !single.reviewReason.empty()) {
            std::cerr << "An undated second injury requires scope review only when asserted\n";
            ++failures;
        }
    }
    {
        std::vector<Source> sources{{"description", normalize("右膝骨折后活动受限。")}};
        Material material(sources, "");
        Evidence evidence;
        Fact fact{};
        fact.id = "F1"; fact.field = "diagnosis"; fact.evidence = material.passages.front().text;
        fact.source = "description"; fact.event = material.passages.front().event; fact.injuryEntity = "I1";
        fact.eligible = true; fact.certainty = "reported";
        fact.attributes["anatomy"] = "右膝"; fact.attributes["injury"] = "骨折";
        fact.refs = Json::array({{{"passageId", material.passages.front().id()}}});
        evidence.facts = {fact};
        const auto id = recordSemanticQuote(evidence, material, "右膝骨折", material.passages.front().id());
        auto found = std::find_if(evidence.facts.begin(), evidence.facts.end(), [&](const Fact& f) { return f.id == id; });
        if (found == evidence.facts.end() || found->evidence != "右膝骨折" || found->injuryEntity != "I1" ||
            std::find(found->parents.begin(), found->parents.end(), "F1") == found->parents.end()) {
            std::cerr << "A specific anatomical and injury span should retain its established parent\n";
            ++failures;
        }
    }
    {
        Material material(std::vector<Source>{{"description", normalize("右膝关节未见骨折。")}}, "");
        Evidence evidence;
        Json candidates = Json::array({{{"clauseId", "C"}, {"text", "右膝关节骨折"},
            {"logic", {{"op", "condition"}, {"conditionId", "C:0"}, {"text", "右膝关节骨折"},
                       {"state", "unknown"}, {"locked", false}, {"factIds", Json::array()}}}}});
        Json checks = Json::array({{{"conditionId", "C:0"}, {"status", "contradicted"},
            {"relation", "contradiction"}, {"quote", "未见骨折"}, {"passageId", material.passages.front().id()},
            {"factIds", Json::array()}, {"rationale", "右膝检查未见骨折"}}});
        Fact negative{};
        negative.id = "F1"; negative.certainty = "excluded"; negative.field = "diagnosis";
        negative.evidence = "右膝关节未见骨折"; negative.source = "description";
        evidence.facts.push_back(negative);
        if (exclusionScope(candidates, Json::array(), &evidence).empty()) {
            std::cerr << "Negative examination findings must initiate exclusion review\n";
            ++failures;
        }
        if (confirmExclusions(material, candidates, checks, &evidence, true)) {
            std::cerr << "A local examination cannot establish whole-case coverage\n";
            ++failures;
        }
        Material whole(std::vector<Source>{{"description", normalize("右膝关节未见骨折。全身检查未见损伤。")}}, "");
        if (!confirmExclusions(whole, candidates, checks, &evidence, true)) {
            std::cerr << "Verified negative examination coverage must not require a positive injury entity\n";
            ++failures;
        }
        checks[0]["quote"] = "不能排除骨折";
        if (confirmExclusions(material, candidates, checks, &evidence, true)) {
            std::cerr << "Unverified negative coverage must remain unknown\n";
            ++failures;
        }
    }
    {
        std::vector<Source> sources{{"description", normalize("左膝损伤。右膝未见骨折。")}};
        Material material(sources, "");
        Evidence evidence;
        Fact positive{};
        positive.id = "F1"; positive.event = "E1"; positive.injuryEntity = "I1";
        positive.eligible = true; positive.evidence = "左膝损伤";
        Fact negative = positive;
        negative.id = "F2"; negative.injuryEntity = "I2"; negative.eligible = false;
        negative.certainty = "excluded"; negative.evidence = "右膝未见骨折";
        evidence.facts = {positive, negative};
        Json candidates = Json::array({{{"reviewOnly", false}, {"logic", {{"op", "all"}, {"children", Json::array({
            {{"op", "condition"}, {"state", "satisfied"}, {"locked", true}, {"factIds", Json::array({"F1"})}},
            {{"op", "condition"}, {"state", "contradicted"}, {"locked", true}, {"factIds", Json::array({"F2"})}}
        })}}}}});
        const bool separate = confirmExclusions(material, candidates, Json::array(), &evidence);
        evidence.facts[1].injuryEntity = "I1";
        if (separate || !confirmExclusions(material, candidates, Json::array(), &evidence)) {
            std::cerr << "An exclusion for another injury cannot exclude the supported injury\n";
            ++failures;
        }
        const bool covered = confirmExclusions(material, candidates, Json::array(), &evidence, true);
        Fact age{};
        age.id = "F-age"; age.field = "age_at_injury_years"; age.eligible = true;
        evidence.facts.push_back(age);
        candidates[0]["logic"]["children"].push_back({{"op", "condition"}, {"state", "satisfied"},
            {"locked", true}, {"factIds", Json::array({"F-age"})}});
        if (!confirmExclusions(material, candidates, Json::array(), &evidence, true)) {
            std::cerr << "An age condition must not require an injury-linked exclusion\n";
            ++failures;
        }
        Fact other = positive;
        other.id = "F3"; other.injuryEntity = "I3"; other.evidence = "前臂损伤";
        evidence.facts.push_back(other);
        Json validation = Json::array();
        if (!covered || confirmExclusions(material, candidates, Json::array(), &evidence, true, &validation) ||
            validation.empty() || validation.front().value("reason", "") != "uncovered_injury") {
            std::cerr << "Global exclusion must cover every established injury\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"肝功能轻度损害", false}, {"肝功能重度损害", true}}) {
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            Evidence evidence;
            Json checks = Json::array({{{"status", "satisfied"}, {"quote", quote},
                {"conditionId", "5.7.1.a:0"}, {"passageId", material.passages.front().id()},
                {"factIds", Json::array()}, {"rationale", "肝功能损害程度"}, {"relation", "synonym"}}});
            if ((confirmModelClause(standard, material, evidence, "5.7.1.a", checks, true).status == "preliminary") != expected) {
                std::cerr << "Explicit severity must agree with the clause\n";
                ++failures;
            }
        }
        std::vector<Source> sources{{"description", normalize("肝功能轻度损害。")}};
        Material material(sources, "");
        Evidence evidence;
        Fact fact{};
        fact.id = "F1"; fact.field = "clinical_finding"; fact.value = "肝功能损害（重度）";
        fact.evidence = "肝功能轻度损害"; fact.source = "description"; fact.event = "E1";
        fact.eligible = true; fact.certainty = "reported";
        evidence.facts = {fact};
        if (checkClause(standard, "5.7.1.a", material, evidence) == true) {
            std::cerr << "A normalized value cannot override contradictory source severity\n";
            ++failures;
        }
    }
    {
        Evidence evidence;
        Fact a{};
        a.id = "F1"; a.field = "diagnosis"; a.value = "左膝骨折"; a.evidence = "左膝骨折";
        a.source = "description"; a.event = "E1"; a.injuryEntity = "batch:I1";
        a.eligible = true; a.certainty = "reported";
        a.attributes["anatomy"] = "左膝"; a.attributes["injury"] = "骨折";
        Fact b = a;
        Fact localized = a;
        localized.value = localized.evidence = "左膝关节骨折";
        localized.attributes["anatomy"] = "左膝关节";
        localized.injuryEntity = "description:0:I1";
        localized.refs = Json::array({{{"normalizedStart", 0}, {"normalizedEnd", 6}}});
        b = localized; b.id = "F2"; b.field = "clinical_finding"; b.injuryEntity = "description:1:I1";
        evidence.facts = {localized, b};
        mergeClinicalFindings(evidence);
        if (evidence.facts[0].injuryEntity.empty() || evidence.facts[0].injuryEntity != evidence.facts[1].injuryEntity) {
            std::cerr << "The same localized source occurrence must link across extraction batches\n";
            ++failures;
        }
        b.refs = Json::array({{{"normalizedStart", 20}, {"normalizedEnd", 26}}});
        evidence.facts = {localized, b};
        mergeClinicalFindings(evidence);
        if (!evidence.facts[0].injuryEntity.empty() && evidence.facts[0].injuryEntity == evidence.facts[1].injuryEntity) {
            std::cerr << "Repeated findings at different positions must remain independent\n";
            ++failures;
        }
        b = a;
        b.id = "F2"; b.value = "右眼挫伤"; b.evidence = "右眼挫伤";
        b.attributes["anatomy"] = "右眼"; b.attributes["injury"] = "挫伤";
        evidence.facts = {a, b};
        mergeClinicalFindings(evidence);
        if (std::any_of(evidence.facts.begin(), evidence.facts.end(), [](const Fact& f) { return !f.injuryEntity.empty(); })) {
            std::cerr << "A model ID cannot override conflicting injury attributes\n";
            ++failures;
        }
        b = a; b.id = "F2"; b.field = "functional_impairment"; b.value = "活动受限";
        b.evidence = "左膝活动受限"; b.attributes["injury"] = "骨折";
        evidence.facts = {a, b};
        mergeClinicalFindings(evidence);
        if (std::any_of(evidence.facts.begin(), evidence.facts.end(), [](const Fact& f) { return !f.injuryEntity.empty(); })) {
            std::cerr << "Matching model labels cannot replace a shared injury statement\n";
            ++failures;
        }
        a.evidence = "左膝骨折，右眼视力下降";
        b.value = "视力下降"; b.evidence = a.evidence; b.attributes = Json::object();
        evidence.facts = {a, b};
        mergeClinicalFindings(evidence);
        if (std::any_of(evidence.facts.begin(), evidence.facts.end(), [](const Fact& f) { return !f.injuryEntity.empty(); })) {
            std::cerr << "A broad quotation cannot link unrelated statements\n";
            ++failures;
        }
        a.evidence = "左膝骨折致活动受限";
        b.value = "活动受限"; b.evidence = "活动受限"; b.attributes = Json::object();
        evidence.facts = {a, b};
        mergeClinicalFindings(evidence);
        if (std::any_of(evidence.facts.begin(), evidence.facts.end(), [](const Fact& f) { return f.injuryEntity.empty(); })) {
            std::cerr << "Consistent injury attributes should retain the association\n";
            ++failures;
        }
        {
            Fact diagnosis = a, consequence = b;
            diagnosis.evidence = "左膝骨折";
            diagnosis.refs = Json::array({{{"normalizedStart", 0}, {"normalizedEnd", 4}}});
            consequence.evidence = "左膝活动受限系该骨折所致";
            consequence.refs = Json::array({{{"normalizedStart", 5}, {"normalizedEnd", 17}}});
            Evidence explicitLink;
            explicitLink.facts = {diagnosis, consequence};
            mergeClinicalFindings(explicitLink);
            if (explicitLink.facts[0].injuryEntity.empty() ||
                explicitLink.facts[0].injuryEntity != explicitLink.facts[1].injuryEntity) {
                std::cerr << "An explicit localized causal reference should preserve the injury link\n";
                ++failures;
            }
            Fact another = diagnosis;
            another.id = "F3"; another.injuryEntity = "batch:I2";
            another.refs = Json::array({{{"normalizedStart", 20}, {"normalizedEnd", 24}}});
            Evidence ambiguousLink;
            ambiguousLink.facts = {diagnosis, consequence, another};
            mergeClinicalFindings(ambiguousLink);
            if (!ambiguousLink.facts[0].injuryEntity.empty() &&
                ambiguousLink.facts[0].injuryEntity == ambiguousLink.facts[1].injuryEntity) {
                std::cerr << "An ambiguous causal reference must remain unlinked\n";
                ++failures;
            }
            diagnosis.refs = Json::array({{{"positions", Json::array({
                {{"normalizedStart", 0}, {"normalizedEnd", 4}},
                {{"normalizedStart", 20}, {"normalizedEnd", 24}}})}}});
            consequence.evidence = "左膝骨折致活动受限";
            consequence.refs = Json::array({{{"normalizedStart", 0}, {"normalizedEnd", 9}}});
            Evidence repeated;
            repeated.facts = {diagnosis, consequence};
            mergeClinicalFindings(repeated);
            if (!repeated.facts[0].injuryEntity.empty() &&
                repeated.facts[0].injuryEntity == repeated.facts[1].injuryEntity) {
                std::cerr << "Repeated source occurrences cannot establish a unique injury link\n";
                ++failures;
            }
            Fact first = diagnosis, firstFunction = consequence, second = diagnosis, secondFunction = consequence;
            first.evidence = second.evidence = "左膝骨折致活动受限";
            firstFunction.evidence = secondFunction.evidence = "活动受限";
            first.refs = Json::array({{{"normalizedStart", 0}, {"normalizedEnd", 9}}});
            firstFunction.refs = Json::array({{{"normalizedStart", 5}, {"normalizedEnd", 9}}});
            second.id = "F3"; secondFunction.id = "F4";
            second.refs = Json::array({{{"normalizedStart", 20}, {"normalizedEnd", 29}}});
            secondFunction.refs = Json::array({{{"normalizedStart", 25}, {"normalizedEnd", 29}}});
            Evidence components;
            components.facts = {first, firstFunction, second, secondFunction};
            mergeClinicalFindings(components);
            const auto& f = components.facts;
            if (f.size() != 4 || f[0].injuryEntity.empty() || f[2].injuryEntity.empty() ||
                f[0].injuryEntity != f[1].injuryEntity || f[2].injuryEntity != f[3].injuryEntity ||
                f[0].injuryEntity == f[2].injuryEntity) {
                std::cerr << "Independent witnessed components must survive an incorrect shared model ID\n";
                ++failures;
            }
            second.value = "右眼挫伤"; second.evidence = "右眼挫伤致视力下降";
            second.attributes = {{"anatomy", "右眼"}, {"injury", "挫伤"}};
            secondFunction.value = secondFunction.evidence = "视力下降";
            Evidence conflictingComponents;
            conflictingComponents.facts = {first, firstFunction, second, secondFunction};
            mergeClinicalFindings(conflictingComponents);
            const auto& split = conflictingComponents.facts;
            if (split.size() != 4 || split[0].injuryEntity.empty() || split[2].injuryEntity.empty() ||
                split[0].injuryEntity != split[1].injuryEntity || split[2].injuryEntity != split[3].injuryEntity ||
                split[0].injuryEntity == split[2].injuryEntity) {
                std::cerr << "Conflicting injury attributes must not erase independent witnessed links\n";
                ++failures;
            }
        }
        a.evidence = "左膝开放性粉碎性骨折"; a.attributes["injury"] = "开放性骨折";
        b.evidence = a.evidence; b.attributes["injury"] = "粉碎性骨折";
        evidence.facts = {a, b};
        mergeClinicalFindings(evidence);
        if (std::any_of(evidence.facts.begin(), evidence.facts.end(), [](const Fact& f) { return f.injuryEntity.empty(); })) {
            std::cerr << "Compatible fracture qualifiers must retain the injury link\n";
            ++failures;
        }
        b.evidence = "左膝闭合性骨折"; b.attributes["injury"] = "闭合性骨折";
        evidence.facts = {a, b};
        mergeClinicalFindings(evidence);
        if (std::any_of(evidence.facts.begin(), evidence.facts.end(), [](const Fact& f) { return !f.injuryEntity.empty(); })) {
            std::cerr << "Conflicting fracture qualifiers must not share an injury link\n";
            ++failures;
        }
        a.evidence = "左膝骨折"; a.attributes["injury"] = "骨折";
        b.evidence = "另见左膝骨折"; b.attributes["injury"] = "骨折";
        evidence.facts = {a, b};
        mergeClinicalFindings(evidence);
        if (std::any_of(evidence.facts.begin(), evidence.facts.end(), [](const Fact& f) { return !f.injuryEntity.empty(); })) {
            std::cerr << "Explicitly separate injuries cannot share a proposed model ID\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"肺炎导致吞咽功能障碍", false}, {"咽部损伤后遗留吞咽功能障碍", true}}) {
            std::vector<Source> sources{{"description", normalize("咽部损伤。" + quote + "。只能进流食。")}};
            Material material(sources, "");
            Evidence evidence;
            auto fact = [](const std::string& id, const std::string& text) {
                Fact f{};
                f.id = id; f.field = "clinical_finding"; f.value = text; f.evidence = text;
                f.source = "description"; f.event = "E1"; f.injuryEntity = "I1";
                f.eligible = true; f.certainty = "reported";
                return f;
            };
            evidence.facts = {fact("F1", "咽部损伤"), fact("F2", quote), fact("F3", "只能进流食")};
            evidence.facts[1].value = "遗留吞咽功能障碍";
            Json checks = Json::array({{{"status", "satisfied"}, {"quote", quote},
                {"conditionId", "5.5.2.e:2"}, {"passageId", material.passages[1].id()},
                {"factIds", Json::array()}, {"rationale", "吞咽功能与损伤关系"}, {"relation", "causal"}}});
            const bool accepted = confirmModelClause(standard, material, evidence, "5.5.2.e", checks, true).status == "preliminary";
            if (accepted != expected) {
                std::cerr << "Causal support must refer to the injury, not another disease\n";
                ++failures;
            }
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"左侧听小骨骨折", true}, {"左侧听小骨脱位", false},
                 {"左侧听小骨脱位伴右侧肋骨骨折", false},
                 {"左侧听小骨脱位、右侧肋骨骨折", false},
                 {"左侧听小骨脱位伴骨折", false},
                 {"左侧听小骨骨折伴脱位", true},
                 {"左侧听小骨骨折伴右侧肋骨脱位", true}}) {
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            Evidence evidence;
            Json checks = Json::array({{{"status", "satisfied"}, {"quote", quote},
                {"conditionId", "5.3.4.b:0"}, {"passageId", material.passages.front().id()},
                {"factIds", Json::array()}, {"rationale", "听小骨骨折"}, {"relation", "direct"}}});
            if ((confirmModelClause(standard, material, evidence, "5.3.4.b", checks, true).status == "preliminary") != expected) {
                std::cerr << "Direct clinical correspondence must retain anatomy and injury type\n";
                ++failures;
            }
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("本次外伤后检查明确外伤性脑脓肿。左眼球挫伤。")}};
        Material material(sources, "");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        Strings ids;
        Json stages, deferred = Json::array();
        evidenceCandidates(standard, material, evidence, ids, &stages, &deferred);
        std::set<std::string> available(ids.begin(), ids.end());
        for (const auto& candidate : deferred) available.insert(candidate.at("clauseId").get<std::string>());
        for (const auto& filtered : stages.at("filteredClauses")) available.insert(filtered.at("clauseId").get<std::string>());
        if (deferred.empty() || !available.count("5.1.2.j") ||
            available.size() != stages.at("candidateClauseIds").size()) {
            std::cerr << "Deferred candidates must remain available for expansion\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"牙齿脱落三枚", true}, {"牙齿脱落一枚", false}, {"牙齿未脱落三枚", false}}) {
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            Evidence evidence;
            Json checks = Json::array({{{"status", "satisfied"}, {"quote", quote},
                {"conditionId", "5.2.4.q:0"}, {"passageId", material.passages.front().id()},
                {"factIds", Json::array()}, {"rationale", "牙齿脱落数量"}, {"relation", "direct"}}});
            if ((confirmModelClause(standard, material, evidence, "5.2.4.q", checks, true).status == "preliminary") != expected) {
                std::cerr << "Targeted count extraction must respect units and polarity\n";
                ++failures;
            }
        }
    }
    {
        auto standard = catalog("injury");
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.3.4.b")
                clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                    {"op", "condition"}, {"sourceText", "开放性颞骨骨折"}, {"conditionText", "开放性颞骨骨折"},
                    {"factMatch", {{"field", "clinical_finding"}, {"values", Json::array({"开放性颞骨骨折"})}}}
                }}};
        for (const auto& [quote, objectiveExpected, semanticExpected] :
             std::vector<std::tuple<std::string, bool, bool>>{
                 {"颞骨开放性骨折", true, true}, {"颞骨闭合性骨折", false, false}, {"颞骨骨折", false, false},
                 {"颞骨骨折端与外界相通", false, true}, {"颞骨骨折端未与外界相通", false, false},
                 {"颞骨骨折伴皮肤伤口", false, false}, {"颞骨非开放性骨折", false, false}}) {
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            Evidence evidence;
            Fact fact{};
            fact.id = "F1"; fact.field = "clinical_finding"; fact.value = "开放性颞骨骨折";
            fact.evidence = quote; fact.source = "description"; fact.event = "E1";
            fact.eligible = true; fact.certainty = "reported";
            evidence.facts = {fact};
            const bool objective = checkClause(standard, "5.3.4.b", material, evidence) == true;
            Json checks = Json::array({{{"status", "satisfied"}, {"quote", quote},
                {"conditionId", "5.3.4.b:0"}, {"passageId", material.passages.front().id()},
                {"factIds", Json::array()}, {"rationale", "骨折性质"}, {"relation", "synonym"}}});
            bool semanticResult = confirmModelClause(standard, material, evidence, "5.3.4.b", checks, true).status == "preliminary";
            if (objective != objectiveExpected || semanticResult != semanticExpected) {
                std::cerr << "Explicit fracture qualifiers cannot be overridden by normalized values\n";
                ++failures;
            }
        }
    }
    {
        auto standard = catalog("injury");
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.3.4.b")
                clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                    {"op", "condition"}, {"sourceText", "肩关节脱位"}, {"conditionText", "损伤致肩关节脱位"},
                    {"factMatch", {{"field", "clinical_finding"}, {"values", Json::array({"肩关节脱位"})}}}
                }}};
        for (const auto& [text, quote, expected] :
             std::vector<std::tuple<std::string, std::string, bool>>{
                 {"外伤致右肩关节脱位。", "右肩关节脱位", true},
                 {"车祸致右肩关节脱位。", "右肩关节脱位", true},
                 {"并非外伤致右肩关节脱位。", "右肩关节脱位", false},
                 {"外伤致左手骨折，右肩关节脱位。", "右肩关节脱位", false}}) {
            std::vector<Source> sources{{"description", normalize(text)}};
            Material material(sources, "");
            Evidence evidence;
            Json checks = Json::array({{{"status", "satisfied"}, {"quote", quote},
                {"conditionId", "5.3.4.b:0"}, {"passageId", material.passages.front().id()},
                {"factIds", Json::array()}, {"rationale", "伤因与脱位的关系"}, {"relation", "causal"}}});
            if ((confirmModelClause(standard, material, evidence, "5.3.4.b", checks, true).status == "preliminary") != expected) {
                std::cerr << "Explicit injury causation must remain local and affirmative: " << text << "\n";
                ++failures;
            }
        }
        {
            std::vector<Source> sources{{"description", normalize("外伤致右肩关节脱位。")}};
            Material material(sources, "");
            Evidence evidence;
            Json positive = {{"status", "satisfied"}, {"quote", "右肩关节脱位"},
                {"conditionId", "5.3.4.b:0"}, {"passageId", material.passages.front().id()},
                {"factIds", Json::array()}, {"relation", "causal"}, {"rationale", "原文明确伤因"}};
            Json negative = positive;
            negative["status"] = "contradicted";
            negative["relation"] = "contradiction";
            negative["quote"] = "未见右肩关节脱位";
            for (const auto& checks : {Json::array({positive, negative}), Json::array({negative, positive})})
                if (confirmModelClause(standard, material, evidence, "5.3.4.b", checks, true).status != "preliminary") {
                    std::cerr << "Ungrounded counterevidence must not override grounded support\n";
                    ++failures;
                }
            Json conflict = positive;
            conflict["status"] = "conflict";
            conflict["relation"] = "conflict";
            if (confirmModelClause(standard, material, evidence, "5.3.4.b",
                                   Json::array({positive, conflict}), true).status == "preliminary") {
                std::cerr << "Grounded conflict must require review\n";
                ++failures;
            }
            for (auto& clause : standard.document["clauses"]) {
                if (clause.at("id") != "5.3.4.b") continue;
                auto& logic = clause["conditionLogic"]["logic"];
                const auto leaf = logic;
                logic = {{"op", "any"}, {"children", Json::array({leaf, leaf})}};
                auto alternative = positive;
                alternative["conditionId"] = "5.3.4.b:1";
                if (confirmModelClause(standard, material, evidence, "5.3.4.b",
                                       Json::array({conflict, alternative}), true).status != "preliminary") {
                    std::cerr << "A conflicted alternative must not invalidate an independent complete path\n";
                    ++failures;
                }
                auto opposing = positive;
                opposing["status"] = "contradicted";
                opposing["relation"] = "contradiction";
                if (confirmModelClause(standard, material, evidence, "5.3.4.b",
                                       Json::array({positive, opposing, alternative}), true).status != "preliminary") {
                    std::cerr << "Opposing witnesses must remain scoped to their alternative\n";
                    ++failures;
                }
                logic = leaf;
            }
        }
        {
            std::vector<Source> sources{{"description", normalize("右肩关节脱位。并非外伤致右肩关节脱位。")}};
            Material material(sources, "");
            Evidence evidence;
            const auto passage = [&](const std::string& quote) {
                for (const auto& p : material.passages) if (contains(p.text, quote)) return p.id();
                return std::string{};
            };
            Json checks = Json::array({
                {{"status", "satisfied"}, {"quote", "右肩关节脱位"}, {"conditionId", "5.3.4.b:0"},
                 {"passageId", passage("右肩关节脱位")}, {"factIds", Json::array()}, {"relation", "causal"}},
                {{"status", "contradicted"}, {"quote", "并非外伤致右肩关节脱位"}, {"conditionId", "5.3.4.b:0"},
                 {"passageId", passage("并非外伤致右肩关节脱位")}, {"factIds", Json::array()}, {"relation", "contradiction"}}});
            auto result = confirmModelClause(standard, material, evidence, "5.3.4.b", checks, true);
            const auto trace = result.diagnostics.value("conditionValidation", Json::array());
            if (result.status == "preliminary" || std::any_of(trace.begin(), trace.end(), [](const Json& item) {
                    return item.value("reason", "") == "duplicate_condition_id";
                })) {
                std::cerr << "An unproved causal proposal must not conflict with a causal counterexample\n";
                ++failures;
            }
        }
    }
    {
        auto standard = catalog("injury");
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"右股骨粉碎性骨折", false}, {"右股骨骨折可能不愈合", false},
                 {"右股骨骨折不愈合", true}}) {
            for (const std::string relation : {"direct", "subtype"}) {
                std::vector<Source> sources{{"description", normalize(quote)}};
                Material material(sources, "");
                Evidence evidence;
                Json checks = Json::array({{{"status", "satisfied"}, {"quote", quote},
                    {"conditionId", "5.9.2.l:0"}, {"passageId", material.passages.front().id()},
                    {"factIds", Json::array()}, {"rationale", "核对骨折愈合状态"}, {"relation", relation}}});
                if ((confirmModelClause(standard, material, evidence, "5.9.2.l", checks, true).status == "preliminary") != expected) {
                    std::cerr << "Fracture complications require an actual finding: " << quote << "\n";
                    ++failures;
                }
            }
        }
    }
    {
        for (const auto& [text, quote, expected] :
             std::vector<std::tuple<std::string, std::string, bool>>{
                 {"右股骨骨折不愈合风险较高。", "右股骨骨折不愈合", false},
                 {"右股骨骨折有形成假关节的风险。", "假关节", false},
                 {"右股骨骨折已形成假关节。", "假关节", true},
                 {"右股骨骨折有感染风险。", "右股骨骨折", true}}) {
            std::vector<Source> sources{{"description", normalize(text)}};
            Material material(sources, "");
            Evidence evidence;
            const auto id = recordSemanticQuote(evidence, material, quote, material.passages.front().id());
            if ((!id.empty()) != expected) {
                std::cerr << "Risk qualifiers must apply to the quoted finding: " << text << "\n";
                ++failures;
            }
        }
    }
    {
        auto standard = catalog("injury");
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.3.4.b")
                clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                    {"op", "condition"}, {"sourceText", "膝关节功能障碍"}, {"conditionText", "膝关节功能障碍"},
                    {"factMatch", {{"field", "functional_impairment"}, {"values", Json::array({"膝关节功能障碍"})}}}
                }}};
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"右膝关节骨折", false}, {"右膝关节活动正常", false}, {"右膝关节活动受限", true}}) {
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            Evidence evidence;
            Json checks = Json::array({{{"status", "satisfied"}, {"quote", quote},
                {"conditionId", "5.3.4.b:0"}, {"passageId", material.passages.front().id()},
                {"factIds", Json::array()}, {"rationale", "关节功能表现"}, {"relation", "subtype"}}});
            if ((confirmModelClause(standard, material, evidence, "5.3.4.b", checks, true).status == "preliminary") != expected) {
                std::cerr << "Structural injury cannot prove functional impairment: " << quote << "\n";
                ++failures;
            }
        }
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.3.4.b")
                clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                    {"op", "condition"}, {"sourceText", "膝关节无功能障碍"}, {"conditionText", "膝关节无功能障碍"},
                    {"factMatch", {{"field", "functional_impairment"}, {"values", Json::array({"膝关节无功能障碍"})}}}
                }}};
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"右膝关节骨折", false}, {"右膝关节活动受限", false}, {"右膝关节活动正常", true},
                 {"右膝关节未见功能障碍", true}, {"右膝关节无功能障碍", true},
                 {"并非右膝关节无功能障碍", false}, {"未见无功能障碍", false}}) {
          for (const std::string relation : {"direct", "subtype"}) {
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            Evidence evidence;
            Json checks = Json::array({{{"status", "satisfied"}, {"quote", quote},
                {"conditionId", "5.3.4.b:0"}, {"passageId", material.passages.front().id()},
                {"factIds", Json::array()}, {"rationale", "关节功能状态"}, {"relation", relation}}});
            if ((confirmModelClause(standard, material, evidence, "5.3.4.b", checks, true).status == "preliminary") != expected) {
                std::cerr << "Absence of functional impairment needs evidence: " << quote << "\n";
                ++failures;
            }
          }
        }
        {
            const std::string quote = "右膝关节未见功能障碍";
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            Evidence evidence;
            Fact fact{};
            fact.id = "F1"; fact.field = "functional_impairment"; fact.certainty = "excluded";
            fact.evidence = quote; fact.source = "description"; fact.event = material.passages.front().event;
            fact.refs = Json::array({{{"passageId", material.passages.front().id()}}});
            evidence.facts.push_back(fact);
            Json checks = Json::array({{{"status", "satisfied"}, {"quote", quote},
                {"conditionId", "5.3.4.b:0"}, {"passageId", material.passages.front().id()},
                {"factIds", Json::array({"F1"})}, {"rationale", "明确未见功能障碍"}, {"relation", "direct"}}});
            if (confirmModelClause(standard, material, evidence, "5.3.4.b", checks, true).status != "preliminary") {
                std::cerr << "An explicitly excluded impairment can support an absence condition\n";
                ++failures;
            }
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("未见眶内壁骨折。左眶内壁挫伤。")}};
        Material material(sources, "");
        Evidence evidence;
        Fact negative{};
        negative.id = "F1"; negative.field = "clinical_finding"; negative.evidence = "未见眶内壁骨折";
        negative.source = "description"; negative.event = "E1"; negative.injuryEntity = "I1";
        negative.certainty = "excluded";
        evidence.facts.push_back(negative);
        const auto excluded = checkClause(standard, "5.2.5.d", material, evidence);
        Fact other{};
        other.id = "F2"; other.field = "clinical_finding"; other.evidence = "左眶内壁挫伤";
        other.source = "description"; other.event = "E2"; other.injuryEntity = "I2";
        other.eligible = true; other.certainty = "reported";
        evidence.facts.push_back(other);
        if (excluded != false || checkClause(standard, "5.2.5.d", material, evidence).has_value()) {
            std::cerr << "A negative finding must not exclude a separate injury\n";
            ++failures;
        }
        evidence.facts.front().injuryEntity.clear();
        if (checkClause(standard, "5.2.5.d", material, evidence).has_value()) {
            std::cerr << "An unbound negative must not exclude an identified injury\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("左眶内壁骨折。右眶内壁未见骨折。右眶内壁骨折。右眶内壁未见积液。")}};
        Material material(sources, "");
        Evidence evidence;
        Fact positive{};
        positive.id = "F1"; positive.field = "clinical_finding"; positive.value = "左眶内壁骨折";
        positive.evidence = "左眶内壁骨折"; positive.source = "description"; positive.event = "E1";
        positive.injuryEntity = "I1"; positive.eligible = true; positive.certainty = "reported";
        positive.refs = Json::array({{{"passageId", material.passages[0].id()}}});
        Fact negative = positive;
        negative.id = "F2"; negative.evidence = "右眶内壁未见骨折"; negative.injuryEntity = "I2";
        negative.eligible = false; negative.certainty = "excluded";
        negative.refs = Json::array({{{"passageId", material.passages[1].id()}}});
        evidence.facts = {positive, negative};
        Json checks = Json::array();
        for (size_t i = 0; i < 2; ++i)
            checks.push_back({{"conditionId", "5.2.5.d:0"}, {"status", i ? "contradicted" : "satisfied"},
                {"relation", i ? "contradiction" : "direct"}, {"quote", evidence.facts[i].evidence},
                {"passageId", material.passages[i].id()}, {"factIds", Json::array()}, {"rationale", "核对侧别和损伤"}});
        const auto first = confirmModelClause(standard, material, evidence, "5.2.5.d", checks, true);
        auto withUnknown = checks;
        auto unknown = checks[0];
        unknown["status"] = "unknown"; unknown["relation"] = "unknown";
        withUnknown.insert(withUnknown.begin(), unknown);
        const auto unknownFirst = confirmModelClause(standard, material, evidence, "5.2.5.d", withUnknown, true);
        std::reverse(withUnknown.begin(), withUnknown.end());
        const auto unknownLast = confirmModelClause(standard, material, evidence, "5.2.5.d", withUnknown, true);
        std::reverse(checks.begin(), checks.end());
        const auto reversed = confirmModelClause(standard, material, evidence, "5.2.5.d", checks, true);
        evidence.facts[1].injuryEntity = "I1";
        const auto conflict = confirmModelClause(standard, material, evidence, "5.2.5.d", checks, true);
        evidence.facts[1].injuryEntity = "I2";
        Fact disputed = positive;
        disputed.id = "F3"; disputed.evidence = "右眶内壁骨折"; disputed.value = disputed.evidence;
        disputed.injuryEntity = "I2";
        disputed.refs = Json::array({{{"passageId", material.passages[2].id()}}});
        evidence.facts.push_back(disputed);
        auto extra = checks[1];
        extra["quote"] = disputed.evidence; extra["passageId"] = material.passages[2].id();
        checks.push_back(extra);
        std::swap(evidence.facts[0], evidence.facts[2]);
        const auto remaining = confirmModelClause(standard, material, evidence, "5.2.5.d", checks, true);
        auto unrelatedEvidence = evidence;
        Fact unrelated = negative;
        unrelated.id = "F4"; unrelated.evidence = "右眶内壁未见积液";
        unrelated.refs = Json::array({{{"passageId", material.passages[3].id()}}});
        unrelatedEvidence.facts.push_back(unrelated);
        auto unrelatedChecks = checks;
        for (auto& check : unrelatedChecks)
            if (check.at("status") == "contradicted") {
                check["quote"] = unrelated.evidence;
                check["passageId"] = material.passages[3].id();
            }
        const auto unrelatedResult = confirmModelClause(standard, material, unrelatedEvidence, "5.2.5.d", unrelatedChecks, true);
        bool disputedWitness = false;
        if (remaining.status == "preliminary") {
            const auto& ref = remaining.refs.front();
            auto inspect = [&](const Json& path) {
                for (const auto& condition : path)
                    for (const auto& id : condition.at("factIds")) disputedWitness |= id == "F3";
            };
            inspect(ref.at("conditions"));
            if (ref.contains("proofAlternatives"))
                for (const auto& path : ref.at("proofAlternatives")) inspect(path);
        }
        if (first.status != "preliminary" || unknownFirst.status != first.status || unknownLast.status != first.status ||
            reversed.status != "preliminary" || conflict.status == "preliminary" ||
            remaining.status != "preliminary" || disputedWitness || unrelatedResult.status == "preliminary") {
            std::cerr << "Opposing checks must respect distinct injury identities and input order\n";
            ++failures;
        }
    }
    {
        const auto& standard = catalog("injury");
        for (const auto& [text, expected] : std::vector<std::pair<std::string, bool>>{
                 {"左眶内壁骨折伴右眶内壁未见骨折。", true},
                 {"右眶内壁未见骨折，左眶内壁骨折。", true},
                 {"左眶内壁未见骨折，左眶内壁骨折。", false},
                 {"未见左眶内壁骨折。", false}, {"未见合并左眶内壁骨折。", false}}) {
            std::vector<Source> sources{{"description", normalize(text)}};
            Material material(sources, "");
            Evidence evidence;
            Fact fact{};
            fact.id = "F1"; fact.field = "clinical_finding"; fact.value = "左眶内壁骨折";
            fact.evidence = "左眶内壁骨折"; fact.source = "description"; fact.event = material.passages.front().event;
            fact.eligible = true; fact.certainty = "reported"; fact.injuryEntity = "I1";
            evidence.facts.push_back(fact);
            if ((checkClause(standard, "5.2.5.d", material, evidence) == true) != expected) {
                std::cerr << "Negation must apply to the quoted finding\n";
                return 1;
            }
        }
    }
    semantic("本次外伤后检查明确创伤性脑脓肿。", true);
    semantic("本次检查未见创伤性脑脓肿。", false);
    {
        const auto& standard = catalog("injury");
        for (const auto& [quote, expected] : std::vector<std::pair<std::string, bool>>{
                 {"本次外伤导致脑脓肿", true}, {"并非外伤导致脑脓肿", false},
                 {"本次外伤导致脑出血", false}}) {
            std::vector<Source> sources{{"description", normalize(quote)}};
            Material material(sources, "");
            Evidence evidence;
            Json checks = Json::array({{{"conditionId", "5.1.2.j:0"}, {"status", "satisfied"},
                {"relation", "subtype"}, {"quote", quote}, {"passageId", material.passages.front().id()},
                {"factIds", Json::array()}, {"rationale", "核对创伤因果"}}});
            if ((confirmModelClause(standard, material, evidence, "5.1.2.j", checks, true).status == "preliminary") != expected) {
                std::cerr << "A complete causal quotation must preserve its polarity\n";
                ++failures;
            }
        }
    }
    check("injury", "既往外伤性脑脓肿，本次外伤后检查正常。", "5.1.2.j", false);
    {
        const auto& standard = catalog("disability");
        for (const auto& [description, expected] : std::vector<std::pair<std::string, bool>>{
                 {"本次外伤后左膝关节活动度受限。关节功能丧失75%。右肘关节活动度受限。关节功能丧失80%。", true},
                 {"本次外伤后左膝关节活动度受限。关节功能丧失75%。左膝关节活动度受限。关节功能丧失75%。", false},
                 {"本次外伤后左膝关节活动度受限。关节功能丧失75%。右踝关节活动度受限。关节功能丧失80%。", false},
                 {"本次外伤后左膝关节活动度受限。关节功能丧失75%。左膝关节活动度受限。关节功能丧失60%。右肘关节活动度受限。关节功能丧失80%。", false},
                 {"本次外伤后左膝关节活动度受限。关节功能丧失75%。右肘关节活动度受限。关节功能丧失74%。", false}}) {
            std::vector<Source> sources{{"description", normalize(description)}};
            Material material(sources, "");
            auto evidence = verify(material, sources, Json::array(), true, &standard);
            if ((checkClause(standard, "5.7.6.4", material, evidence) == true) != expected) {
                std::cerr << "Distinct joint measurements must meet the threshold independently\n";
                return 1;
            }
            if (expected) {
                const auto decision = confirmModelClause(standard, material, evidence, "5.7.6.4", Json::array(), true);
                if (decision.status != "preliminary" ||
                    decision.refs.front().at("conditions").front().at("factIds").size() != 2) {
                    std::cerr << "Both joint witnesses must survive confirmation\n";
                    return 1;
                }
                for (auto& fact : evidence.facts)
                    if (fact.field == "joint_function_loss_percent" && fact.attributes.contains("anatomy") &&
                        contains(fact.attributes.at("anatomy").get<std::string>(), "右")) fact.event = "E2";
                if (checkClause(standard, "5.7.6.4", material, evidence) == true) {
                    std::cerr << "Joint measurements from separate events cannot be counted together\n";
                    return 1;
                }
            }
        }
    }
    {
        const auto& standard = catalog("disability");
        for (const auto& [description, high, low] : std::vector<std::tuple<std::string, bool, bool>>{
                 {"本次外伤后左肩关节活动度受限。关节功能丧失50%。左肘关节活动度受限。关节功能丧失50%。左腕关节活动度受限。关节功能丧失50%。", true, true},
                 {"本次外伤后左肩关节活动度受限。关节功能丧失50%。右肘关节活动度受限。关节功能丧失50%。左腕关节活动度受限。关节功能丧失50%。", false, false},
                 {"本次外伤后左侧肩关节活动度受限。关节功能丧失50%。左侧肘关节活动度受限。关节功能丧失50%。左侧腕关节活动度受限。关节功能丧失50%。", true, true},
                 {"本次外伤后左肩关节活动度受限。关节功能丧失25%。左肘关节活动度受限。关节功能丧失25%。左腕关节活动度受限。关节功能丧失25%。", false, true},
                 {"本次外伤后右髋关节活动度受限。关节功能丧失50%。右膝关节活动度受限。关节功能丧失50%。右踝关节活动度受限。关节功能丧失50%。", true, true}}) {
            std::vector<Source> sources{{"description", normalize(description)}};
            Material material(sources, "");
            auto evidence = verify(material, sources, Json::array(), true, &standard);
            if ((checkClause(standard, "5.8.6.10", material, evidence) == true) != high ||
                (checkClause(standard, "5.9.6.11", material, evidence) == true) != low) {
                std::cerr << "All joints must belong to the same limb and independently meet the threshold\n";
                return 1;
            }
        }
    }
    {
        const auto& standard = catalog("disability");
        std::vector<Source> sources{{"description", normalize("本次外伤后左肩关节活动度受限。关节功能丧失80%。"
            "左肘关节活动度受限。关节功能丧失80%。左腕关节活动度受限。关节功能丧失80%。")}};
        Material material(sources, "");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        const auto first = confirmModelClause(standard, material, evidence, "5.7.6.4", Json::array(), true);
        if (first.status != "preliminary" || first.refs.front().at("conditions").front().at("factIds").size() != 3 ||
            first.refs.front().contains("proofAlternatives")) {
            std::cerr << "Root distinct counts must retain the complete witness group without enumerating subsets\n";
            return 1;
        }
        const auto disputed = first.refs.front().at("conditions").front().at("factIds").front();
        evidence.conflicts.push_back({{"factIds", Json::array({disputed})}, {"reason", "test"}});
        const auto alternative = confirmModelClause(standard, material, evidence, "5.7.6.4", Json::array(), true);
        if (alternative.status != "preliminary" ||
            std::find(alternative.refs.front().at("conditions").front().at("factIds").begin(),
                      alternative.refs.front().at("conditions").front().at("factIds").end(), disputed) !=
                alternative.refs.front().at("conditions").front().at("factIds").end()) {
            std::cerr << "A disputed joint must leave other complete joint proofs available\n";
            return 1;
        }
        const auto secondDisputed = first.refs.front().at("conditions").front().at("factIds").at(1);
        evidence.conflicts.push_back({{"factIds", Json::array({secondDisputed})}, {"reason", "test"}});
        if (checkClause(standard, "5.7.6.4", material, evidence) == true ||
            confirmModelClause(standard, material, evidence, "5.7.6.4", Json::array(), true).status == "preliminary") {
            std::cerr << "Disputed joint witnesses cannot establish the minimum\n";
            return 1;
        }
    }
    {
        for (const auto& [source, expected] : std::vector<std::pair<std::string, std::string>>{
                 {"查体左膝活动受限。\n三、鉴定结论：十级伤残", "查体左膝活动受限。\n"},
                 {"左膝骨折。鉴定为十级伤残。", "左膝骨折。"},
                 {"影像检查。\n三、结论：左膝骨折。", "影像检查。\n三、结论：左膝骨折。"},
                 {"查体左膝活动受限。\n参考答案：十级伤残", "查体左膝活动受限。\n"},
                 {"影像示左膝骨折。\n标准原文：条款内容", "影像示左膝骨折。\n"},
                 {"查体活动受限。\n引用了标准条文", "查体活动受限。\n"},
                 {"影像检查。\n结论：左膝骨折。", "影像检查。\n结论：左膝骨折。"}}) {
            if (clinicalSourceText(source) != expected) {
                std::cerr << "Appraisal conclusions must be excluded while clinical findings remain available\n";
                return 1;
            }
        }
    }
    {
        const auto& standard = catalog("injury");
        std::vector<Source> sources{{"description", normalize("左眶内壁骨折。右眶内壁骨折。")}};
        Material material(sources, "");
        Evidence evidence;
        Fact left{};
        left.id = "F1"; left.field = "clinical_finding"; left.value = "左眶内壁骨折";
        left.evidence = "左眶内壁骨折"; left.source = "description"; left.event = "E1";
        left.injuryEntity = "I1"; left.eligible = true; left.certainty = "reported";
        auto right = left;
        right.id = "F2"; right.value = "右眶内壁骨折"; right.evidence = "右眶内壁骨折"; right.injuryEntity = "I2";
        evidence.facts = {left, right};
        evidence.conflicts.push_back({{"factIds", Json::array({"F1"})}, {"reason", "test"}});
        const bool independent = checkClause(standard, "5.2.5.d", material, evidence) == true;
        evidence.conflicts.push_back({{"factIds", Json::array({"F2"})}, {"reason", "test"}});
        if (!independent || checkClause(standard, "5.2.5.d", material, evidence) == true) {
            std::cerr << "Only independent undisputed findings may establish a condition\n";
            return 1;
        }
    }
    {
        const auto& standard = catalog("disability");
        std::vector<Source> sources{{"description", normalize("本次外伤后左膝关节功能丧失75%。右踝关节功能丧失50%。")}};
        Material material(sources, "");
        const auto evidence = verify(material, sources, Json::array(), true, &standard);
        if (checkClause(standard, "5.8.6.8", material, evidence) != true ||
            checkClause(standard, "5.9.6.10", material, evidence) == true ||
            checkClause(standard, "5.10.6.12", material, evidence) != true) {
            std::cerr << "Joint thresholds must use named measurements and exclude ankle from other joints\n";
            return 1;
        }
    }
    {
        const auto& standard = catalog("disability");
        std::vector<Source> sources{{"description", normalize("左膝关节功能丧失75%。右肘关节功能丧失20%待核。左膝关节功能丧失20%待核。")}};
        Material material(sources, "");
        Evidence evidence;
        Fact known{};
        known.id = "F1"; known.field = "joint_function_loss_percent"; known.value = 75;
        known.evidence = "左膝关节功能丧失75%"; known.source = "description"; known.event = "E1";
        known.injuryEntity = "I1"; known.eligible = true; known.certainty = "reported";
        known.number = 75; known.unit = "%";
        auto uncertain = known;
        uncertain.id = "F2"; uncertain.evidence = "右肘关节功能丧失20%"; uncertain.value = 20;
        uncertain.number = 20; uncertain.injuryEntity = "I2"; uncertain.eligible = false; uncertain.certainty = "uncertain";
        evidence.facts = {known, uncertain};
        const bool independent = checkClause(standard, "5.8.6.8", material, evidence) == true &&
            checkClause(standard, "5.9.6.9", material, evidence) == true &&
            checkClause(standard, "5.10.6.11", material, evidence) == true &&
            checkClause(standard, "5.9.6.10", material, evidence) != true;
        evidence.facts[1].eligible = true;
        evidence.facts[1].certainty = "reported";
        auto reportedSources = sources;
        reportedSources.front().text = "左膝关节功能丧失75%。右肘关节功能丧失20%。左膝关节功能丧失20%。";
        Material reported(reportedSources, "");
        const bool separateReadings = checkClause(standard, "5.8.6.8", reported, evidence) == true;
        evidence.facts[1].eligible = false;
        evidence.facts[1].certainty = "uncertain";
        evidence.facts[1].injuryEntity = "I1";
        evidence.facts[1].evidence = "左膝关节功能丧失20%";
        if (!independent || !separateReadings || checkClause(standard, "5.8.6.8", material, evidence) == true) {
            std::cerr << "Uncertain measurements must respect injury scope\n";
            return 1;
        }
        evidence.facts[1].eligible = true;
        evidence.facts[1].certainty = "reported";
        if (checkClause(standard, "5.8.6.8", reported, evidence) == true) {
            std::cerr << "Conflicting measurements of the same joint cannot establish a threshold\n";
            return 1;
        }
        evidence.facts[1].evidence = "膝关节功能丧失20%";
        evidence.facts[1].injuryEntity = "";
        auto unsidedSources = sources;
        unsidedSources.front().text += "膝关节功能丧失20%。";
        Material unsided(unsidedSources, "");
        if (checkClause(standard, "5.8.6.8", unsided, evidence) == true) {
            std::cerr << "An unsided conflicting joint measurement requires review\n";
            return 1;
        }
    }
    {
        Material material(std::vector<Source>{{"description", normalize("右股骨未见骨折。")}}, "");
        const Json leaf = {{"op", "condition"}, {"conditionId", "test:0"}, {"text", "右股骨骨折"},
                           {"state", "unknown"}, {"locked", true}, {"factIds", Json::array()}};
        const Json candidate = {{"clauseId", "test"}, {"text", "右股骨骨折"}, {"logic", leaf}};
        const Json check = {{"conditionId", "test:0"}, {"status", "contradicted"},
                            {"relation", "contradiction"}, {"quote", "右股骨未见骨折"},
                            {"passageId", material.passages.front().id()}, {"rationale", "原文明确排除右股骨骨折"}};
        if (!confirmExclusions(material, Json::array({candidate}), Json::array({check}), nullptr)) {
            std::cerr << "An explicit source contradiction must be checked for an unknown condition\n";
            return 1;
        }
        auto satisfied = candidate;
        satisfied["logic"]["state"] = "satisfied";
        Json validation = Json::array();
        if (confirmExclusions(material, Json::array({satisfied}), Json::array({check}), nullptr, false, &validation) ||
            validation.empty() || validation.at(0).at("conditions").at(0).value("conditionState", "") != "satisfied") {
            std::cerr << "A verified positive condition must not be silently excluded\n";
            return 1;
        }
    }
    {
        auto standard = catalog("injury");
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.9.2.l") {
                auto leaf = [](const std::string& text) -> Json {
                    return {{"op", "condition"}, {"sourceText", text}, {"conditionText", text}};
                };
                clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                    {"op", "any"}, {"children", Json::array({leaf("右股骨骨折"), leaf("左肱骨骨折")})}}}};
            }
        Material material(std::vector<Source>{{"description", normalize("右股骨未见骨折。")}}, "");
        Evidence evidence;
        Json checks = Json::array({{{"conditionId", "5.9.2.l:1"}, {"status", "contradicted"},
            {"relation", "contradiction"}, {"quote", "右股骨未见骨折"},
            {"passageId", material.passages.front().id()}, {"factIds", Json::array()},
            {"rationale", "原文明确排除右股骨骨折"}}});
        const auto result = confirmModelClause(standard, material, evidence, "5.9.2.l", checks, true);
        const auto rebindings = result.diagnostics.value("conditionRebindings", Json::array());
        if (rebindings.empty() || rebindings.at(0).value("to", "") != "5.9.2.l:0") {
            std::cerr << "A uniquely verified contradiction must bind to its matching sibling condition\n";
            return 1;
        }
    }
    {
        const auto& standard = catalog("injury");
        Material material(std::vector<Source>{{"description", normalize("左股骨头坏死。")}}, "");
        const std::vector<Source> sources{{"description", normalize("左股骨头坏死。")}};
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        Json checks = Json::array({{{"conditionId", "5.9.3.g:1"}, {"status", "contradicted"},
            {"relation", "contradiction"}, {"quote", "左股骨头坏死"},
            {"passageId", material.passages.front().id()}, {"factIds", Json::array()},
            {"rationale", "原文明确记载股骨头坏死"}}});
        const auto result = confirmModelClause(standard, material, evidence, "5.9.3.g", checks, true);
        const auto proofs = result.diagnostics.value("validatedConditionProofs", Json::array());
        if (std::none_of(proofs.begin(), proofs.end(), [](const Json& proof) {
                return proof.at("check").at("conditionId") == "5.9.3.g:1" &&
                       proof.at("state") == "contradicted" && !proof.at("facts").empty();
            })) {
            std::cerr << "A positive finding must retain a witness contradicting its negation\n";
            return 1;
        }
    }
    {
        auto standard = catalog("injury");
        for (auto& clause : standard.document["clauses"])
            if (clause.at("id") == "5.2.5.c")
                clause["conditionLogic"] = {{"annotation", "explicit"}, {"logic", {
                    {"op", "condition"}, {"sourceText", "右前臂创口长4cm以上"}, {"conditionText", "右前臂创口长4cm以上"},
                    {"predicate", {{"field", "wound_length_cm"}, {"operator", "gte"}, {"value", 4}, {"unit", "cm"},
                                   {"evidenceGroups", Json::array({Json::array({"前臂"}), Json::array({"创口"})})}}}}}};
        const std::vector<Source> sources{{"description", normalize("右前臂创口长2cm。")}};
        Material material(sources, "");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        Json checks = Json::array({{{"conditionId", "5.2.5.c:0"}, {"status", "contradicted"},
            {"relation", "contradiction"}, {"quote", "右前臂创口长2cm"},
            {"passageId", material.passages.front().id()}, {"factIds", Json::array()},
            {"rationale", "实测2cm低于4cm"}}});
        const auto result = confirmModelClause(standard, material, evidence, "5.2.5.c", checks, true);
        const auto proofs = result.diagnostics.value("validatedConditionProofs", Json::array());
        if (std::none_of(proofs.begin(), proofs.end(), [](const Json& proof) {
                return proof.at("state") == "contradicted" && !proof.at("facts").empty();
            })) {
            std::cerr << "An objectively contradicted threshold must retain its measured witness " << result.diagnostics.dump() << '\n';
            return 1;
        }
        auto scoped = evidence;
        for (auto& fact : scoped.facts) { fact.injuryEntity = "I1"; fact.event = "E1"; }
        const auto predicate = standard.findClause("5.2.5.c")->at("conditionLogic").at("logic").at("predicate");
        Json leaf = {{"op", "condition"}, {"conditionId", "5.2.5.c:0"}, {"text", "右前臂创口长4cm以上"},
                     {"state", "unknown"}, {"locked", true}, {"factIds", Json::array()}, {"measurementPredicate", predicate}};
        Json candidate = {{"clauseId", "5.2.5.c"}, {"text", "右前臂创口长4cm以上"}, {"logic", leaf}};
        if (!confirmExclusions(material, Json::array({candidate}), checks, &scoped) ||
            confirmExclusions(material, Json::array({candidate}), checks, &evidence)) {
            std::cerr << "Measured exclusion requires an identified injury and event\n";
            return 1;
        }
    }
    return failures ? 1 : 0;
}
