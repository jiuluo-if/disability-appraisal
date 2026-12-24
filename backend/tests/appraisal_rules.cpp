#include "appraisal.hpp"
#include <algorithm>
#include <iostream>

int main(int argc, char** argv) {
    using namespace appraisal;
    if (argc == 3 && std::string(argv[1]) == "--inspect") {
        Json request;
        std::cin >> request;
        const auto& standard = catalog(argv[2]);
        std::vector<Source> sources{{"description", normalize(request.at("description").get<std::string>())}};
        Material material(sources, "");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        Json replay = Json::array();
        if (request.contains("proposals") && request.at("proposals").is_array()) {
            for (const auto& proposal : request.at("proposals")) {
                auto trial = evidence;
                auto checks = proposal.at("checks");
                // The original extraction is unavailable in this offline path.
                // Rebind quotations to source passages without trusting old fact IDs.
                for (auto& check : checks)
                    check["factIds"] = Json::array();
                auto result = confirmModelClause(standard, material, trial,
                    proposal.at("clauseId").get<std::string>(), checks, true);
                replay.push_back({{"clauseId", proposal.at("clauseId")}, {"status", result.status},
                                  {"grade", result.grade}, {"validation", result.diagnostics}});
            }
        }
        auto ids = request.at("clauses").get<Strings>();
        auto checks = checkClauses(standard, ids, material, evidence);
        Strings candidates;
        auto options = modelCandidates(standard, material, evidence, request.at("description").get<std::string>(), candidates);
        auto candidateChecks = checkClauses(standard, candidates, material, evidence);
        Strings evidenceIds;
        Json deferred = Json::array();
        auto evidenceOptions = evidenceCandidates(standard, material, evidence, evidenceIds, nullptr, &deferred);
        Strings deferredIds;
        for (const auto& candidate : deferred)
            deferredIds.push_back(candidate.at("clauseId").get<std::string>());
        size_t reviewOnly = 0;
        for (const auto& candidate : evidenceOptions)
            reviewOnly += candidate.value("reviewOnly", false);
        Json facts = Json::array();
        for (const auto& fact : evidence.facts)
            facts.push_back(fact.json());
        std::cout << Json{{"checks", checks}, {"facts", facts}, {"replay", replay}, {"candidateCount", candidates.size()},
                          {"candidateBytes", options.dump().size()}, {"candidateChecks", candidateChecks},
                          {"evidenceCandidateIds", evidenceIds}, {"evidenceCandidateBytes", evidenceOptions.dump().size()},
                          {"deferredCandidateIds", deferredIds},
                          {"evidenceReviewOnlyCount", reviewOnly}}.dump();
        return 0;
    }
    int failures = 0;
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
        std::vector<Source> sources{{"description", normalize("本次外伤致颅内感染形成脓腔。")}};
        Material material(sources, "");
        auto evidence = verify(material, sources, Json::array(), true, &standard);
        auto checks = Json::array({{{"status", "satisfied"}, {"quote", "颅内感染形成脓腔"},
                                   {"conditionId", "5.1.2.j:0"}, {"passageId", material.passages.front().id()},
                                   {"factIds", Json::array()}, {"rationale", "模型判定该描述支持条件"},
                                   {"relation", "synonym"}}});
        const bool accepted = confirmModelClause(standard, material, evidence, "5.1.2.j", checks, true).status == "preliminary";
        checks[0]["passageId"] = "description@999";
        const bool rejected = confirmModelClause(standard, material, evidence, "5.1.2.j", checks, true).status != "preliminary";
        return accepted && rejected;
    };
    if (!paraphrase()) {
        std::cerr << "Source-grounded semantic paraphrase rejected\n";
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
        if (!hearingThreshold("左耳听力阈值45dBHL。") || hearingThreshold("左耳听力阈值35dBHL。") ||
            hearingThreshold("左耳听力阈值约45dBHL。") || hearingThreshold("左耳听力阈值35～45dBHL。")) {
            std::cerr << "Textual numeric thresholds must be checked against source measurements\n";
            ++failures;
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
        std::vector<Source> sources{{"description", normalize("本次心脏损伤。复查心脏功能不全。")}};
        Material material(sources, "");
        Json output = {{"facts", Json::array({
            {{"id", "F1"}, {"field", "clinical_finding"}, {"value", "心脏损伤"}, {"certainty", "reported"},
             {"source", "description"}, {"evidence", "心脏损伤"}, {"injuryId", "I1"}, {"eventId", "E99"},
             {"dimensions", {{"anatomy", "心脏"}, {"injury", "损伤"}}}},
            {{"id", "F2"}, {"field", "functional_impairment"}, {"value", "心功能不全"}, {"certainty", "reported"},
             {"source", "description"}, {"evidence", "心脏功能不全"}, {"injuryId", "I1"}, {"eventId", "E99"},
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
        candidates[0]["logic"]["factIds"] = Json::array();
        if (confirmExclusions(material, candidates, Json::array(), nullptr)) {
            std::cerr << "A contradiction without proof must remain unknown\n";
            ++failures;
        }
    }
    {
        for (const auto& [text, quote, expected] : std::vector<std::tuple<std::string, std::string, bool>>{
                 {"不能排除右膝骨折。", "排除右膝骨折", false}, {"未见右膝骨折。", "未见右膝骨折", true}}) {
            std::vector<Source> sources{{"description", normalize(text)}};
            Material material(sources, "");
            Json candidates = Json::array({{{"reviewOnly", false}, {"logic", {
                {"op", "condition"}, {"conditionId", "E:0"}, {"text", "右膝骨折"}, {"locked", false}
            }}}});
            Json checks = Json::array({{{"conditionId", "E:0"}, {"status", "contradicted"},
                {"relation", "contradiction"}, {"rationale", "核对骨折"}, {"quote", quote},
                {"passageId", material.passages.front().id()}}});
            if (confirmExclusions(material, candidates, checks, nullptr) != expected) {
                std::cerr << "Uncertain findings cannot establish clinical exclusion\n";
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
                std::cerr << "Targeted measurement verification failed\n";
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
        a.attributes = Json::object();
        Fact c = a;
        c.id = "F3"; c.injuryEntity = "description:0:I2"; c.evidence = "另记左桡骨远端骨折";
        Evidence ambiguous;
        ambiguous.facts = {a, b, c};
        mergeClinicalFindings(ambiguous);
        if (ambiguous.facts[0].injuryEntity == ambiguous.facts[1].injuryEntity) {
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
        if (!matched || confirmModelClause(standard, material, evidence, "5.6.2.d", Json::array(), true).status == "preliminary") {
            std::cerr << "Nested alternatives must share a coherent injury with the required condition\n";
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
        if (std::any_of(evidence.facts.begin(), evidence.facts.end(), [](const Fact& f) { return f.injuryEntity.empty(); })) {
            std::cerr << "Consistent injury attributes should retain the association\n";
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
    semantic("本次外伤后检查明确创伤性脑脓肿。", true);
    semantic("本次检查未见创伤性脑脓肿。", false);
    check("injury", "既往外伤性脑脓肿，本次外伤后检查正常。", "5.1.2.j", false);
    return failures ? 1 : 0;
}
