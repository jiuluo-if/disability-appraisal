#include "appraisal.hpp"
#include "model_contract.hpp"
#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <limits>

namespace appraisal {
namespace {
constexpr char factPrompt[] =
    "逐字摘录本段病历明确记载的主要事实。field用提示中的字段或clinical_finding，value用原文短语。"
    "evidence复制原文连续短句。肯定记载填reported，否定填excluded，疑似填uncertain。保留部位、数字和单位。两个记录"
    "明确矛盾才填conflicts和requiresReview=true，否则分别填[]和false。优先输出与定级有关的事实，最多8条，避免重复。";
constexpr char imagePrompt[] =
    "逐张转录图片中的可读报告原文。不要诊断或补字。pages逐页返回imageIndex、text和issues。";

const char* assessmentInstruction(bool reviewBatch, bool evidenceDriven) {
    return reviewBatch ? "集中复核reviewRequests中的候选，优先解决validation指出的未成立条件。"
                    "依据原文核对医学语义和数值，选择全部必要条件成立的最高适用等级。"
                    "relation标明direct、synonym、subtype、causal或contradiction，未知时填unknown。"
                    "已核实条件无需重复引用。其他已成立的候选放入additionalSelections并说明关系，"
                    "供程序全局比较。无法确认时填insufficient。" : evidenceDriven ?
                    "综合比较候选条例，选择本次损伤证据支持的最高适用等级。先核对部位、侧别、事件、因果及条件关系。"
                    "all要求全部成立，any要求任一成立。伤情由重到轻为重伤一级、重伤二级、轻伤一级、轻伤二级、轻微伤。"
                    "伤残一级最重，十级最轻。确认条例时status填grade。"
                    "state为satisfied或contradicted的条件已由程序核验，直接复用，checks无需重复。"
                    "只对选中条例尚未解决的医学条件填写checks，包含conditionId、passageId、factIds、quote、rationale、relation。"
                    "relation说明原文与条件的关系。direct直接记载，synonym同义，subtype医学下位类型，"
                    "causal明确因果，contradiction明确矛盾，unknown未知，missing缺材料，conflict冲突。"
                    "rationale简述医学对应依据。facts的passageIds指向原文，quote逐字引用，factIds可为空。"
                    "measurementPending表示数值待核，请定位包含部位、指标和实测值的连续原文，"
                    "在checks中给出quote及passageId，程序核算阈值。数值和时间阈值不得推断。"
                    "不同injuryId的事实不得拼接成同一损伤的因果或遗留后果。证据不足保留unknown。"
                    "reviewOnly仅供复核。无法确认条例时clauseId填null，status填insufficient或review。"
                    "otherCategories中若存在可能适用的损伤类别，填review并将clauseId置null以展开检索。"
                    "仅伤情且真实损伤均无适用轻微伤以上条款时可填not_minor。"
                    "只对医学上合理适用的条例列出足以排除的必要条件，不必逐条排除无关条例。"
                    "已contradicted的条件只填conditionId和status，其余引用字段留空。"
                    "选中条例填grade。另有可能适用的具体条例或不同等级时，可在additionalSelections列出，"
                    "说明与主条例的关系separationBasis并给出必要条件证据。独立损伤也可列出。最多3条。"
                    "reason简述依据。" :
                "按标准逐项核对原文医学事实与候选条款。选择所有必要条件均有证据支持的最高等级条款。"
                "同义医学表达可作为证据，须核对部位、侧别、性质、数量、时间及本次事件。"
                "logic中的all表示全部满足，any表示任一满足。checks填写条件编号和status及quote。"
                "只填写判级所需的条件，any可引用满足的分支。伤情等级由重至轻为重伤一级、重伤二级、"
                "轻伤一级、轻伤二级、轻微伤。伤残一级最重，十级最轻。等级顺序仅用于已满足条款的比较。"
                "status填写satisfied、contradicted或unknown。未知条件不得视为满足。"
                "locked为true时遵循程序给出的明确状态。not_extracted表示尚未提取，semantic_pending表示语义待核，"
                "material_missing表示缺少材料。请查阅sourcePassages和facts，不能凭空补充。"
                "每个满足的未知条件必须逐字引用原文中的quote。"
                "没有可确认条款时clauseId填null，材料不足填insufficient或review。"
                "仅伤情所有候选均有相关反证且没有未知条件时可填not_minor，"
                "逐条在checks中给出足以排除各条例的条件编号和原文依据。"
                "选中条款时status填grade。无需排除引文时evidenceQuote填空字符串。reason简述依据。";
}

Json compactLogic(const Json& node, const std::string& clauseText) {
    if (node.contains("children")) {
        const auto& original = node.at("children");
        const bool any = node.at("op") == "any";
        for (const auto& child : original)
            if (!any && !child.contains("children") && child.value("locked", false) &&
                child.value("state", "") == "contradicted" && !child.at("factIds").empty())
                return compactLogic(child, clauseText);
        Json children = Json::array();
        for (const auto& child : original) {
            // An objectively false alternative needs no model work while
            // another alternative is still open. The full tree is retained.
            if (any && child.value("locked", false) && child.value("state", "") == "contradicted" &&
                !child.at("factIds").empty() && std::any_of(original.begin(), original.end(), [](const Json& other) {
                    return other.value("state", "") != "contradicted" || !other.value("locked", false);
                }))
                continue;
            children.push_back(compactLogic(child, clauseText));
        }
        return {{"op", node.at("op")}, {"children", children}};
    }
    const bool resolved = node.contains("state") &&
        (node.at("state") == "satisfied" || node.at("state") == "contradicted");
    Json result = Json::object();
    // Only unresolved leaves need a model response identifier. The validator
    // retains the complete tree and the proof identifiers for resolved leaves.
    if (!resolved || node.at("state") == "contradicted")
        result["conditionId"] = node.at("conditionId");
    if (node.at("text") != clauseText)
        result["text"] = node.at("text");
    if (node.at("state") != "not_extracted")
        result["state"] = node.at("state");
    if (!resolved && node.at("locked") == true)
        result["locked"] = true;
    if (!resolved && node.value("measurementPending", false))
        result["measurementPending"] = true;
    if (!resolved && !node.at("factIds").empty())
        result["factIds"] = node.at("factIds");
    return result;
}

Json compactClause(const Json& candidate) {
    Json result = {{"clauseId", candidate.at("clauseId")}, {"grade", candidate.at("grade")},
                   {"text", candidate.at("text")},
                   {"logic", compactLogic(candidate.at("logic"), candidate.at("text").get<std::string>())}};
    if (candidate.value("reviewOnly", false))
        result["reviewOnly"] = true;
    return result;
}

Json compactClauses(const Json& candidates) {
    Json result = Json::array();
    for (const auto& candidate : candidates)
        result.push_back(compactClause(candidate));
    return result;
}

bool fullyVerifiedLogic(const Json& node) {
    if (node.contains("children")) {
        const auto& children = node.at("children");
        return node.at("op") == "any" ? std::any_of(children.begin(), children.end(), fullyVerifiedLogic)
                                      : !children.empty() && std::all_of(children.begin(), children.end(), fullyVerifiedLogic);
    }
    return node.value("state", "") == "satisfied" && node.contains("factIds") && !node.at("factIds").empty();
}

Json selectUnresolvedChecks(const Json& candidates, const std::string& id, const Json& checks,
                            const Material& material, const Evidence& evidence) {
    std::set<std::string> unresolved;
    std::function<void(const Json&)> collect = [&](const Json& node) {
        if (node.contains("children")) {
            for (const auto& child : node.at("children"))
                collect(child);
        } else if (node.contains("conditionId") && node.value("state", "") != "satisfied" &&
                   node.value("state", "") != "contradicted")
            unresolved.insert(node.at("conditionId").get<std::string>());
    };
    for (const auto& candidate : candidates)
        if (candidate.at("clauseId") == id)
            collect(candidate.at("logic"));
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
        return !check.value("rationale", std::string{}).empty() && !hasAny(check.value("relation", std::string{}), {"unknown", "missing", "conflict"}) &&
               !check.value("relation", std::string{}).empty();
    };
    Json result = Json::array();
    std::map<std::string, size_t> positions;
    for (const auto& check : checks)
        if (check.contains("conditionId") && check.at("conditionId").is_string()) {
            const auto key = check.at("conditionId").get<std::string>();
            if (!unresolved.count(key))
                continue;
            auto [it, inserted] = positions.emplace(key, result.size());
            if (inserted)
                result.push_back(check);
            else if (result[it->second].at("status") != check.at("status"))
                result.push_back(check);
            else if (!grounded(result[it->second]) && grounded(check))
                result[it->second] = check;
        }
    return result;
}

std::vector<Source> transcribe(const Input& input, const Model& model, std::string& recognized, Strings& warnings) {
    std::vector<Source> sources;
    if (!input.description.empty())
        sources.push_back({"description", normalize(input.description)});
    if (input.images.empty())
        return sources;
    OrderedJson parts = OrderedJson::array();
    int index = 0;
    for (const auto& image : input.images) {
        parts.push_back({{"type", "text"}, {"text", "图片 " + std::to_string(++index)}});
        parts.push_back({{"type", "image_url"},
                         {"image_url",
                          {{"url", "data:" + image["mimeType"].get<std::string>() + ";base64," +
                                       image["data"].get<std::string>()}}}});
    }
    auto pages =
        model.complete(Stage::Transcribe, model.config.chunkChars ? imagePrompt : contract::imagePrompt, parts)
            .at("pages");
    Strings texts;
    for (const auto& page : pages) {
        int n = page["imageIndex"];
        if (n > index)
            continue;
        auto text = page.at("text").get<std::string>();
        texts.push_back("【图片" + std::to_string(n) + "】\n" + text);
        if (!text.empty())
            sources.push_back({"image-" + std::to_string(n), normalize(text)});
        for (const auto& issue : page["issues"])
            appendUnique(warnings, "图片" + std::to_string(n) + "：" + issue.get<std::string>());
    }
    if (texts.size() != input.images.size())
        appendUnique(warnings, "部分图片没有得到完整转录，请核对或补充文字报告。");
    if (input.description.empty() && model.config.chunkChars)
        appendUnique(warnings, "图片转录需与原件核对后才能用于定级。");
    recognized = join(texts, "\n\n");
    return sources;
}

Json snapshot(const Input& input, const Model& model, const Evidence& evidence) {
    using Ordered = nlohmann::ordered_json;
    const char* workflow = std::getenv("APPRAISAL_WORKFLOW");
    const bool evidenceDriven = workflow && std::string(workflow) == "EVIDENCE";
    auto images = Ordered::array();
    for (const auto& image : input.images)
        images.push_back({{"mimeType", image["mimeType"].get<std::string>()},
                          {"digest", sha256(image["data"].get_ref<const std::string&>())}});
    Ordered request = {{"assessmentType", input.type},
                       {"description", input.description},
                       {"images", images},
                       {"injuryDate", input.date},
                       {"treatmentStatus", input.treatment}};
    Ordered version = {
        {"snapshot", "1.1"},
        {"factSchema", "1.6"},
        {"factPrompt", sha256((evidenceDriven ? std::string(contract::evidenceFactPrompt) :
                                model.config.chunkChars ? std::string(factPrompt) :
                                std::string(contract::factPrompt) + "\n\n" + contract::measurementPrompt) +
                               (input.date.empty() ? "" : std::string("\n") + contract::selectedDatePrompt))},
        {"assessmentPrompt", sha256(std::string(assessmentInstruction(false, evidenceDriven)) + "\n" +
                                    assessmentInstruction(true, evidenceDriven) + "\n" +
                                    (model.config.chunkChars ? imagePrompt : contract::imagePrompt))},
        {"rules", rulesVersion()},
        {"code", APPRAISAL_CODE_HASH},
        {"codeHash", APPRAISAL_CODE_HASH},
        {"provider", "llama"},
        {"textModel", model.info.text},
        {"visionModel", model.info.vision},
        {"temperature", 0},
        {"maxTokens", model.config.chunkChars ? 640 : model.config.maxTokens},
        {"thinking", "disabled"},
        {"jsonMode", "schema"},
        {"inputDigest", sha256(request.dump())},
        {"factsDigest", factsDigest(evidence)}};
    version["snapshotId"] = sha256(version.dump());
    version.erase("maxTokens");
    return Json(version);
}
} // namespace

Json assess(const Input& input, const Catalog& standard, const Model& model, const std::string& requestId) {
    std::string recognized;
    Strings warnings, nextSteps;
    const char* workflow = std::getenv("APPRAISAL_WORKFLOW");
    const bool evidenceDriven = workflow && std::string(workflow) == "EVIDENCE";
    auto sources = transcribe(input, model, recognized, warnings);
    // Historical injury modes are available only when explicitly requested for comparison.
    const char* historicalMode = std::getenv("INJURY_ASSESSMENT_MODE");
    if (!evidenceDriven && historicalMode && std::string(historicalMode) != "R9" && std::string(historicalMode) != "legacy") {
        if (auto routed = assessT7b(input, model, requestId, recognized, sources)) {
            for (const auto& warning : warnings) (*routed)["warnings"].push_back(warning);
            return *routed;
        }
    }
    Material material(sources, input.date);
    Json extracted = Json::array();
    Json extractionCoverage = Json::array();
    const std::string sourceText = input.description + "\n" + recognized;
    const int extractionChunk = model.config.chunkChars ? model.config.chunkChars : (evidenceDriven ? 5000 : 0);
    const bool splitSources = evidenceDriven || (extractionChunk && (model.config.chunkChars || length16(sourceText) > extractionChunk));
    if (evidenceDriven && !material.reviewReason.empty()) {
        // Event scope is unresolved before extraction. No model can select
        // the user's event from a date that is missing or ambiguous.
        for (const auto& source : sources)
            extractionCoverage.push_back({{"sourceId", source.id}, {"start", 0},
                                          {"end", length16(source.text)}, {"status", "event_scope_review"}});
    } else if (!splitSources) {
        std::string prompt = evidenceDriven ? std::string(contract::evidenceFactPrompt)
                                            : std::string(contract::factPrompt) + "\n\n" + contract::measurementPrompt;
        nlohmann::ordered_json body = {{"description", input.description}, {"recognizedText", recognized}};
        if (!input.date.empty()) {
            prompt += "\n\n" + std::string(contract::selectedDatePrompt);
            body["assessmentContext"] = {{"selectedInjuryDate", input.date}};
        }
        if (!evidenceDriven) prompt +=
            "\n\n输出版本：" + std::string(contract::factPromptVersion) +
            "\n\n候选条款核验所需事实清单（字段名: 可接受取值短语，| 分隔）：\n" +
            standard.hints(standard.search(sourceText, 40)) +
            "\n凡原文中出现与上述某短语对应的伤情表述（允许带部位、程度、测量值等修饰前缀的同义表述，例如原文“顶部2.2cm头皮瘢痕”对应短语“头皮瘢痕”），必须另输出一条独立事实：field 填该字段名，value 逐字填该短语本身，evidence 填原文对应引文。仅当原文确有对应表述时才输出，不得虚构。";
        auto batch = model.complete(Stage::Extract, prompt, body.dump());
        extracted.push_back({{"sourceId", "all"}, {"output", std::move(batch)}});
    } else {
        for (const auto& source : sources) {
            auto parts = chunks(source.text, extractionChunk);
            size_t sourceCursor = 0;
            for (size_t i = 0; i < parts.size();) {
                const auto& chunk = parts[i];
                const auto position = source.text.find(chunk, sourceCursor);
                auto coverage = [&](const char* status) {
                    if (!evidenceDriven)
                        return;
                    const int start = position == std::string::npos ? -1 : length16(source.text.substr(0, position));
                    extractionCoverage.push_back({{"sourceId", source.id}, {"start", start},
                                                  {"end", start < 0 ? -1 : start + length16(chunk)}, {"status", status}});
                    if (position != std::string::npos)
                        sourceCursor = position + chunk.size();
                };
                if (trimInput(chunk).empty()) {
                    coverage("empty");
                    ++i;
                    continue;
                }
                auto hints = evidenceDriven ? std::string{} : firstChars(standard.hints(standard.search(chunk, 40)), 240);
                auto prompt =
                    std::string(factPrompt) + "\nsource=" + (source.id == "description" ? "description" : "image");
                if (evidenceDriven)
                    prompt = std::string(contract::evidenceFactPrompt);
                if (!hints.empty())
                    prompt += "\n可能涉及的字段：\n" + hints;
                try {
                    OrderedJson body = {{"description", chunk}, {"recognizedText", ""}};
                    if (evidenceDriven) {
                        body["sourceKind"] = source.id == "description" ? "description" : "image";
                        body["sourceId"] = source.id;
                    }
                    if (evidenceDriven && !input.date.empty()) {
                        body["assessmentContext"] = {{"selectedInjuryDate", input.date}};
                        prompt += "\n\n" + std::string(contract::selectedDatePrompt);
                    }
                    auto batch = evidenceDriven ? model.complete(Stage::Extract, prompt, body.dump())
                                                : model.complete(Stage::Extract, prompt, chunk);
                    if (evidenceDriven && batch.at("facts").size() >= contract::evidenceFactLimit) {
                        if (length16(chunk) > 512) {
                            auto smaller = chunks(chunk, (length16(chunk) + 1) / 2);
                            parts.erase(parts.begin() + i);
                            parts.insert(parts.begin() + i, smaller.begin(), smaller.end());
                            continue;
                        }
                        coverage("fact_limit");
                        appendUnique(warnings, "部分材料的事实提取达到上限，已保留提取结果并继续核验原文。");
                    } else
                        coverage("processed");
                    extracted.push_back({{"sourceId", source.id}, {"output", std::move(batch)}});
                    ++i;
                } catch (const Error& e) {
                    const bool sizeLimit = e.code == "CONTEXT_TOO_LONG" || e.code == "MODEL_CONTEXT_EXCEEDED";
                    const bool retryableSize = sizeLimit || e.code == "OUTPUT_TRUNCATED";
                    if (evidenceDriven && retryableSize && length16(chunk) > 512) {
                        auto smaller = chunks(chunk, (length16(chunk) + 1) / 2);
                        parts.erase(parts.begin() + i);
                        parts.insert(parts.begin() + i, smaller.begin(), smaller.end());
                        continue;
                    }
                    if (e.code == "OUTPUT_TRUNCATED") {
                        coverage("truncated");
                        appendUnique(warnings, "部分材料的模型提取输出被截断，已继续核验原文，请核对遗漏。");
                        ++i;
                        continue;
                    }
                    if (sizeLimit) {
                        const int size = length16(chunk);
                        if (size > 512) {
                            auto smaller = chunks(chunk, (size + 1) / 2);
                            parts.erase(parts.begin() + i);
                            parts.insert(parts.begin() + i, smaller.begin(), smaller.end());
                            continue;
                        }
                        coverage("context_exceeded");
                        appendUnique(warnings, "部分材料超过模型上下文限制，已继续核验原文，请核对遗漏。");
                        ++i;
                        continue;
                    }
                    throw;
                }
            }
        }
    }
    const bool compact = model.config.chunkChars > 0;
    auto extractedEvidence = verify(material, sources, extracted, compact, &standard);
    auto filtered = filterQuotedEvidence(extractedEvidence, sources);
    Evidence evidence = filtered ? *filtered : extractedEvidence;
    if (!material.selectedEvent.empty() && material.datedEvents.size() > 1)
        appendUnique(warnings, "已按用户所选受伤日期对应的原文事件限定本次评估；其他事件事实未用于定级。");
    Decision decision;
    if (evidenceDriven) {
        decision.missing = evidence.missing;
        if (!material.reviewReason.empty() || evidence.factLimitExceeded) {
            decision.status = "needs_review";
            decision.warnings = evidence.reviewReasons;
            appendUnique(decision.warnings, material.reviewReason);
        }
    } else {
        decision = evaluate(standard, material, evidence, input);
    }
    // The same condition tree is used for both standards. The model may resolve
    // semantic unknowns with source quotes, while numeric and negative rules remain locked.
    std::string negativeEvidence;
    if (decision.status != "needs_review" &&
        (input.type != "disability" || input.treatment == "stable")) {
        Strings allAllowed;
        Json stages = Json::object();
        Json deferredCandidates = Json::array();
        auto allCandidates = evidenceDriven ? evidenceCandidates(standard, material, evidence, allAllowed, &stages,
                                                                 &deferredCandidates)
                                           : modelCandidates(standard, material, evidence, sourceText, allAllowed);
        auto withinBudget = [&](const std::string& text, size_t limit) {
            // Tokenization without special tokens cannot exceed the UTF-8 byte count.
            // Avoid a tokenizer request when this conservative bound is sufficient.
            return text.size() <= limit || model.tokenCount(text) <= limit;
        };
        std::vector<Json> batches;
        Json objectiveCandidates = Json::array();
        std::map<std::string, Decision> objectiveDecisions;
        std::function<void(const Json&)> partition = [&](const Json& items) {
            if (items.empty())
                return;
            if (!evidenceDriven || items.size() <= 1 || withinBudget(compactClauses(items).dump(), 8500)) {
                batches.push_back(items);
                return;
            }
            Json left = Json::array(), right = Json::array();
            for (size_t i = 0; i < items.size(); ++i)
                (i < items.size() / 2 ? left : right).push_back(items[i]);
            partition(left);
            partition(right);
        };
        auto partitionForModel = [&](const Json& items) {
            Json pending = Json::array();
            for (const auto& candidate : items) {
                if (evidenceDriven && !candidate.value("reviewOnly", false) && fullyVerifiedLogic(candidate.at("logic"))) {
                    auto trial = evidence;
                    auto verified = confirmModelClause(standard, material, trial,
                        candidate.at("clauseId").get<std::string>(), Json::array(), true);
                    if (verified.status == "preliminary") {
                        objectiveDecisions.emplace(candidate.at("clauseId").get<std::string>(), std::move(verified));
                        objectiveCandidates.push_back(candidate);
                        continue;
                    }
                }
                pending.push_back(candidate);
            }
            partition(pending);
        };
        partitionForModel(allCandidates);
        bool categoryExpansion = false;
        bool requestExpansion = false;
        const Strings gradeOrder = input.type == "injury"
            ? Strings{"重伤一级", "重伤二级", "轻伤一级", "轻伤二级", "轻微伤"}
            : Strings{"一级伤残", "二级伤残", "三级伤残", "四级伤残", "五级伤残", "六级伤残",
                      "七级伤残", "八级伤残", "九级伤残", "十级伤残"};
        auto gradeRank = [&](const std::string& grade) {
            return std::find(gradeOrder.begin(), gradeOrder.end(), grade) - gradeOrder.begin();
        };
        auto expandCategories = [&](const Json& items) {
            for (const auto& candidate : items)
                appendUnique(allAllowed, candidate.at("clauseId").get<std::string>());
            partitionForModel(items);
            categoryExpansion = true;
        };
        if (batches.empty() && !deferredCandidates.empty()) {
            expandCategories(deferredCandidates);
            deferredCandidates = Json::array();
        }
        Decision baseDecision = decision;
        if (evidenceDriven) {
            baseDecision.grade = nullptr;
            baseDecision.status = "insufficient";
            baseDecision.refs = Json::array();
        }
        Decision bestDecision = decision;
        Evidence bestEvidence = evidence;
        struct ValidatedProposal {
            Decision decision;
            Evidence evidence;
            Json independent;
        };
        std::vector<ValidatedProposal> proposals;
        Json exclusionCandidates = Json::array();
        Json exclusionChecks = Json::array();
        Strings exclusionQuotes;
        auto appendExclusionEvidence = [&](const Json& scope, const Json& checks) {
            bool usedVerified = false;
            std::function<void(const Json&, const std::string&)> collect = [&](const Json& node, const std::string& id) {
                if (node.contains("children")) {
                    for (const auto& child : node.at("children"))
                        collect(child, id);
                } else if (node.value("conditionId", "") == id && node.value("locked", false) &&
                           node.value("state", "") == "contradicted" && node.contains("factIds")) {
                    usedVerified = true;
                    for (const auto& fid : node.at("factIds"))
                        for (const auto& fact : evidence.facts)
                            if (fact.id == fid)
                                appendUnique(exclusionQuotes, fact.evidence);
                }
            };
            for (const auto& check : checks) {
                usedVerified = false;
                if (check.contains("conditionId") && check.at("conditionId").is_string()) {
                    const auto id = check.at("conditionId").get<std::string>();
                    for (const auto& candidate : scope)
                        collect(candidate.at("logic"), id);
                }
                const auto quote = check.value("quote", std::string{});
                const auto passageId = check.value("passageId", std::string{});
                if (!usedVerified && check.value("status", "") == "contradicted" && !quote.empty() &&
                    std::any_of(material.passages.begin(), material.passages.end(), [&](const Passage& p) {
                        return p.id() == passageId && material.inScope(p) && contains(p.text, normalize(quote));
                    }))
                    appendUnique(exclusionQuotes, quote);
            }
        };
        Json inputBatches = Json::array();
        Strings globalModelIds, programConfirmedIds;
        Json separateConclusions = Json::array();
        Json pendingReview = Json::array();
        Json reviewRequests = Json::object();
        std::set<std::string> pendingReviewIds;
        std::map<std::string, Strings> factPassages;
        std::map<std::string, std::vector<const Fact*>> passageFacts;
        if (evidenceDriven) {
            std::map<std::string, const Passage*> passagesById;
            for (const auto& p : material.passages)
                if (material.inScope(p))
                    passagesById.emplace(p.id(), &p);
            for (const auto& f : evidence.facts) {
                if (f.evidence.empty())
                    continue;
                for (const auto& ref : f.refs) {
                    const auto id = ref.value("passageId", std::string{});
                    const auto found = passagesById.find(id);
                    if (found == passagesById.end() || found->second->source != f.source)
                        continue;
                    auto& linked = passageFacts[id];
                    if (std::find(linked.begin(), linked.end(), &f) == linked.end())
                        linked.push_back(&f);
                    if (contains(found->second->text, f.evidence))
                        appendUnique(factPassages[f.id], id);
                }
            }
        }
        std::vector<std::vector<std::pair<size_t, int>>> passageHits(material.passages.size());
        if (evidenceDriven) {
            for (size_t i = 0; i < material.passages.size(); ++i) {
                const auto& p = material.passages[i];
                if (!material.inScope(p))
                    continue;
                std::vector<Fact> linked;
                for (const auto& f : evidence.facts)
                    if (f.source == p.source && (f.event.empty() || p.event.empty() || f.event == p.event) &&
                        ((!f.evidence.empty() && contains(p.text, f.evidence)) ||
                         std::any_of(f.refs.begin(), f.refs.end(), [&](const Json& ref) {
                             return ref.value("passageId", std::string{}) == p.id();
                         })))
                        linked.push_back(f);
                auto& hits = passageHits[i];
                for (auto hit : standard.searchEvidence(p.text, 12, linked))
                    hits.emplace_back(hit, 1);
                if (!linked.empty())
                    for (auto hit : standard.searchEvidence("", 12, linked))
                        hits.emplace_back(hit, 2);
            }
        }
        size_t reviewStart = std::numeric_limits<size_t>::max();
        for (size_t batchIndex = 0; batchIndex < batches.size();) {
            const bool reviewBatch = batchIndex >= reviewStart;
            const auto candidates = batches[batchIndex];
            auto splitBatch = [&] {
                Json left = Json::array(), right = Json::array();
                for (size_t i = 0; i < candidates.size(); ++i)
                    (i < candidates.size() / 2 ? left : right).push_back(candidates[i]);
                batches[batchIndex] = std::move(left);
                batches.insert(batches.begin() + batchIndex + 1, std::move(right));
            };
            decision = baseDecision;
            Strings allowed, grades;
            for (const auto& candidate : candidates)
                allowed.push_back(candidate.at("clauseId").get<std::string>());
            for (const auto& c : candidates)
                appendUnique(grades, c.at("grade").get<std::string>());
            Strings passages;
            for (const auto& p : material.passages)
                if (material.inScope(p) && p.source == "description")
                    passages.push_back(p.text);
            auto scoped = join(passages, "\n");
            std::set<std::string> relevantIds;
            std::function<void(const Json&)> collectIds = [&](const Json& node) {
                if (node.contains("factIds"))
                    for (const auto& id : node.at("factIds"))
                        relevantIds.insert(id.get<std::string>());
                if (node.contains("children"))
                    for (const auto& child : node.at("children"))
                        collectIds(child);
            };
            std::set<std::string> relevantFields;
            bool broadEvidence = false;
            for (const auto& candidate : candidates) {
                const auto id = candidate.at("clauseId").get<std::string>();
                collectIds(candidate.at("logic"));
                const auto* clause = standard.findClause(id);
                if (!clause) {
                    broadEvidence = true;
                    continue;
                }
                auto fields = logicFields(clause->at("conditionLogic").at("logic"));
                broadEvidence |= fields.empty() || candidate.value("reviewOnly", false);
                relevantFields.insert(fields.begin(), fields.end());
            }
            std::set<std::string> relevantEntities;
            if (evidenceDriven)
                for (const auto& f : evidence.facts)
                    if (!f.injuryEntity.empty() && (relevantIds.count(f.id) || relevantFields.count(f.field)) &&
                        (material.selectedEvent.empty() || f.event == material.selectedEvent))
                        relevantEntities.insert(f.injuryEntity);
            OrderedJson facts = OrderedJson::array();
            for (const auto& f : evidence.facts)
                if ((f.eligible || (evidenceDriven && (f.certainty == "conflicted" || f.certainty == "uncertain" ||
                                                        f.certainty == "excluded"))) &&
                    (evidenceDriven ? broadEvidence || relevantIds.count(f.id) || relevantFields.count(f.field) ||
                                          (!f.injuryEntity.empty() && relevantEntities.count(f.injuryEntity))
                                    : length16(scoped) > 4000 || relevantIds.count(f.id)) &&
                    (material.selectedEvent.empty() || f.event == material.selectedEvent)) {
                    OrderedJson item = {{"id", f.id}};
                    if (evidenceDriven) {
                        const auto& linkedPassages = factPassages[f.id];
                        if (linkedPassages.empty())
                            item["evidence"] = f.evidence;
                        else
                            item["passageIds"] = linkedPassages;
                        item["field"] = f.field;
                        if (!f.injuryEntity.empty())
                            item["injuryId"] = f.injuryEntity;
                        auto dims = f.dimensions();
                        dims.erase("provenance");
                        // The passage already carries verbatim findings. Keep normalized
                        // attributes and measurements that add information to the quote.
                        for (auto& dimension : dims.items()) {
                            auto& value = dimension.value();
                            if (value.is_object() && value.contains("finding") && value["finding"] == f.evidence)
                                value.erase("finding");
                        }
                        item["dimensions"] = dims;
                    } else
                        item["evidence"] = f.evidence;
                    facts.push_back(item);
                }
            OrderedJson context = {{"assessmentType", input.type}, {"facts", facts},
                                   {"clauses", evidenceDriven ? compactClauses(candidates) : candidates},
                                   {"treatmentStatus", input.treatment}};
            if (reviewBatch) {
                context["reviewRequests"] = OrderedJson::array();
                for (const auto& candidate : candidates) {
                    const auto id = candidate.at("clauseId").get<std::string>();
                    if (reviewRequests.contains(id))
                        context["reviewRequests"].push_back(OrderedJson(reviewRequests.at(id)));
                }
            }
            std::set<size_t> requiredPassageIndexes;
            if (evidenceDriven) {
                if (!deferredCandidates.empty()) {
                    Strings categories;
                    for (const auto& candidate : deferredCandidates)
                        appendUnique(categories, candidate.at("category").get<std::string>());
                    context["otherCategories"] = categories;
                }
                context["conflicts"] = OrderedJson(evidence.conflicts);
                // Retrieve original passages independently of extracted facts.
                std::set<std::string> selectedIds(allowed.begin(), allowed.end());
                std::vector<std::pair<int, size_t>> ranked;
                for (size_t i = 0; i < material.passages.size(); ++i) {
                    const auto& p = material.passages[i];
                    if (!material.inScope(p))
                        continue;
                    int score = 0;
                    for (const auto& [hit, weight] : passageHits[i])
                        score += selectedIds.count(standard.document.at("clauses")[hit].at("id").get<std::string>()) ? weight : 0;
                    ranked.emplace_back(score, i);
                }
                std::stable_sort(ranked.begin(), ranked.end(), [](const auto& a, const auto& b) {
                    return a.first > b.first;
                });
                context["sourcePassages"] = OrderedJson::array();
                for (const auto& [score, i] : ranked) {
                    const auto& p = material.passages[i];
                    bool cited = false;
                    for (const auto& f : facts)
                        if (f.contains("passageIds"))
                            cited |= std::find(f.at("passageIds").begin(), f.at("passageIds").end(), p.id()) !=
                                     f.at("passageIds").end();
                    if (score || cited || !matches(p.text,
                        R"([0-9０-９]|未见|未发现|未提示|否认|正常|疑似|考虑|可能|合并|伴有|导致|所致|遗留|后遗|分别|累计|合计)", 1).empty()) {
                        requiredPassageIndexes.insert(i);
                        if (i > 0 && material.passages[i - 1].source == p.source)
                            requiredPassageIndexes.insert(i - 1);
                        if (i + 1 < material.passages.size() && material.passages[i + 1].source == p.source)
                            requiredPassageIndexes.insert(i + 1);
                    }
                    context["sourcePassages"].push_back({{"passageId", p.id()}, {"sourceId", p.source},
                                                        {"eventId", p.event}, {"text", p.text}});
                }
                // Omit only passages fully accounted for by a different,
                // established injury. Keep unlinked text, counterevidence,
                // measurements and neighbouring passages for medical review.
                if (!broadEvidence && !relevantEntities.empty()) {
                    std::set<std::string> omit;
                    for (size_t i = 0; i < material.passages.size(); ++i) {
                        const auto& p = material.passages[i];
                        if (!material.inScope(p) || requiredPassageIndexes.count(i))
                            continue;
                        bool accounted = false, unrelated = true;
                        const auto linked = passageFacts.find(p.id());
                        if (linked == passageFacts.end())
                            continue;
                        for (const auto* fact : linked->second) {
                            const auto& f = *fact;
                            accounted |= f.evidence == p.text;
                            unrelated &= f.eligible && !f.injuryEntity.empty() && !relevantEntities.count(f.injuryEntity) &&
                                         !relevantFields.count(f.field) && !relevantIds.count(f.id) && !f.number;
                        }
                        if (accounted && unrelated)
                            omit.insert(p.id());
                    }
                    auto& passages = context["sourcePassages"];
                    for (auto it = passages.begin(); it != passages.end();)
                        if (omit.count(it->at("passageId").get<std::string>()))
                            it = passages.erase(it);
                        else
                            ++it;
                }
            } else if (length16(scoped) <= 4000)
                context["source"] = scoped;
            bool contextTooLong = evidenceDriven && !withinBudget(context.dump(), 11500);
            if (contextTooLong) {
                if (candidates.size() > 1) {
                    splitBatch();
                    continue;
                }
                throw Error(502, "CONTEXT_TOO_LONG", "单条条例的证据超过判级输入预算，请人工复核。");
            }
            Json answer;
            try {
                answer = model.complete(reviewBatch ? Stage::Review : Stage::Reference,
                assessmentInstruction(reviewBatch, evidenceDriven),
                    context.dump(), allowed, grades, true);
            } catch (const Error& error) {
                if (!evidenceDriven || (error.code != "OUTPUT_TRUNCATED" && error.code != "CONTEXT_TOO_LONG" &&
                                        error.code != "MODEL_CONTEXT_EXCEEDED") || candidates.size() <= 1)
                    throw;
                splitBatch();
                continue;
            }
            const Json initialProposal = answer;
            requestExpansion |= answer.at("status") == "review" && answer.at("clauseId").is_null();
            Json reviewProposal = reviewBatch ? answer : Json(nullptr);
            const auto selected = answer.at("clauseId");
            std::set<std::string> passageIds, factIds;
            if (evidenceDriven) {
                for (const auto& p : context["sourcePassages"])
                    passageIds.insert(p.at("passageId").get<std::string>());
                for (const auto& f : context["facts"])
                    factIds.insert(f.at("id").get<std::string>());
            }
            auto citationValid = [&](const Json& check) {
                if (!evidenceDriven || check.at("status") == "unknown")
                    return true;
                if (!passageIds.count(check.value("passageId", std::string{})))
                    return false;
                for (const auto& id : check.at("factIds"))
                    if (!id.is_string() || !factIds.count(id.get<std::string>()))
                        return false;
                return true;
            };
            auto citationsValid = [&](const Json& checks) {
                return std::all_of(checks.begin(), checks.end(), citationValid);
            };
            Json citationRepairs = Json::array();
            auto bindCitations = [&](const Json& checks) {
                if (!evidenceDriven)
                    return checks;
                auto bound = checks;
                for (auto& check : bound) {
                    if (check.value("status", "") == "unknown")
                        continue;
                    const auto quote = normalize(check.value("quote", std::string{}));
                    if (quote.empty())
                        continue;
                    auto passage = check.value("passageId", std::string{});
                    auto matchesQuote = [&](const Passage& p) {
                        return passageIds.count(p.id()) && material.inScope(p) && contains(p.text, quote);
                    };
                    const auto original = std::find_if(material.passages.begin(), material.passages.end(),
                        [&](const Passage& p) { return p.id() == passage && matchesQuote(p); });
                    bool rebound = false;
                    if (original == material.passages.end()) {
                        const Passage* unique = nullptr;
                        size_t count = 0;
                        for (const auto& p : material.passages)
                            if (matchesQuote(p)) {
                                unique = &p;
                                ++count;
                            }
                        if (count != 1)
                            continue;
                        passage = unique->id();
                        check["passageId"] = passage;
                        rebound = true;
                    }
                    size_t removed = 0;
                    if (check.contains("factIds") && check.at("factIds").is_array()) {
                        auto& ids = check["factIds"];
                        for (auto it = ids.begin(); it != ids.end();) {
                            const bool linked = it->is_string() && factIds.count(it->get<std::string>()) &&
                                linkedFactForPassage(evidence, it->get<std::string>(), passage, quote);
                            if (!linked) {
                                it = ids.erase(it);
                                ++removed;
                            } else
                                ++it;
                        }
                    }
                    if (rebound || removed)
                        citationRepairs.push_back({{"conditionId", check.value("conditionId", std::string{})},
                                                   {"passageRebound", rebound}, {"removedFactIds", removed}});
                }
                return bound;
            };
            auto unresolvedChecks = [&](const std::string& id, const Json& checks) {
                auto bound = bindCitations(checks);
                return evidenceDriven ? selectUnresolvedChecks(candidates, id, bound, material, evidence) : bound;
            };
            auto exclusionCitationsValid = [&](const Json& checks) {
                std::set<std::string> verified;
                std::function<void(const Json&)> collect = [&](const Json& node) {
                    if (node.contains("children"))
                        for (const auto& child : node.at("children"))
                            collect(child);
                    if (node.contains("conditionId") && node.value("locked", false) &&
                        node.value("state", "") == "contradicted" && !node.at("factIds").empty())
                        verified.insert(node.at("conditionId").get<std::string>());
                };
                for (const auto& candidate : candidates)
                    collect(candidate.at("logic"));
                Json needed = Json::array();
                for (const auto& check : checks)
                    if (!verified.count(check.at("conditionId").get<std::string>()))
                        needed.push_back(check);
                return citationsValid(needed);
            };
            const bool citationsInInput = citationsValid(answer.at("checks"));
            auto initialDiagnostics = decision.diagnostics;
            bool accepted = false;
            bool gradingCitationsInInput = false;
            Json conditionValidation = nullptr;
            Evidence trialEvidence = evidence;
            if (answer.at("status") == "grade" && selected.is_string() &&
                std::find(allowed.begin(), allowed.end(), selected.get<std::string>()) != allowed.end()) {
                const auto checks = unresolvedChecks(selected.get<std::string>(), answer.at("checks"));
                Decision confirmed;
                gradingCitationsInInput = citationsValid(checks);
                if (gradingCitationsInInput)
                    confirmed = confirmModelClause(standard, material, trialEvidence, selected.get<std::string>(), checks, evidenceDriven);
                if (evidenceDriven)
                    conditionValidation = confirmed.diagnostics.value("conditionValidation", Json::array());
                if (confirmed.status == "preliminary") {
                    decision = std::move(confirmed);
                    accepted = true;
                    if (!evidenceDriven)
                        evidence = trialEvidence;
                }
            }
            const auto quote = answer.value("evidenceQuote", std::string{});
            const bool sourceQuote = !quote.empty() && std::any_of(sources.begin(), sources.end(), [&](const Source& s) {
                return contains(s.text, normalize(quote));
            });
            const bool explicitNegative = !matches(quote, R"(未见|未发现|未达|无明显|没有|不足|小于|低于|未及|未检出|正常)", 1).empty();
            const bool notMinor = !evidenceDriven && input.type == "injury" && decision.status != "preliminary" &&
                                  context.contains("source") && answer.at("status") == "not_minor" &&
                                  selected.is_null() && answer.at("checks").empty() && sourceQuote && explicitNegative;
            if (notMinor) {
                negativeEvidence = quote;
                decision.grade = nullptr;
                decision.status = "not_minor";
                decision.missing.clear();
                accepted = true;
            }
            if (!accepted) {
                decision.grade = nullptr;
                decision.status = "insufficient";
                for (auto& ref : decision.refs)
                    if (ref.at("relation") == "supports")
                        ref["relation"] = "incomplete";
                appendUnique(decision.missing, "需核实模型未能确认的条款适用条件。");
            }
            decision.diagnostics = std::move(initialDiagnostics);
            decision.diagnostics["modelClauseId"] = selected;
            decision.diagnostics["modelGrade"] = nullptr;
            if (selected.is_string())
                for (const auto& candidate : candidates)
                    if (candidate.at("clauseId") == selected)
                        decision.diagnostics["modelGrade"] = candidate.at("grade");
            if (evidenceDriven) {
                decision.diagnostics["workflow"] = "EVIDENCE";
                decision.diagnostics["candidateClauseIds"] = allowed;
                decision.diagnostics["retainedClauseIds"] = allowed;
                decision.diagnostics["modelAccepted"] = accepted;
            }
            decision.diagnostics["modelStatus"] = answer.at("status");
            decision.diagnostics["modelChecks"] = answer.at("checks");
            if (evidenceDriven) {
                const auto scopedChecks = answer.at("status") == "not_minor" ? bindCitations(answer.at("checks"))
                                                                            : Json::array();
                Json scopedExclusions = answer.at("status") == "not_minor"
                    ? exclusionScope(candidates, scopedChecks) : Json::array();
                const bool exclusionProposed = input.type == "injury" && answer.at("status") == "not_minor" &&
                    exclusionCitationsValid(scopedChecks) &&
                    (selected.is_null() || (selected.is_string() &&
                     std::find(allowed.begin(), allowed.end(), selected.get<std::string>()) != allowed.end())) &&
                    !scopedExclusions.empty();
                const bool excluded = exclusionProposed && confirmExclusions(material, scopedExclusions, scopedChecks, &evidence);
                if (exclusionProposed) {
                    for (const auto& candidate : scopedExclusions)
                        exclusionCandidates.push_back(candidate);
                    for (const auto& check : scopedChecks) {
                        exclusionChecks.push_back(check);
                    }
                    appendExclusionEvidence(scopedExclusions, scopedChecks);
                }
                inputBatches.push_back({{"clauseIds", allowed}, {"modelClauseId", selected},
                                        {"status", answer.at("status")}, {"accepted", accepted},
                                        {"checks", answer.at("checks")}, {"excluded", excluded},
                                        {"initialProposal", initialProposal}, {"reviewProposal", reviewProposal},
                                        {"citationRepairs", citationRepairs},
                                        {"validation", {{"citationsInInput", citationsInInput},
                                                        {"gradingCitationsInInput", gradingCitationsInInput},
                                                        {"conditionValidation", conditionValidation},
                                                        {"accepted", accepted}, {"excluded", excluded}}}});
                inputBatches.back()["passageIds"] = Json::array();
                for (const auto& p : context["sourcePassages"])
                    inputBatches.back()["passageIds"].push_back(Json(p.at("passageId")));
                inputBatches.back()["factIds"] = Json::array();
                for (const auto& f : context["facts"])
                    inputBatches.back()["factIds"].push_back(Json(f.at("id")));
                if (accepted || !answer.at("additionalSelections").empty()) {
                    Json independentConclusions = Json::array();
                    std::set<std::string> used;
                    auto collectProof = [&](const Decision& d) {
                        for (const auto& ref : d.refs)
                            for (const auto& condition : ref.at("conditions"))
                                if (condition.value("met", Json(nullptr)) == true)
                                for (const auto& fid : condition.at("factIds")) {
                                        const auto& id = fid.get_ref<const std::string&>();
                                        used.insert(id);
                                        for (const auto& f : trialEvidence.facts)
                                            if (f.id == id && !f.injuryEntity.empty())
                                                used.insert(f.injuryEntity);
                                    }
                    };
                    if (accepted)
                        collectProof(decision);
                    for (const auto& extra : answer.at("additionalSelections")) {
                        if (!extra.at("clauseId").is_string() || extra.at("separationBasis").get<std::string>().empty())
                            continue;
                        const auto id = extra.at("clauseId").get<std::string>();
                        if (id == selected || std::find(allowed.begin(), allowed.end(), id) == allowed.end())
                            continue;
                        auto extraEvidence = trialEvidence;
                        const auto checks = unresolvedChecks(id, extra.at("checks"));
                        if (!citationsValid(checks))
                            continue;
                        auto independent = confirmModelClause(standard, material, extraEvidence, id, checks, true);
                        if (independent.status != "preliminary")
                            continue;
                        if (!accepted) {
                            proposals.push_back({std::move(independent), std::move(extraEvidence), Json::array()});
                            continue;
                        }
                        bool overlaps = false;
                        for (const auto& ref : independent.refs)
                            for (const auto& condition : ref.at("conditions"))
                                if (condition.value("met", Json(nullptr)) == true)
                                    for (const auto& fid : condition.at("factIds")) {
                                        const auto& id = fid.get_ref<const std::string&>();
                                        overlaps |= used.count(id) != 0;
                                        for (const auto& f : extraEvidence.facts)
                                            if (f.id == id && !f.injuryEntity.empty())
                                                overlaps |= used.count(f.injuryEntity) != 0;
                                    }
                        if (overlaps) {
                            // Competing clauses for the same injury belong in the
                            // global comparison, including specific lower-grade clauses.
                            proposals.push_back({std::move(independent), std::move(extraEvidence), Json::array()});
                            continue;
                        }
                        // Independent injuries still compete for the final
                        // grade. Keep both validated decisions in the global
                        // comparison, with the reciprocal conclusion available.
                        Json reciprocal = Json::array({{{"clauseId", selected}, {"grade", decision.grade},
                            {"references", decision.refs}, {"separationBasis", extra.at("separationBasis")},
                            {"requiresReview", true}}});
                        proposals.push_back({independent, extraEvidence, std::move(reciprocal)});
                        trialEvidence = std::move(extraEvidence);
                        collectProof(independent);
                        independentConclusions.push_back({{"clauseId", id}, {"grade", independent.grade},
                                                          {"references", independent.refs},
                                                          {"separationBasis", extra.at("separationBasis")},
                                                          {"requiresReview", true}});
                    }
                    if (accepted)
                        proposals.push_back({decision, std::move(trialEvidence), std::move(independentConclusions)});
                }
                if (!accepted && proposals.empty()) {
                    bestDecision = decision;
                }
            }
            if (evidenceDriven && !reviewBatch && !accepted && selected.is_string() &&
                (answer.at("status") == "grade" || answer.at("status") == "review")) {
                const auto id = selected.get<std::string>();
                const bool unresolved = answer.at("status") == "review" || !gradingCitationsInInput ||
                    std::any_of(conditionValidation.begin(), conditionValidation.end(), [](const Json& item) {
                        const auto reason = item.value("reason", std::string{});
                        return reason != "objective_satisfied" && reason != "objective_contradicted" &&
                               reason != "semantic_supported" && reason != "measurement_verified";
                    });
                auto candidate = std::find_if(candidates.begin(), candidates.end(), [&](const Json& c) {
                    return c.at("clauseId") == id && !c.value("reviewOnly", false);
                });
                if (unresolved && candidate != candidates.end() && pendingReviewIds.insert(id).second) {
                    pendingReview.push_back(*candidate);
                    reviewRequests[id] = {{"clauseId", id}, {"validation", conditionValidation}};
                }
            }
            ++batchIndex;
            if (evidenceDriven && !reviewBatch && batchIndex == batches.size() && !deferredCandidates.empty()) {
                // A lower-grade proposal cannot settle the case while a more
                // severe deferred clause still has a plausible retrieval hit.
                auto bestRank = gradeOrder.size();
                for (const auto& proposal : proposals)
                    if (proposal.decision.grade.is_string())
                        bestRank = std::min(bestRank, size_t(gradeRank(proposal.decision.grade.get<std::string>())));
                Json expand = Json::array(), remaining = Json::array();
                for (const auto& candidate : deferredCandidates) {
                    const auto rank = gradeRank(candidate.at("grade").get<std::string>());
                    if (proposals.empty() || requestExpansion || !pendingReview.empty() || size_t(rank) < bestRank)
                        expand.push_back(candidate);
                    else
                        remaining.push_back(candidate);
                }
                deferredCandidates = std::move(remaining);
                if (!expand.empty())
                    expandCategories(expand);
            }
            if (evidenceDriven && batchIndex == batches.size() && reviewStart == std::numeric_limits<size_t>::max() &&
                !pendingReview.empty()) {
                reviewStart = batches.size();
                partition(pendingReview);
            }
        }
        if (evidenceDriven) {
            std::set<std::string> uniqueProposals;
            proposals.erase(std::remove_if(proposals.begin(), proposals.end(), [&](const ValidatedProposal& p) {
                return !uniqueProposals.insert(p.decision.refs.front().at("id").get<std::string>()).second;
            }), proposals.end());
            // Include independently verified alternatives in the global medical
            // comparison even when the model selected a different clause in a batch.
            std::set<std::string> proposedIds;
            for (const auto& proposal : proposals)
                proposedIds.insert(proposal.decision.refs.front().at("id").get<std::string>());
            bool objectiveSupplement = false;
            auto addVerified = [&](const Json& candidate) {
                const auto id = candidate.at("clauseId").get<std::string>();
                if (candidate.value("reviewOnly", false) || proposedIds.count(id) || !fullyVerifiedLogic(candidate.at("logic")))
                    return;
                auto trial = evidence;
                auto cached = objectiveDecisions.find(id);
                auto verified = cached != objectiveDecisions.end() ? std::move(cached->second)
                    : confirmModelClause(standard, material, trial, id, Json::array(), true);
                if (verified.status != "preliminary")
                    return;
                proposedIds.insert(id);
                appendUnique(programConfirmedIds, id);
                objectiveSupplement = true;
                proposals.push_back({std::move(verified), std::move(trial), Json::array()});
            };
            for (const auto& batch : batches)
                for (const auto& candidate : batch)
                    addVerified(candidate);
            for (const auto& candidate : deferredCandidates)
                addVerified(candidate);
            for (const auto& candidate : objectiveCandidates)
                addVerified(candidate);
            const bool haveAccepted = !proposals.empty();
            Json comparison = nullptr;
            Json validatedProposals = Json::array();
            for (const auto& proposal : proposals)
                validatedProposals.push_back({{"grade", proposal.decision.grade}, {"references", proposal.decision.refs},
                                               {"independent", proposal.independent}});
            size_t chosen = 0;
            bool comparisonValid = proposals.size() == 1 && !objectiveSupplement;
            if (proposals.size() > 1 || objectiveSupplement) {
                OrderedJson choices = OrderedJson::array();
                OrderedJson comparisonEvidence = OrderedJson::array();
                std::map<std::tuple<std::string, std::string, std::string, std::string>, std::string> evidenceIds;
                Strings ids, grades;
                for (const auto& proposal : proposals) {
                    const auto& ref = proposal.decision.refs.front();
                    ids.push_back(ref.at("id").get<std::string>());
                    appendUnique(grades, proposal.decision.grade.get<std::string>());
                    OrderedJson conditions = OrderedJson::array();
                    for (const auto& condition : ref.at("conditions")) {
                        Strings quotes;
                        for (const auto& fid : condition.at("factIds"))
                            for (const auto& fact : proposal.evidence.facts)
                                if (fact.id == fid) {
                                    auto key = std::make_tuple(fact.source, fact.event, fact.injuryEntity, fact.evidence);
                                    auto [entry, inserted] = evidenceIds.emplace(key, "Q" + std::to_string(evidenceIds.size() + 1));
                                    if (inserted)
                                        comparisonEvidence.push_back({{"id", entry->second}, {"quote", fact.evidence},
                                            {"sourceId", fact.source}, {"eventId", fact.event}, {"injuryId", fact.injuryEntity}});
                                    appendUnique(quotes, entry->second);
                                }
                        conditions.push_back({{"condition", condition.at("condition")}, {"evidenceIds", quotes}});
                    }
                    choices.push_back({{"clauseId", ref.at("id")}, {"grade", proposal.decision.grade},
                                       {"text", ref.at("text")}, {"conditions", conditions}});
                }
                const auto context = OrderedJson{{"assessmentType", input.type}, {"choices", choices},
                                                  {"evidence", comparisonEvidence}}.dump();
                if (withinBudget(context, 11500)) {
                    for (const auto& id : ids)
                        appendUnique(globalModelIds, id);
                    comparison = model.complete(Stage::Reference,
                        "比较已核验的候选条例和条件证据，区分同一损伤、独立损伤及更具体的适用条件。"
                        "conditions中的evidenceIds引用evidence中的原文及损伤归属。"
                        "结合标准适用范围和证据选择主参考条例。同一损伤选择实际适用的最高等级。"
                        "证据不足以选择时clauseId填null。仅从给出的条例中选择，简述理由。", context, ids, grades);
                } else
                    comparison = {{"clauseId", nullptr}, {"reason", "全局比较证据超过上下文预算"}};
                const auto selected = comparison.value("clauseId", Json(nullptr));
                const auto selectedId = selected.is_string() ? selected.get<std::string>() : std::string{};
                auto found = std::find_if(proposals.begin(), proposals.end(), [&](const ValidatedProposal& p) {
                    return p.decision.refs.front().at("id") == selectedId;
                });
                if (found == proposals.end()) {
                    bestDecision = baseDecision;
                    bestDecision.status = "needs_review";
                    appendUnique(bestDecision.warnings, "多个已核验条例的整体适用关系需要复核。");
                } else {
                    // The standard maps a proven injury to its highest applicable
                    // grade. Only compare automatically when every supporting fact
                    // identifies the same established injury.
                    auto singleEntity = [](const ValidatedProposal& proposal) {
                        std::string entity;
                        for (const auto& condition : proposal.decision.refs.front().at("conditions")) {
                            if (condition.value("met", Json(nullptr)) != true)
                                continue;
                            for (const auto& id : condition.at("factIds")) {
                                auto f = std::find_if(proposal.evidence.facts.begin(), proposal.evidence.facts.end(),
                                                      [&](const Fact& fact) { return fact.id == id; });
                                if (f == proposal.evidence.facts.end() || f->injuryEntity.empty() ||
                                    (!entity.empty() && entity != f->injuryEntity))
                                    return std::string{};
                                entity = f->injuryEntity;
                            }
                        }
                        return entity;
                    };
                    auto rank = [&](const ValidatedProposal& p) {
                        return gradeRank(p.decision.grade.get<std::string>());
                    };
                    const auto entity = singleEntity(*found);
                    if (!entity.empty())
                        for (auto it = proposals.begin(); it != proposals.end(); ++it)
                            if (singleEntity(*it) == entity && rank(*it) < rank(*found))
                                found = it;
                    comparison["programSelectedClauseId"] = found->decision.refs.front().at("id");
                    chosen = size_t(found - proposals.begin());
                    comparisonValid = true;
                }
            }
            if (comparisonValid) {
                bestDecision = std::move(proposals[chosen].decision);
                bestEvidence = std::move(proposals[chosen].evidence);
                separateConclusions = std::move(proposals[chosen].independent);
            }
            decision = std::move(bestDecision);
            if (haveAccepted && decision.status == "preliminary")
                evidence = std::move(bestEvidence);
            Json exclusionComparison = nullptr;
            bool globallyExcluded = !haveAccepted && input.type == "injury" && !exclusionCandidates.empty();
            if (globallyExcluded) {
                Json allCandidates = Json::array();
                OrderedJson summaries = OrderedJson::array();
                for (const auto& batch : batches)
                    for (const auto& candidate : batch) {
                        allCandidates.push_back(candidate);
                        summaries.push_back({{"clauseId", candidate.at("clauseId")}, {"grade", candidate.at("grade")},
                                             {"text", candidate.at("text")}});
                    }
                // Rebuild the scope globally, including partially supported
                // alternatives from batches that did not propose exclusion.
                auto globalScope = exclusionScope(allCandidates, exclusionChecks);
                if (globalScope.empty())
                    globallyExcluded = false;
                OrderedJson passages = OrderedJson::array();
                for (const auto& p : material.passages)
                    if (material.inScope(p))
                        passages.push_back({{"passageId", p.id()}, {"sourceId", p.source}, {"text", p.text}});
                OrderedJson scoped = OrderedJson::array();
                OrderedJson facts = OrderedJson::array();
                for (const auto& fact : evidence.facts) {
                    if (!fact.eligible && fact.certainty != "excluded" && fact.certainty != "uncertain" &&
                        fact.certainty != "conflicted")
                        continue;
                    OrderedJson refs = OrderedJson::array();
                    for (const auto& ref : fact.refs)
                        if (ref.contains("passageId"))
                            refs.push_back(OrderedJson(ref.at("passageId")));
                    auto dimensions = fact.dimensions();
                    dimensions.erase("provenance");
                    facts.push_back({{"id", fact.id}, {"field", fact.field}, {"injuryId", fact.injuryEntity},
                                     {"passageIds", refs}, {"dimensions", OrderedJson(dimensions)}});
                }
                Strings ids, grades;
                for (const auto& candidate : globalScope) {
                    ids.push_back(candidate.at("clauseId").get<std::string>());
                    scoped.push_back(OrderedJson(compactClause(candidate)));
                }
                OrderedJson context = {{"assessmentType", input.type}, {"allCandidates", summaries},
                                       {"exclusionCandidates", scoped}, {"sourcePassages", passages}, {"facts", facts},
                                       {"priorChecks", OrderedJson(exclusionChecks)}};
                globallyExcluded = false;
                if (!ids.empty() && withinBudget(context.dump(), 11500)) {
                    try {
                        for (const auto& id : ids)
                            appendUnique(globalModelIds, id);
                        exclusionComparison = model.complete(Stage::Reference,
                        "全局复核是否不构成轻微伤。根据全部原文和候选条例判断真实损伤及医学适用范围。"
                        "仅在所有合理适用的条例均有明确排除依据时填not_minor，clauseId填null。"
                        "checks仅列exclusionCandidates中足以排除相关条例的条件及逐字原文。"
                        "明确反证的relation填contradiction，未知条件填unknown。"
                        "已contradicted且有事实编号的条件仅填conditionId和status，引用字段留空。"
                        "若其他候选仍可能适用、证据不足或冲突，填insufficient或review。"
                        "无关条例无需逐条排除。additionalSelections填[]。", context.dump(), ids, grades, true);
                    } catch (const Error& error) {
                        if (error.code != "OUTPUT_TRUNCATED" && error.code != "CONTEXT_TOO_LONG" &&
                            error.code != "MODEL_CONTEXT_EXCEEDED")
                            throw;
                    }
                    if (exclusionComparison.is_object() && exclusionComparison.at("status") == "not_minor") {
                        const auto& checks = exclusionComparison.at("checks");
                        auto scope = exclusionScope(allCandidates, checks);
                        std::set<std::string> permitted(ids.begin(), ids.end());
                        globallyExcluded = !scope.empty() && std::all_of(scope.begin(), scope.end(), [&](const Json& c) {
                            return permitted.count(c.at("clauseId").get<std::string>()) != 0;
                        }) && confirmExclusions(material, scope, checks, &evidence);
                        if (globallyExcluded) {
                            exclusionQuotes.clear();
                            appendExclusionEvidence(scope, checks);
                        }
                    }
                }
            }
            if (globallyExcluded) {
                decision.status = "not_minor";
                decision.grade = nullptr;
                decision.missing.clear();
                negativeEvidence = join(exclusionQuotes, "；");
            }
            decision.diagnostics.update(stages);
            decision.diagnostics["inputBatches"] = std::move(inputBatches);
            decision.diagnostics["globalComparison"] = std::move(comparison);
            decision.diagnostics["exclusionComparison"] = std::move(exclusionComparison);
            decision.diagnostics["validatedProposals"] = std::move(validatedProposals);
            decision.diagnostics["categoryExpansion"] = categoryExpansion;
            Strings batchModelIds;
            for (const auto& batch : decision.diagnostics.at("inputBatches"))
                for (const auto& id : batch.at("clauseIds"))
                    appendUnique(batchModelIds, id.get<std::string>());
            Strings modelIds = batchModelIds;
            for (const auto& id : globalModelIds)
                appendUnique(modelIds, id);
            Strings finalIds;
            if (decision.status == "preliminary")
                for (const auto& ref : decision.refs)
                    if (ref.value("relation", "") == "supports")
                        appendUnique(finalIds, ref.at("id").get<std::string>());
            decision.diagnostics["batchModelInputClauseIds"] = batchModelIds;
            decision.diagnostics["globalModelInputClauseIds"] = globalModelIds;
            decision.diagnostics["programConfirmedClauseIds"] = programConfirmedIds;
            decision.diagnostics["finalClauseIds"] = finalIds;
            decision.diagnostics["modelInputClauseIds"] = modelIds;
            decision.diagnostics["retainedClauseIds"] = allAllowed;
                decision.diagnostics["independentConclusions"] = std::move(separateConclusions);
            decision.diagnostics["extractionCoverage"] = extractionCoverage;
            decision.diagnostics["workflow"] = "EVIDENCE";
        }
    }
    Json facts = Json::array();
    std::set<std::string> publicIds;
    for (const auto& f : evidence.facts)
        if (publicIds.insert(f.id).second)
            facts.push_back(f.json());
    for (const auto& w : evidence.warnings)
        appendUnique(warnings, w);
    for (const auto& w : decision.warnings)
        appendUnique(warnings, w);
    if (input.type == "disability" && input.treatment != "stable" && decision.status != "preliminary") {
        if (std::none_of(decision.missing.begin(), decision.missing.end(),
                         [](const std::string& item) { return hasAny(item, {"治疗终结", "临床效果稳定"}); }))
            decision.missing.emplace_back("确认原发损伤及相关并发症已治疗终结或临床效果稳定，并提供相应记录。");
        appendUnique(
            warnings,
            "鉴定时机尚未确认原发损伤及相关并发症治疗终结或临床效果稳定；依据该标准第4.2条，暂不输出伤残等级。");
    }
    if (!recognized.empty())
        appendUnique(warnings, "图片识别内容可能存在遗漏或误读，请核对原报告后使用。");
    if (decision.missing.size() > 20)
        decision.missing.resize(20);
    std::string summary = "现有材料不足以形成可靠的等级评估。", reasoning;
    if (decision.status == "preliminary") {
        summary = "初步考虑" + decision.grade.get<std::string>() + "。";
        for (const auto& ref : decision.refs)
            if (ref["grade"] == decision.grade && ref["relation"] == "supports") {
                summary = "可回查事实与本地条款 " + ref["id"].get<std::string>() + " 的条件初步相符，辅助评估为" +
                          decision.grade.get<std::string>() + "。";
                reasoning = "经来源核验的材料事实与本地条款 " + ref["id"].get<std::string>() + "（" +
                            ref["text"].get<std::string>() +
                            "）列出的适用条件相符。此结果仅为辅助评估，仍需专业人员结合完整材料复核。";
                break;
            }
    } else if (decision.status == "needs_review") {
        summary = "材料中存在需要复核的冲突或不确定事实，暂不输出等级。";
        Strings reasons;
        for (const auto& conflict : evidence.conflicts)
            reasons.push_back(conflict.at("reason").get<std::string>());
        std::sort(reasons.begin(), reasons.end());
        reasoning = "事实分析识别到以下复核事项：" +
                    (reasons.empty() ? std::string("关键事实仍待核实") : join(reasons, "；")) +
                    "。在复核完成前不输出等级。";
    } else if (decision.status == "not_applicable") {
        summary = "本次请求的鉴定事项适用其他标准。";
        reasoning = join(decision.warnings, "；");
    } else if (decision.status == "not_minor") {
        summary = "初步考虑不构成轻微伤，需专业人员复核。";
        reasoning = "原文依据：" + negativeEvidence + "。该结论仅供辅助评估，需专业人员复核。";
    } else if (!decision.missing.empty())
        reasoning = "当前资料不足以完成可靠评估。需补充或核实：" + join(decision.missing, "；") + "。";

    Json result = {{"schemaVersion", 2},
                   {"assessmentType", input.type},
                   {"standard", standard.document.at("standard")},
                   {"status", decision.status},
                   {"grade", decision.grade},
                   {"summary", summary},
                   {"reasoning", firstChars(reasoning, 8000)},
                   {"facts", facts},
                   {"factAudit", evidence.audit},
                   {"analysisSnapshot", snapshot(input, model, extractedEvidence)},
                   {"references", decision.refs},
                   {"conflicts", evidence.conflicts},
                   {"requiresReview", decision.status == "needs_review"},
                   {"recognizedText", recognized},
                   {"missingMaterials", decision.missing},
                   {"nextSteps", nextSteps},
                   {"createdAt", timestamp(std::time(nullptr), "%Y-%m-%dT%H:%M:%SZ")},
                   {"requestId", requestId},
                   {"model", model.info.text}};
    result["standard"].erase("sourceSha256");
    result["standard"].erase("noticeUrl");
    checkDeadline(model.deadline);
    if (warnings.size() > 20)
        warnings.resize(20);
    result["warnings"] = std::move(warnings);
    result["executionMetrics"] = model.metrics();
    result["retrievalDiagnostics"] = std::move(decision.diagnostics);
    if (result["retrievalDiagnostics"].contains("independentConclusions"))
        result["independentConclusions"] = result["retrievalDiagnostics"]["independentConclusions"];
    return result;
}

Json envelope(const Json& result) {
    Strings refs, notes = result["warnings"].get<Strings>();
    for (const auto& r : result["references"])
        refs.push_back(r["id"].get<std::string>() + " " + r["text"].get<std::string>());
    for (const auto& s : result["missingMaterials"])
        notes.push_back(s);
    Json legacy = {{"grade", result["grade"].is_null()
                                 ? (result["status"] == "not_minor" ? "不构成轻微伤" :
                                    result["status"] == "not_applicable" ? "不适用当前标准" : "需补充材料")
                                 : result["grade"].get<std::string>()},
                   {"summary", result["summary"]},
                   {"logic", result["reasoning"]},
                   {"matches", refs},
                   {"explanation", join(notes, "\n")}};
    Json part = {{"text", legacy.dump()}};
    return {{"result", result}, {"candidates", Json::array({{{"content", {{"parts", Json::array({part})}}}}})}};
}
} // namespace appraisal
