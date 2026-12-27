#include "appraisal.hpp"
#include "model_contract.hpp"
#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <limits>
#include <memory>
#include <utility>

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
                    "priorChecks是待核实的旧提议，须重新对照sourcePassages。"
                    "semantic_grounding_missing表示程序未能独立核实医学对应。重复相同结论不能增加证明力。"
                    "优先定位明确记载的医学概念、限定及损伤关系；没有新原文依据时保留unknown。"
                    "verifiedProofs为已核验的正反证，无需重复输出；保留与其明确冲突的原文。"
                    "逐一处理本批请求。可成立时必须给出未解决条件的原文定位，无法成立时保留未知或明确反证。"
                    "单个已核实事实可用factId定位，quote和passageId可留空由程序回查。"
                    "依据原文核对医学语义和数值，选择全部必要条件成立的最高适用等级。"
                    "全部必要条件成立时status填grade并填写clauseId。仍有必要条件不明时填review或insufficient。"
                    "复核单条候选时保留其clauseId，明确反证的relation填contradiction并引用原文，"
                    "未知条件填unknown，缺少记录不能作为反证。"
                    "checks可包含本批其他复核请求的条件。逐条核查所有请求，明确反证或未知均保留。"
                    "any已有满足分支时优先复用，先核对外层all尚未满足的条件及同一损伤关系。"
                    "同一conditionId仅在存在独立损伤证明或相互冲突的原文时分别输出，避免重复引文。relation表示条件结论及原文关系。"
                    "relation描述证据对条件的结论。条件不成立且有明确反证填contradiction，未知填unknown。"
                    "direct仅用于原文直接满足条件，医学改写用synonym或subtype，因果关系用causal并引用伤因。"
                    "已核实条件无需重复引用。其他有原文支持且可能改变等级或属于独立损伤的候选"
                    "放入additionalSelections并说明关系。同一损伤已选最高时省略较轻条款，无必要时填[]。"
                    "无法确认时填insufficient。" : evidenceDriven ?
                    "综合比较候选条例，选择本次损伤证据支持的最高适用等级。先核对部位、侧别、事件、因果及条件关系。"
                    "all要求全部成立，any要求任一成立。伤情由重到轻为重伤一级、重伤二级、轻伤一级、轻伤二级、轻微伤。"
                    "伤残一级最重，十级最轻。确认条例时status填grade。"
                    "state为satisfied或contradicted的条件已由程序核验，直接复用，checks无需重复。"
                    "bindingPending为true时单项已满足，仍需核对损伤关联；仅在原文明示因果时以causal引用完整关联原文。"
                    "facts以passageIds定位原文，未列assertion表示reported，number和unit为实测值及单位。"
                    "单一passageIds且无finding或quote时，可直接读取对应原文。"
                    "retrievalInjuryId仅为检索线索，需依原文核实损伤关系。"
                    "条件中的factIds是可选见证，结合facts中的injuryId选择同一损伤的证据；仅标准允许时跨损伤累计。"
                    "checks填写选中条例及其他可能改变等级的候选的未解决条件，包含conditionId、passageId、factIds、quote、rationale、relation。"
                    "all分支需覆盖每个未解决的必要条件，any分支只需证明一条成立路径。"
                    "relation说明原文与条件的关系。direct直接记载，synonym同义，subtype医学下位类型，"
                    "causal明确因果，contradiction明确矛盾，unknown未知，missing缺材料，conflict冲突。"
                    "direct表示原文直接满足全部限定，医学改写用synonym或subtype，因果用causal并引用伤因。"
                    "rationale简述医学对应依据。同一条件的同一引文只输出一次。facts的passageIds指向原文，quote逐字引用，factIds可为空。"
                    "若单个已核实事实足以定位证据，可只填该factId，quote和passageId留空由程序回查。"
                    "measurementPending表示数值待核，请定位包含部位、指标和实测值的连续原文，"
                    "在checks中给出quote及passageId，程序核算阈值。数值和时间阈值不得推断。"
                    "不同injuryId的事实不得拼接成同一损伤的因果或遗留后果。证据不足保留unknown。"
                    "reviewOnly仅供复核。无法确认条例时clauseId填null，status填insufficient或review。"
                    "otherCategories中若存在可能适用的损伤类别，填review并将clauseId置null以展开检索。"
                    "仅伤情且真实损伤均无适用轻微伤以上条款时可填not_minor。"
                    "只对医学上合理适用的条例列出足以排除的必要条件，不必逐条排除无关条例。"
                    "即使全案结论待核，也在checks保留有明确原文的contradiction条件。"
                    "程序已核实为contradicted的条件无需重复引用。"
                    "选中条例填grade。比较同一损伤的不同等级及独立损伤。仅将有原文支持且可能改变等级"
                    "或属于独立损伤的其他候选放入additionalSelections。"
                    "同一损伤已选最高适用等级时省略其余较轻条款。独立损伤须有各自证据。"
                    "说明separationBasis并给出条件证据，无必要时填[]。最多12条。"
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

bool fullyVerifiedLogic(const Json& node);

Json compactLogic(const Json& node, const std::string& clauseText, bool bindingPending = false, bool proven = false) {
    if (node.contains("children")) {
        const auto& original = node.at("children");
        const bool any = node.at("op") == "any";
        const bool fallback = node.value("fallbackOnUnknown", false);
        for (const auto& child : original)
            if (!any && !child.contains("children") && child.value("locked", false) &&
                child.value("state", "") == "contradicted" && !child.at("factIds").empty())
                return compactLogic(child, clauseText, bindingPending, proven);
        const bool optional = any && !fallback && proven && !bindingPending &&
            std::any_of(original.begin(), original.end(), fullyVerifiedLogic);
        Json children = Json::array();
        for (const auto& child : original) {
            // A coherent complete proof already exists for this clause.
            // Keep all verified alternatives, but omit unfinished branches
            // from the model packet. The full tree remains in the validator.
            if (optional && !fullyVerifiedLogic(child)) continue;
            // An objectively false alternative needs no model work while
            // another alternative is still open. The full tree is retained.
            if (any && !fallback && child.value("locked", false) && child.value("state", "") == "contradicted" &&
                !child.at("factIds").empty() && std::any_of(original.begin(), original.end(), [](const Json& other) {
                    return other.value("state", "") != "contradicted" || !other.value("locked", false);
                }))
                continue;
            children.push_back(compactLogic(child, clauseText, bindingPending, proven));
        }
        Json result = {{"op", node.at("op")}, {"children", children}};
        if (fallback) result["fallbackOnUnknown"] = true;
        return result;
    }
    const bool resolved = node.contains("state") &&
        (node.at("state") == "satisfied" || node.at("state") == "contradicted");
    Json result = Json::object();
    // Only unresolved leaves need a model response identifier. The validator
    // retains the complete tree and the proof identifiers for resolved leaves.
    if (!resolved || node.at("state") == "contradicted" || bindingPending)
        result["conditionId"] = node.at("conditionId");
    if (node.at("text") != clauseText)
        result["text"] = node.at("text");
    if (node.at("state") != "not_extracted")
        result["state"] = node.at("state");
    if (!resolved && node.at("locked") == true)
        result["locked"] = true;
    if (!resolved && node.value("measurementPending", false))
        result["measurementPending"] = true;
    // Resolved leaves still need their witness IDs for injury relationships.
    // The model can reuse these IDs without reproducing the quotations.
    if (!node.at("factIds").empty())
        result["factIds"] = node.at("factIds");
    return result;
}

Json compactClause(const Json& candidate, bool pruneProven = false) {
    Json result = {{"clauseId", candidate.at("clauseId")}, {"grade", candidate.at("grade")},
                   {"text", candidate.at("text")},
                   {"logic", compactLogic(candidate.at("logic"), candidate.at("text").get<std::string>(),
                                          candidate.value("bindingPending", false),
                                          pruneProven && candidate.value("objectiveComplete", false))}};
    if (candidate.value("bindingPending", false)) result["bindingPending"] = true;
    if (candidate.value("reviewOnly", false))
        result["reviewOnly"] = true;
    if (candidate.contains("retrievalInjuryId"))
        result["retrievalInjuryId"] = candidate.at("retrievalInjuryId");
    if (candidate.value("sourceExclusionCandidate", false)) result["sourceExclusionCandidate"] = true;
    return result;
}

Json compactClauses(const Json& candidates, bool pruneProven = false) {
    Json result = Json::array();
    for (const auto& candidate : candidates)
        result.push_back(compactClause(candidate, pruneProven));
    return result;
}

template<class Leaf>
bool satisfiedLogic(const Json& node, const Leaf& leaf) {
    if (node.contains("children")) {
        const auto& children = node.at("children");
        auto visit = [&](const Json& child) { return satisfiedLogic(child, leaf); };
        return node.at("op") == "any" ? std::any_of(children.begin(), children.end(), visit)
            : node.at("op") == "all" && !children.empty() && std::all_of(children.begin(), children.end(), visit);
    }
    return leaf(node);
}

bool fullyVerifiedLogic(const Json& node) {
    return satisfiedLogic(node, [](const Json& leaf) {
        return leaf.value("state", "") == "satisfied" && leaf.contains("factIds") && !leaf.at("factIds").empty();
    });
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
        const auto raw = page.at("text").get<std::string>();
        auto text = clinicalSourceText(raw);
        if (text != raw) appendUnique(warnings, "已移除图片中的鉴定结论或标准引用。");
        if (text.empty()) continue;
        texts.push_back("【图片" + std::to_string(n) + "】\n" + text);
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
    if (input.excludedAppraisalText) appendUnique(warnings, "已移除鉴定结论或标准引用，仅使用前述诊疗资料。");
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
    bool incompleteExtraction = false;
    constexpr int minimumExtractionChunk = 128;
    const std::string sourceText = input.description + "\n" + recognized;
    const int extractionChunk = model.config.chunkChars ? model.config.chunkChars : (evidenceDriven ? 5000 : 0);
    const bool splitSources = evidenceDriven || model.config.chunkChars != 0;
    if (evidenceDriven && !material.reviewReason.empty()) {
        // Event scope is unresolved before extraction. No model can select
        // the user's event from a date that is missing or ambiguous.
        for (const auto& source : sources)
            extractionCoverage.push_back({{"sourceId", source.id}, {"start", 0},
                                          {"end", length16(source.text)}, {"status", "event_scope_review"}});
    } else if (!splitSources) {
        std::string prompt = std::string(contract::factPrompt) + "\n\n" + contract::measurementPrompt;
        nlohmann::ordered_json body = {{"description", input.description}, {"recognizedText", recognized}};
        if (!input.date.empty()) {
            prompt += "\n\n" + std::string(contract::selectedDatePrompt);
            body["assessmentContext"] = {{"selectedInjuryDate", input.date}};
        }
        prompt +=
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
                        if (length16(chunk) > minimumExtractionChunk) {
                            auto smaller = chunks(chunk, (length16(chunk) + 1) / 2);
                            parts.erase(parts.begin() + i);
                            parts.insert(parts.begin() + i, smaller.begin(), smaller.end());
                            continue;
                        }
                        coverage("fact_limit");
                        incompleteExtraction = true;
                        appendUnique(warnings, "部分材料的事实提取达到上限，已保留提取结果并继续核验原文。");
                    } else
                        coverage("processed");
                    extracted.push_back({{"sourceId", source.id}, {"output", std::move(batch)}});
                    ++i;
                } catch (const Error& e) {
                    const bool sizeLimit = e.code == "CONTEXT_TOO_LONG" || e.code == "MODEL_CONTEXT_EXCEEDED";
                    const bool retryableSize = sizeLimit || e.code == "OUTPUT_TRUNCATED";
                    if (evidenceDriven && retryableSize && length16(chunk) > minimumExtractionChunk) {
                        auto smaller = chunks(chunk, (length16(chunk) + 1) / 2);
                        parts.erase(parts.begin() + i);
                        parts.insert(parts.begin() + i, smaller.begin(), smaller.end());
                        continue;
                    }
                    if (e.code == "OUTPUT_TRUNCATED") {
                        coverage("truncated");
                        incompleteExtraction |= evidenceDriven;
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
                        incompleteExtraction |= evidenceDriven;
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
        if (input.description.empty() && !input.images.empty()) {
            decision.status = "needs_review";
            appendUnique(decision.missing, "请核对图片原件并提供经核实的诊疗文字，以便判级。");
        }
        if (incompleteExtraction && decision.status != "needs_review")
            appendUnique(warnings, "部分原文事实提取不完整，已将对应原文保留在判级核验输入中。");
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
        // Explicit source counterevidence participates in the same candidate
        // workflow as positive findings. It must be visible before the model
        // makes its case-level choice.
        Json sourceCandidates = evidenceDriven && input.type == "injury"
            ? sourceExclusionCandidates(standard, material, evidence) : Json::array();
        for (const auto& source : sourceCandidates) {
            const auto id = source.at("clauseId").get<std::string>();
            auto mark = [&](Json& candidates) {
                auto found = std::find_if(candidates.begin(), candidates.end(),
                    [&](const Json& item) { return item.at("clauseId") == id; });
                if (found == candidates.end()) return false;
                (*found)["sourceExclusionCandidate"] = true;
                return true;
            };
            if (mark(allCandidates) || mark(deferredCandidates)) continue;
            allCandidates.push_back(source);
            appendUnique(allAllowed, id);
        }
        std::map<std::string, size_t> tokenCounts;
        auto tokenCount = [&](const std::string& text) {
            const auto key = sha256(text);
            auto found = tokenCounts.find(key);
            if (found != tokenCounts.end()) return found->second;
            return tokenCounts.emplace(key, model.tokenCount(text)).first->second;
        };
        auto withinBudget = [&](const std::string& text, size_t limit) {
            // Tokenization without special tokens cannot exceed the UTF-8 byte count.
            // Avoid a tokenizer request when this conservative bound is sufficient.
            return text.size() <= limit || tokenCount(text) <= limit;
        };
        struct ModelBatch {
            Json candidates;
            bool review;
            std::set<std::string> passages;
        };
        std::vector<ModelBatch> batches;
        struct ValidatedProposal {
            Decision decision;
            std::shared_ptr<Evidence> evidence;
            Json independent;
        };
        std::vector<ValidatedProposal> proposals;
        auto sameEvidence = [](const Evidence& a, const Evidence& b) {
            if (a.facts.size() != b.facts.size() || a.audit != b.audit || a.conflicts != b.conflicts ||
                a.missing != b.missing || a.reviewReasons != b.reviewReasons || a.warnings != b.warnings ||
                a.factLimitExceeded != b.factLimitExceeded) return false;
            for (size_t i = 0; i < a.facts.size(); ++i) {
                const auto& x = a.facts[i];
                const auto& y = b.facts[i];
                if (x.id != y.id || x.field != y.field || x.evidence != y.evidence || x.value != y.value ||
                    x.refs != y.refs || x.parents != y.parents || x.sourceFactIds != y.sourceFactIds ||
                    x.assertedCertainty != y.assertedCertainty || x.injuryEntity != y.injuryEntity ||
                    x.eligible != y.eligible || x.number != y.number || x.unit != y.unit ||
                    x.side != y.side || x.measurementAt != y.measurementAt || x.aggregateRegion != y.aggregateRegion ||
                    x.regionEvidence != y.regionEvidence || x.origin != y.origin ||
                    x.eventFromExtraction != y.eventFromExtraction || x.unpositionedQuotes != y.unpositionedQuotes ||
                    x.attributes != y.attributes || x.source != y.source || x.event != y.event || x.certainty != y.certainty)
                    return false;
            }
            return true;
        };
        auto storeProposal = [&](Decision decision, auto&& trial, Json independent) {
            // Repeated batches may return the same proof. Retain distinct
            // evidence and independent conclusions, but avoid comparing an
            // identical proposal with itself.
            std::shared_ptr<Evidence> snapshot;
            std::set<const Evidence*> different;
            for (const auto& saved : proposals) {
                if (saved.evidence != snapshot) {
                    if (different.count(saved.evidence.get())) continue;
                    if (!sameEvidence(*saved.evidence, trial)) {
                        different.insert(saved.evidence.get());
                        continue;
                    }
                    snapshot = saved.evidence;
                }
                if (saved.decision.grade == decision.grade && saved.decision.refs == decision.refs &&
                    saved.independent == independent) return;
            }
            if (!snapshot) snapshot = std::make_shared<Evidence>(std::forward<decltype(trial)>(trial));
            proposals.push_back({std::move(decision), std::move(snapshot), std::move(independent)});
        };
        std::set<std::string> objectiveIds;
        auto groupCandidates = [&](const Json& items) {
            if (!evidenceDriven)
                return items;
            std::map<std::string, size_t> order;
            std::vector<Json> grouped(items.begin(), items.end());
            for (const auto& item : grouped) {
                auto group = item.value("retrievalInjuryId", std::string{});
                if (!group.empty() && !order.count(group))
                    order.emplace(group, order.size());
            }
            auto position = [&](const Json& item) {
                auto group = item.value("retrievalInjuryId", std::string{});
                return group.empty() ? order.size() : order.at(group);
            };
            std::stable_sort(grouped.begin(), grouped.end(), [&](const Json& a, const Json& b) {
                return position(a) < position(b);
            });
            return Json(grouped);
        };
        auto splitPoint = [&](const Json& items) {
            const size_t middle = items.size() / 2;
            if (!evidenceDriven)
                return middle;
            size_t best = middle, distance = items.size();
            for (size_t i = 1; i < items.size(); ++i) {
                if (i < items.size() / 3 || i > items.size() * 2 / 3)
                    continue;
                auto left = items[i - 1].value("retrievalInjuryId", std::string{});
                auto right = items[i].value("retrievalInjuryId", std::string{});
                const size_t delta = i > middle ? i - middle : middle - i;
                if (left != right && delta < distance) {
                    best = i;
                    distance = delta;
                }
            }
            return best;
        };
        auto partition = [&](const Json& items, bool review = false) {
            if (items.empty())
                return;
            // The complete packet is budgeted below. Split there only when
            // the actual context or output cannot fit.
            batches.push_back({items, review, {}});
        };
        auto partitionForModel = [&](const Json& items) {
            Json pending = Json::array();
            for (const auto& candidate : items) {
                if (evidenceDriven && !candidate.value("reviewOnly", false) && fullyVerifiedLogic(candidate.at("logic"))) {
                    auto trial = evidence;
                    auto verified = confirmModelClause(standard, material, trial,
                        candidate.at("clauseId").get<std::string>(), Json::array(), true);
                    if (verified.status == "preliminary") {
                        if (objectiveIds.insert(candidate.at("clauseId").get<std::string>()).second)
                            storeProposal(std::move(verified), std::move(trial), Json::array());
                        // The model still decides applicability and final grade.
                        // Include the verified candidate in the same packet as
                        // unresolved candidates so a second comparison is optional.
                        auto complete = candidate;
                        complete["objectiveComplete"] = true;
                        pending.push_back(std::move(complete));
                        continue;
                    }
                    const auto trace = verified.diagnostics.value("conditionValidation", Json::array());
                    if (std::any_of(trace.begin(), trace.end(), [](const Json& item) {
                            return item.value("reason", std::string{}) == "condition_or_injury_binding_unresolved";
                        })) {
                        auto pendingBinding = candidate;
                        pendingBinding["bindingPending"] = true;
                        pending.push_back(std::move(pendingBinding));
                        continue;
                    }
                }
                pending.push_back(candidate);
            }
            partition(groupCandidates(pending));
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
        Decision baseDecision = decision;
        if (evidenceDriven) {
            baseDecision.grade = nullptr;
            baseDecision.status = "insufficient";
            baseDecision.refs = Json::array();
        }
        Decision bestDecision = decision;
        Evidence bestEvidence;
        bool additionalNeedsComparison = false;
        std::map<std::string, std::string> retrievalGroups;
        auto indexRetrievalGroups = [&](const Json& candidates) {
            for (const auto& candidate : candidates) {
                const auto group = candidate.value("retrievalInjuryId", std::string{});
                if (!group.empty())
                    retrievalGroups.emplace(candidate.at("clauseId").get<std::string>(), group);
            }
        };
        indexRetrievalGroups(allCandidates);
        indexRetrievalGroups(deferredCandidates);
        auto expandRelevant = [&](size_t consumed) {
            while (batches.size() == consumed && !deferredCandidates.empty()) {
                auto bestRank = gradeOrder.size();
                std::set<std::string> proposedGroups;
                std::set<std::string> proposedCategories;
                for (const auto& proposal : proposals)
                    if (proposal.decision.grade.is_string()) {
                        bestRank = std::min(bestRank, size_t(gradeRank(proposal.decision.grade.get<std::string>())));
                        const auto& ref = proposal.decision.refs.front();
                        const auto id = ref.at("id").get<std::string>();
                        proposedCategories.insert(ref.at("category").get<std::string>());
                        auto group = retrievalGroups.find(id);
                        if (group != retrievalGroups.end())
                            proposedGroups.insert(group->second);
                    }
                Json expand = Json::array(), remaining = Json::array();
                for (const auto& candidate : deferredCandidates) {
                    const auto rank = gradeRank(candidate.at("grade").get<std::string>());
                    const auto group = candidate.value("retrievalInjuryId", std::string{});
                    // A lower or equal grade can still be the more specific
                    // applicable clause for the same retrieved injury.
                    // Sending a candidate for an injury does not establish
                    // that another clause for it was resolved. Unassigned
                    // candidates in the same category can also be more specific.
                    if (proposals.empty() || requestExpansion || size_t(rank) < bestRank ||
                        (!group.empty() && !proposedGroups.count(group)) ||
                        (group.empty() && proposedCategories.count(candidate.at("category").get<std::string>())) ||
                        proposedGroups.count(group))
                        expand.push_back(candidate);
                    else
                        remaining.push_back(candidate);
                }
                deferredCandidates = std::move(remaining);
                requestExpansion = false;
                if (expand.empty())
                    break;
                expandCategories(expand);
            }
        };
        expandRelevant(0);
        struct ConditionProofStore {
            // Condition and source scope identify a proof bucket. Witnesses
            // retain their own citations and can be revalidated in another clause.
            std::map<std::pair<std::string, std::string>, Json> scopes;
            bool empty() const { return scopes.empty(); }
            bool resolved(const std::string& condition) const {
                bool found = false;
                for (const auto& [key, scope] : scopes) {
                    if (key.first != condition) continue;
                    const auto state = scope.at("state").get<std::string>();
                    if (state == "conflict") return false;
                    found |= state == "satisfied" || state == "contradicted";
                }
                return found;
            }
            Json checks() const {
                Json result = Json::array();
                for (const auto& [key, scope] : scopes)
                    for (const auto& witness : scope.at("witnesses")) result.push_back(witness.at("check"));
                return result;
            }
        };
        struct CandidateState {
            std::string grade;
            bool reviewOnly = false;
            bool pending = false;
            bool excluded = false;
            ConditionProofStore proofs;
            Json reviewRequest = nullptr;
            bool reviewQueued = false;
            bool bindingPending = false;
            size_t reviewOrigin = 0;
        };
        std::map<std::string, CandidateState> candidateStates;
        auto sameProof = [](const Json& a, const Json& b) {
            for (const char* key : {"conditionId", "status", "relation", "quote", "passageId"})
                if (a.value(key, std::string{}) != b.value(key, std::string{})) return false;
            return a.value("factIds", Json::array()) == b.value("factIds", Json::array()) &&
                   a.value("siteMapping", Json(nullptr)) == b.value("siteMapping", Json(nullptr));
        };
        auto saveProof = [&](const std::string& id, const Json& proof) {
            const auto& check = proof.at("check");
            std::set<std::string> scopeParts;
            for (const auto& fact : proof.at("facts")) {
                const auto injury = fact.value("injuryId", std::string{});
                const auto event = fact.value("eventId", std::string{});
                Json part = {{"injury", injury}, {"event", event}, {"side", fact.at("side")},
                             {"field", fact.at("field")}, {"time", fact.at("time")}};
                if (injury.empty() || event.empty() || event.front() == 'U') part["passage"] = check.at("passageId");
                scopeParts.insert(part.dump());
            }
            if (scopeParts.empty()) scopeParts.insert(check.value("passageId", std::string{}));
            const auto key = std::make_pair(check.at("conditionId").get<std::string>(), join(Strings(scopeParts.begin(), scopeParts.end()), "|"));
            auto& scope = candidateStates[id].proofs.scopes[key];
            if (scope.is_null()) scope = {{"state", "unknown"}, {"witnesses", Json::array()}};
            auto& witnesses = scope["witnesses"];
            if (std::none_of(witnesses.begin(), witnesses.end(), [&](const Json& prior) { return sameProof(prior.at("check"), check); }))
                witnesses.push_back(proof);
            const auto state = proof.at("state").get<std::string>();
            const auto prior = scope.at("state").get<std::string>();
            scope["state"] = prior == "unknown" ? state : prior == state ? prior : "conflict";
        };
        // Store only individual witnesses emitted by the validator. Recheck
        // them against the target condition when restoring or reusing them.
        auto rememberChecks = [&](const std::string& id, const Decision& result) {
            for (const auto& proof : result.diagnostics.value("validatedConditionProofs", Json::array()))
                saveProof(id, proof);
        };
        auto restoreChecks = [&](const std::string& id, Json checks) {
            const auto saved = candidateStates.find(id);
            auto restore = [&](const Json& check) {
                const auto cid = check.at("conditionId").get<std::string>();
                const auto same = [&](const Json& item) { return sameProof(item, check); };
                if (std::any_of(checks.begin(), checks.end(), same)) return;
                auto current = std::find_if(checks.begin(), checks.end(), [&](const Json& item) {
                    return item.value("conditionId", std::string{}) == cid;
                });
                if (current == checks.end()) checks.push_back(check);
                else {
                    // Replace an ungrounded proposal. Keep every grounded
                    // witness and contradiction for the scoped validator.
                    const auto quote = normalize(current->value("quote", std::string{}));
                    const auto passage = current->value("passageId", std::string{});
                    const bool grounded = !quote.empty() && std::any_of(material.passages.begin(), material.passages.end(),
                        [&](const Passage& p) { return p.id() == passage && material.inScope(p) && contains(p.text, quote); });
                    const auto status = current->value("status", std::string{});
                    if (status == "unknown" || (!grounded && current->value("relation", std::string{}) != "causal"))
                        *current = check;
                    else checks.push_back(check);
                }
            };
            if (saved != candidateStates.end())
                for (const auto& check : saved->second.proofs.checks()) restore(check);
            for (const auto& [otherId, state] : candidateStates) {
                if (otherId == id || state.proofs.empty()) continue;
                for (const auto& check : reusableConditionChecks(standard, otherId, id, state.proofs.checks()))
                    restore(check);
            }
            return checks;
        };
        auto hasPotential = [&](const std::string& id) {
            const auto found = candidateStates.find(id);
            return found != candidateStates.end() && found->second.pending && !found->second.reviewOnly;
        };
        auto clearPotential = [&](const std::string& id) {
            const auto found = candidateStates.find(id);
            if (found != candidateStates.end()) {
                found->second.pending = false;
                found->second.excluded = false;
            }
        };
        auto markPotential = [&](const std::string& id, const std::string& grade, bool reviewOnly) {
            auto& state = candidateStates[id];
            state.excluded = false;
            state.grade = grade;
            state.reviewOnly = reviewOnly;
            state.pending = true;
        };
        auto markExcluded = [&](const std::string& id) {
            auto& state = candidateStates[id];
            state.pending = false;
            state.excluded = true;
        };
        auto isExcluded = [&](const std::string& id) {
            const auto found = candidateStates.find(id);
            return found != candidateStates.end() && found->second.excluded;
        };
        auto candidateEntities = [&](const Json& candidate) {
            std::set<std::string> entities;
            auto collectIds = [&](const Json& ids) {
                for (const auto& id : ids)
                    for (const auto& fact : evidence.facts)
                        if (id == fact.id && fact.eligible && !fact.injuryEntity.empty())
                            entities.insert(fact.injuryEntity);
            };
            std::function<void(const Json&)> visit = [&](const Json& node) {
                if (node.contains("factIds")) collectIds(node.at("factIds"));
                if (node.contains("children"))
                    for (const auto& child : node.at("children")) visit(child);
            };
            visit(candidate.at("logic"));
            const auto state = candidateStates.find(candidate.at("clauseId").get<std::string>());
            if (state != candidateStates.end())
                for (const auto& proof : state->second.proofs.checks()) {
                    if (proof.contains("factIds")) collectIds(proof.at("factIds"));
                    const auto quote = normalize(proof.value("quote", std::string{}));
                    const auto passage = proof.value("passageId", std::string{});
                    if (quote.empty()) continue;
                    for (const auto& fact : evidence.facts)
                        if (fact.eligible && !fact.injuryEntity.empty() && contains(fact.evidence, quote) &&
                            std::any_of(fact.refs.begin(), fact.refs.end(), [&](const Json& ref) {
                                return ref.value("passageId", std::string{}) == passage;
                            })) entities.insert(fact.injuryEntity);
                }
            return entities;
        };
        auto sharesProvenInjury = [&](const Json& candidate, const ValidatedProposal& proposal) {
            const auto entities = candidateEntities(candidate);
            if (entities.empty()) return false;
            const auto& ref = proposal.decision.refs.front();
            auto matchesPath = [&](const Json& path) {
                for (const auto& condition : path)
                    for (const auto& id : condition.at("factIds"))
                        for (const auto& fact : proposal.evidence->facts)
                            if (id == fact.id && fact.eligible && entities.count(fact.injuryEntity)) return true;
                return false;
            };
            if (matchesPath(ref.at("conditions"))) return true;
            if (ref.contains("proofAlternatives"))
                for (const auto& path : ref.at("proofAlternatives"))
                    if (matchesPath(path)) return true;
            return false;
        };
        auto reviewCanAffect = [&](const Json& candidate, size_t bestRank) {
            // An independent candidate at the same grade cannot change the
            // case grade. Same-injury applicability is checked below.
            if (size_t(gradeRank(candidate.at("grade").get<std::string>())) < bestRank) return true;
            const auto id = candidate.at("clauseId").get<std::string>();
            const auto state = candidateStates.find(id);
            // A queued review can carry medical support even when the model
            // did not propose a grade. A more specific clause for this injury
            // must still reach comparison.
            if (!hasPotential(id) &&
                (state == candidateStates.end() || state->second.reviewRequest.is_null() ||
                 !medicalPendingSupport(candidate, state->second.reviewRequest.at("validation"),
                                        state->second.reviewRequest.at("priorChecks"), material, evidence))) return false;
            for (const auto& proposal : proposals) {
                if (!proposal.decision.grade.is_string() ||
                    size_t(gradeRank(proposal.decision.grade.get<std::string>())) != bestRank) continue;
                if (sharesProvenInjury(candidate, proposal)) return true;
            }
            return false;
        };
        auto reviewRequest = [&](const std::string& id) -> const Json* {
            const auto state = candidateStates.find(id);
            return state == candidateStates.end() || state->second.reviewRequest.is_null()
                ? nullptr : &state->second.reviewRequest;
        };
        auto reviewPacket = [&](const std::string& id) {
            Json packet = *reviewRequest(id);
            const auto& state = candidateStates.at(id);
            if (!state.proofs.empty()) packet["verifiedProofs"] = state.proofs.checks();
            return packet;
        };
        bool globalNegativeProposed = false;
        std::string completeBatchOutcome;
        Strings exclusionQuotes;
        auto rememberExclusions = [&](const Json& checks) {
            std::map<std::string, Json> byClause;
            for (const auto& check : checks) {
                const auto condition = check.value("conditionId", std::string{});
                const auto separator = condition.rfind(':');
                if (separator == std::string::npos) continue;
                const auto id = condition.substr(0, separator);
                if (check.value("status", std::string{}) != "contradicted") continue;
                auto& group = byClause[id];
                if (group.is_null()) group = Json::array();
                group.push_back(check);
            }
            for (const auto& [id, group] : byClause) {
                auto trial = evidence;
                const auto verified = confirmModelClause(standard, material, trial, id, group, true);
                rememberChecks(id, verified);
            }
        };
        Json inputBatches = Json::array();
        Strings globalModelIds, programConfirmedIds;
        std::string batchSelectedClause;
        Json separateConclusions = Json::array();
        Strings deferredGlobalReviews;
        std::map<std::string, Strings> factPassages;
        std::map<std::string, std::vector<const Fact*>> passageFacts;
        std::set<std::string> wholePassageFacts;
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
                    if (found == passagesById.end() ||
                        found->second->source != ref.value("sourceId", std::string{}) ||
                        !contains(found->second->text, f.evidence))
                        continue;
                    auto& linked = passageFacts[id];
                    if (std::find(linked.begin(), linked.end(), &f) == linked.end())
                        linked.push_back(&f);
                    appendUnique(factPassages[f.id], id);
                    if (found->second->text == f.evidence)
                        wholePassageFacts.insert(f.id);
                }
            }
        }
        std::vector<std::vector<std::pair<size_t, int>>> passageHits(material.passages.size());
        if (evidenceDriven) {
            // Identical passages with identical linked facts have the same
            // retrieval result. Keep passage positions separate for citations.
            using PassageQuery = std::pair<std::string, Strings>;
            std::map<PassageQuery, std::vector<std::pair<size_t, int>>> cachedHits;
            for (size_t i = 0; i < material.passages.size(); ++i) {
                const auto& p = material.passages[i];
                if (!material.inScope(p))
                    continue;
                std::vector<const Fact*> linked;
                Strings linkedIds;
                const auto linkedFacts = passageFacts.find(p.id());
                if (linkedFacts != passageFacts.end())
                    for (const auto* f : linkedFacts->second)
                        if (f->event.empty() || p.event.empty() || f->event == p.event) {
                            linked.push_back(f);
                            linkedIds.push_back(f->id);
                        }
                auto [entry, inserted] = cachedHits.try_emplace(PassageQuery{p.text, std::move(linkedIds)});
                auto& hits = entry->second;
                if (!inserted) {
                    passageHits[i] = hits;
                    continue;
                }
                std::vector<Fact> observations;
                for (const auto* fact : linked) observations.push_back(*fact);
                for (auto hit : standard.searchEvidence(p.text, 12, observations))
                    hits.emplace_back(hit, 1);
                if (!observations.empty())
                    for (auto hit : standard.searchEvidence("", 12, observations))
                        hits.emplace_back(hit, 2);
                passageHits[i] = hits;
            }
        }
        if (evidenceDriven && !batches.empty() && !proposals.empty()) {
            // Expand relevant candidates before the first model request.
            // The existing budget splitter still handles packets that do not fit.
            expandRelevant(batches.size());
            if (batches.size() > 1) {
                Json combined = Json::array();
                for (const auto& batch : batches)
                    for (const auto& candidate : batch.candidates) combined.push_back(candidate);
                batches = {ModelBatch{groupCandidates(combined), false, {}}};
            }
        }
        for (size_t batchIndex = 0; batchIndex < batches.size();) {
            const bool reviewBatch = batches[batchIndex].review;
            if (reviewBatch && !proposals.empty()) {
                size_t bestRank = gradeOrder.size();
                for (const auto& p : proposals)
                    if (p.decision.grade.is_string())
                        bestRank = std::min(bestRank, size_t(gradeRank(p.decision.grade.get<std::string>())));
                Json relevant = Json::array();
                for (const auto& candidate : batches[batchIndex].candidates)
                    if (reviewCanAffect(candidate, bestRank))
                        relevant.push_back(candidate);
                batches[batchIndex].candidates = std::move(relevant);
                if (batches[batchIndex].candidates.empty()) {
                    ++batchIndex;
                    continue;
                }
            }
            const auto candidates = batches[batchIndex].candidates;
            auto splitBatch = [&] {
                Json left = Json::array(), right = Json::array();
                const auto split = splitPoint(candidates);
                for (size_t i = 0; i < candidates.size(); ++i)
                    (i < split ? left : right).push_back(candidates[i]);
                batches[batchIndex].candidates = std::move(left);
                const auto scope = batches[batchIndex].passages;
                batches.insert(batches.begin() + batchIndex + 1, ModelBatch{std::move(right), reviewBatch, scope});
            };
            decision = baseDecision;
            Strings allowed, grades;
            for (const auto& candidate : candidates)
                allowed.push_back(candidate.at("clauseId").get<std::string>());
            for (const auto& c : candidates)
                appendUnique(grades, c.at("grade").get<std::string>());
            std::string scoped;
            if (!evidenceDriven) {
                Strings passages;
                for (const auto& p : material.passages)
                    if (material.inScope(p) && p.source == "description")
                        passages.push_back(p.text);
                scoped = join(passages, "\n");
            }
            const bool legacyLongSource = !evidenceDriven && length16(scoped) > 4000;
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
            if (evidenceDriven) {
                std::set<std::string> candidateIds;
                for (const auto& candidate : candidates) {
                    candidateIds.insert(candidate.at("clauseId").get<std::string>());
                    const auto entity = candidate.value("retrievalInjuryId", std::string{});
                    if (!entity.empty())
                        relevantEntities.insert(entity);
                }
                // A finding may have been extracted under a different field
                // from the clause predicate. Keep its injury context when
                // the original passage independently retrieved this clause.
                for (size_t i = 0; i < passageHits.size(); ++i) {
                    const bool hit = std::any_of(passageHits[i].begin(), passageHits[i].end(), [&](const std::pair<size_t, int>& entry) {
                        const auto& clause = standard.document.at("clauses")[entry.first];
                        return candidateIds.count(clause.at("id").get<std::string>()) != 0;
                    });
                    if (!hit)
                        continue;
                    const auto linked = passageFacts.find(material.passages[i].id());
                    if (linked != passageFacts.end())
                        for (const auto* f : linked->second) {
                            relevantIds.insert(f->id);
                            if (!f->injuryEntity.empty())
                                relevantEntities.insert(f->injuryEntity);
                        }
                }
                for (const auto& f : evidence.facts)
                    if (!f.injuryEntity.empty() && (relevantIds.count(f.id) || relevantFields.count(f.field)) &&
                        (material.selectedEvent.empty() || f.event == material.selectedEvent))
                        relevantEntities.insert(f.injuryEntity);
            }
            // A conflict is useful only with its witnesses. Include the full
            // connected set when any witness belongs to this packet, including
            // witnesses extracted under a different field or injury.
            std::set<std::string> conflictIds;
            OrderedJson scopedConflicts = OrderedJson::array();
            if (evidenceDriven) {
                std::set<std::string> packetIds = relevantIds;
                for (const auto& f : evidence.facts)
                    if (broadEvidence || relevantFields.count(f.field) ||
                        (!f.injuryEntity.empty() && relevantEntities.count(f.injuryEntity)))
                        packetIds.insert(f.id);
                std::vector<bool> included(evidence.conflicts.size(), false);
                bool changed;
                do {
                    changed = false;
                    for (size_t i = 0; i < evidence.conflicts.size(); ++i) {
                        const auto& conflict = evidence.conflicts.at(i);
                        if (included[i]) continue;
                        const bool linked = !conflict.contains("factIds") ||
                            std::any_of(conflict.at("factIds").begin(), conflict.at("factIds").end(), [&](const Json& fid) {
                                return fid.is_string() && packetIds.count(fid.get<std::string>());
                            });
                        if (!linked) continue;
                        included[i] = true;
                        changed = true;
                        scopedConflicts.push_back(OrderedJson(conflict));
                        if (conflict.contains("factIds"))
                            for (const auto& fid : conflict.at("factIds"))
                                if (fid.is_string()) {
                                    conflictIds.insert(fid.get<std::string>());
                                    packetIds.insert(fid.get<std::string>());
                                }
                    }
                } while (changed);
            }
            OrderedJson facts = OrderedJson::array();
            for (const auto& f : evidence.facts)
                if ((f.eligible || (evidenceDriven && (f.certainty == "conflicted" || f.certainty == "uncertain" ||
                                                        f.certainty == "excluded"))) &&
                    (evidenceDriven ? broadEvidence || conflictIds.count(f.id) || relevantIds.count(f.id) || relevantFields.count(f.field) ||
                                          (!f.injuryEntity.empty() && relevantEntities.count(f.injuryEntity))
                                    : legacyLongSource || relevantIds.count(f.id)) &&
                    (material.selectedEvent.empty() || f.event == material.selectedEvent || conflictIds.count(f.id))) {
                    OrderedJson item = {{"id", f.id}};
                    if (evidenceDriven)
                        item = OrderedJson(modelFact(f, factPassages[f.id], wholePassageFacts.count(f.id) != 0));
                    else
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
                    if (reviewRequest(id)) context["reviewRequests"].push_back(OrderedJson(reviewPacket(id)));
                }
            }
            std::set<size_t> requiredPassageIndexes;
            std::set<std::string> unprocessedPassages;
            if (evidenceDriven) {
                if (incompleteExtraction)
                    for (size_t i = 0; i < material.passages.size(); ++i) {
                        const auto& p = material.passages[i];
                        if (!material.inScope(p)) continue;
                        for (const auto& range : extractionCoverage) {
                            const auto status = range.value("status", std::string{});
                            if (range.value("sourceId", std::string{}) != p.source || status == "processed" || status == "empty") continue;
                            const int start = range.value("start", -1), end = range.value("end", -1);
                            if (start < 0 || end < 0 || (p.start < end && p.start + length16(p.text) > start)) {
                                requiredPassageIndexes.insert(i);
                                unprocessedPassages.insert(p.id());
                                break;
                            }
                        }
                    }
                if (!deferredCandidates.empty()) {
                    Strings categories;
                    for (const auto& candidate : deferredCandidates)
                        appendUnique(categories, candidate.at("category").get<std::string>());
                    context["otherCategories"] = categories;
                }
                context["conflicts"] = std::move(scopedConflicts);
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
                std::set<std::string> citedPassages;
                for (const auto& fact : facts)
                    if (fact.contains("passageIds"))
                        for (const auto& id : fact.at("passageIds"))
                            citedPassages.insert(id.get<std::string>());
                for (const auto& [score, i] : ranked) {
                    const auto& p = material.passages[i];
                    if (score || citedPassages.count(p.id()) || !matches(p.text,
                        R"([0-9０-９]|未见|未发现|未提示|否认|正常|疑似|考虑|可能|合并|伴有|导致|所致|遗留|后遗|分别|累计|合计)", 1).empty()) {
                        requiredPassageIndexes.insert(i);
                        if (i > 0 && material.passages[i - 1].source == p.source)
                            requiredPassageIndexes.insert(i - 1);
                        if (i + 1 < material.passages.size() && material.passages[i + 1].source == p.source)
                            requiredPassageIndexes.insert(i + 1);
                    }
                }
                context["sourcePassages"] = OrderedJson::array();
                if (!unprocessedPassages.empty()) context["unprocessedPassageIds"] = OrderedJson(unprocessedPassages);
                for (const auto& [score, i] : ranked) {
                    const auto& p = material.passages[i];
                    const auto linked = passageFacts.find(p.id());
                    if (!broadEvidence && !relevantEntities.empty() && !requiredPassageIndexes.count(i) &&
                        linked != passageFacts.end()) {
                        bool accounted = false, unrelated = true;
                        for (const auto* fact : linked->second) {
                            const auto& f = *fact;
                            accounted |= f.evidence == p.text;
                            unrelated &= f.eligible && !f.injuryEntity.empty() && !relevantEntities.count(f.injuryEntity) &&
                                         !relevantFields.count(f.field) && !relevantIds.count(f.id) && !f.number;
                        }
                        // Keep unlinked text, counterevidence and neighbouring
                        // passages. Omit only a fully accounted unrelated injury.
                        if (accounted && unrelated)
                            continue;
                    }
                    context["sourcePassages"].push_back({{"passageId", p.id()}, {"sourceId", p.source},
                                                        {"eventId", p.event}, {"text", p.text}});
                }
            } else if (length16(scoped) <= 4000)
                context["source"] = scoped;
            if (evidenceDriven && !batches[batchIndex].passages.empty()) {
                const auto& scope = batches[batchIndex].passages;
                auto& passages = context["sourcePassages"];
                for (auto it = passages.begin(); it != passages.end();)
                    if (!scope.count(it->at("passageId").get<std::string>())) it = passages.erase(it);
                    else ++it;
                auto& scopedFacts = context["facts"];
                for (auto it = scopedFacts.begin(); it != scopedFacts.end();) {
                    if (!it->contains("passageIds")) { ++it; continue; }
                    auto& ids = it->at("passageIds");
                    for (auto p = ids.begin(); p != ids.end();)
                        if (!scope.count(p->get<std::string>())) p = ids.erase(p);
                        else ++p;
                    if (ids.empty()) it = scopedFacts.erase(it);
                    else ++it;
                }
                std::set<std::string> visibleFacts;
                for (const auto& fact : scopedFacts) visibleFacts.insert(fact.at("id").get<std::string>());
                std::function<void(OrderedJson&)> scopeLogic = [&](OrderedJson& node) {
                    if (node.contains("children"))
                        for (auto& child : node["children"]) scopeLogic(child);
                    if (node.contains("factIds")) {
                        auto& ids = node["factIds"];
                        for (auto it = ids.begin(); it != ids.end();)
                            if (!visibleFacts.count(it->get<std::string>())) it = ids.erase(it);
                            else ++it;
                        if (ids.empty()) node.erase("factIds");
                    }
                };
                for (auto& clause : context["clauses"]) scopeLogic(clause["logic"]);
                context["sourcePassagesScoped"] = true;
                if (context.contains("reviewRequests"))
                    for (auto& request : context["reviewRequests"])
                        for (const char* field : {"priorChecks", "verifiedProofs"}) {
                            if (!request.contains(field)) continue;
                            auto& checks = request[field];
                            for (auto it = checks.begin(); it != checks.end();)
                                if (!scope.count(it->value("passageId", std::string{}))) it = checks.erase(it);
                                else ++it;
                        }
            }
            bool contextTooLong = evidenceDriven && !withinBudget(context.dump(), 11500);
            if (contextTooLong) {
                const auto compact = OrderedJson(compactClauses(candidates, true));
                if (context.at("clauses") != compact) {
                    context["clauses"] = compact;
                    contextTooLong = !withinBudget(context.dump(), 11500);
                }
            }
            if (contextTooLong) {
                if (candidates.size() > 1) {
                    splitBatch();
                    continue;
                }
                // Split the source passages for one clause while retaining
                // objective witnesses and prior review citations in both packets.
                std::set<std::string> required;
                for (const auto& id : relevantIds)
                    for (const auto& passage : factPassages[id]) required.insert(passage);
                const auto id = candidates.front().at("clauseId").get<std::string>();
                if (reviewRequest(id)) {
                    const auto packet = reviewPacket(id);
                    for (const char* field : {"priorChecks", "verifiedProofs"})
                        if (packet.contains(field))
                            for (const auto& check : packet.at(field))
                                required.insert(check.value("passageId", std::string{}));
                }
                if (!batches[batchIndex].passages.empty())
                    for (auto it = required.begin(); it != required.end();)
                        if (!batches[batchIndex].passages.count(*it)) it = required.erase(it);
                        else ++it;
                std::vector<std::string> movable;
                for (const auto& passage : context.at("sourcePassages")) {
                    const auto pid = passage.at("passageId").get<std::string>();
                    if (!required.count(pid)) movable.push_back(pid);
                }
                if (movable.size() >= 2) {
                    std::set<std::string> left = required, right = required;
                    for (size_t i = 0; i < movable.size(); ++i)
                        (i < (movable.size() + 1) / 2 ? left : right).insert(movable[i]);
                    batches[batchIndex].passages = std::move(left);
                    batches.insert(batches.begin() + batchIndex + 1, ModelBatch{candidates, reviewBatch, std::move(right)});
                    continue;
                }
                // Required witnesses can themselves exceed the budget. Split
                // those passages too; the validator retains their full proofs
                // across batches. Never treat an omitted passage as negative.
                std::vector<std::string> allPassages;
                for (const auto& passage : context.at("sourcePassages"))
                    allPassages.push_back(passage.at("passageId").get<std::string>());
                if (allPassages.size() >= 2) {
                    const auto middle = allPassages.begin() + allPassages.size() / 2;
                    batches[batchIndex].passages = std::set<std::string>(allPassages.begin(), middle);
                    batches.insert(batches.begin() + batchIndex + 1,
                        ModelBatch{candidates, reviewBatch, std::set<std::string>(middle, allPassages.end())});
                    continue;
                }
                throw Error(502, "CONTEXT_TOO_LONG", "单条条例的证据超过判级输入预算，请人工复核。");
            }
            Json answer;
            try {
                std::string instruction = assessmentInstruction(reviewBatch, evidenceDriven);
                if (evidenceDriven && !batches[batchIndex].passages.empty())
                    instruction += "本批仅提供部分原文，缺少记录不能作为否定依据；复用已核验条件。";
                if (!unprocessedPassages.empty())
                    instruction += "unprocessedPassageIds对应原文未完整提取事实，请直接核对原文；缺少事实条目不能作为否定依据。";
                answer = model.complete(reviewBatch ? Stage::Review : Stage::Reference, instruction,
                    context.dump(), allowed, grades, true);
            } catch (const Error& error) {
                if (!evidenceDriven || (error.code != "OUTPUT_TRUNCATED" && error.code != "CONTEXT_TOO_LONG" &&
                                        error.code != "MODEL_CONTEXT_EXCEEDED") || candidates.size() <= 1)
                    throw;
                splitBatch();
                continue;
            }
            const Json initialProposal = reviewBatch ? Json(nullptr) : answer;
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
            if (evidenceDriven && input.type == "injury" && !reviewBatch &&
                (answer.value("status", std::string{}) == "insufficient" || answer.value("status", std::string{}) == "not_minor") &&
                batches.size() == 1 && batches[batchIndex].passages.empty() && deferredCandidates.empty() &&
                std::all_of(allAllowed.begin(), allAllowed.end(), [&](const std::string& id) {
                    return std::find(allowed.begin(), allowed.end(), id) != allowed.end();
                }) && std::all_of(material.passages.begin(), material.passages.end(), [&](const Passage& p) {
                    return !material.inScope(p) || passageIds.count(p.id()) != 0;
                }))
                completeBatchOutcome = answer.at("status").get<std::string>();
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
                    auto quote = normalize(check.value("quote", std::string{}));
                    auto passage = check.value("passageId", std::string{});
                    bool quoteFilled = false;
                    if (quote.empty() && check.contains("factIds") && check.at("factIds").is_array() &&
                        check.at("factIds").size() == 1 && check.at("factIds").at(0).is_string()) {
                        const auto fid = check.at("factIds").at(0).get<std::string>();
                        const auto fact = std::find_if(evidence.facts.begin(), evidence.facts.end(),
                            [&](const Fact& f) { return f.id == fid && f.eligible && factIds.count(fid); });
                        if (fact != evidence.facts.end() && length16(fact->evidence) <= 240 && !fact->evidence.empty()) {
                            Strings locations;
                            for (const auto& p : material.passages)
                                if (passageIds.count(p.id()) && material.inScope(p) && contains(p.text, fact->evidence))
                                    locations.push_back(p.id());
                            if (locations.size() == 1 || std::find(locations.begin(), locations.end(), passage) != locations.end()) {
                                if (std::find(locations.begin(), locations.end(), passage) == locations.end())
                                    passage = locations.front();
                                quote = fact->evidence;
                                check["quote"] = quote;
                                check["passageId"] = passage;
                                quoteFilled = true;
                            }
                        }
                    }
                    if (quote.empty())
                        continue;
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
                    if (rebound || removed || quoteFilled)
                        citationRepairs.push_back({{"conditionId", check.value("conditionId", std::string{})},
                                                   {"passageRebound", rebound}, {"quoteFromFact", quoteFilled},
                                                   {"removedFactIds", removed}});
                }
                return bound;
            };
            auto unresolvedChecks = [&](const std::string& id, const Json& checks) {
                auto bound = bindCitations(checks);
                return evidenceDriven ? selectUnresolvedChecks(candidates, id, bound, material, evidence) : bound;
            };
            // An opaque clause cannot be proved by the local tree. A model's
            // bare selection is retrieval interest, not evidence of applicability.
            // Keep it in the global gate only when its proposed support can be
            // located in the material supplied to this batch.
            auto groundedReviewOnly = [&](const std::string& id, const Json& checks) {
                const auto* clause = standard.findClause(id);
                if (!clause) return false;
                const auto bound = bindCitations(checks);
                return std::any_of(bound.begin(), bound.end(), [&](const Json& check) {
                    const auto relation = check.value("relation", std::string{});
                    const auto quote = normalize(check.value("quote", std::string{}));
                    const auto passage = check.value("passageId", std::string{});
                    return check.value("conditionId", std::string{}).rfind(id + ":", 0) == 0 &&
                        (relation == "direct" || relation == "synonym" || relation == "subtype" || relation == "causal") &&
                        !quote.empty() && clauseEvidenceSiteCompatible(clause->at("text").get<std::string>(), quote) &&
                        citationValid(check) && passageIds.count(passage) &&
                        std::any_of(material.passages.begin(), material.passages.end(), [&](const Passage& p) {
                            return p.id() == passage && material.inScope(p) && contains(p.text, quote);
                        });
                });
            };
            if (evidenceDriven && selected.is_string() &&
                (answer.at("status") == "grade" || answer.at("status") == "review")) {
                auto candidate = std::find_if(candidates.begin(), candidates.end(), [&](const Json& c) {
                    return c.at("clauseId") == selected;
                });
                if (candidate != candidates.end() && candidate->value("reviewOnly", false) &&
                    groundedReviewOnly(selected.get<std::string>(), answer.at("checks")))
                    markPotential(selected.get<std::string>(), candidate->at("grade").get<std::string>(), true);
            }
            auto queueReview = [&](const std::string& id, const Json& checks, const Json& validation) {
                if (reviewBatch) return;
                auto candidate = std::find_if(candidates.begin(), candidates.end(), [&](const Json& c) {
                    return c.at("clauseId") == id && !c.value("reviewOnly", false);
                });
                if (candidate == candidates.end()) return;
                // A tree can have individually proven leaves while their
                // injury binding remains unresolved. Expose those leaves for
                // an explicit causal witness during the targeted review.
                std::set<std::string> proven;
                bool bindingUnresolved = false;
                if (validation.is_array())
                    for (const auto& item : validation) {
                        const auto reason = item.value("reason", std::string{});
                        if (reason == "objective_satisfied" || reason == "semantic_supported" || reason == "measurement_verified")
                            proven.insert(item.value("conditionId", std::string{}));
                        bindingUnresolved |= reason == "condition_or_injury_binding_unresolved";
                    }
                if (bindingUnresolved && satisfiedLogic(candidate->at("logic"), [&](const Json& leaf) {
                        return proven.count(leaf.value("conditionId", std::string{})) != 0;
                    })) candidateStates[id].bindingPending = true;
                std::set<std::string> failed;
                std::set<std::string> optionalAlternatives;
                std::function<void(const Json&)> collectOptionalIds = [&](const Json& node) {
                    if (node.contains("children")) {
                        for (const auto& child : node.at("children")) collectOptionalIds(child);
                    } else if (node.contains("conditionId"))
                        optionalAlternatives.insert(node.at("conditionId").get<std::string>());
                };
                std::function<void(const Json&)> findOptional = [&](const Json& node) {
                    if (!node.contains("children")) return;
                    const auto& children = node.at("children");
                    const bool satisfied = node.value("op", "") == "any" &&
                        std::any_of(children.begin(), children.end(), fullyVerifiedLogic);
                    for (const auto& child : children) {
                        if (satisfied && !fullyVerifiedLogic(child)) collectOptionalIds(child);
                        else findOptional(child);
                    }
                };
                findOptional(candidate->at("logic"));
                Json pendingValidation = Json::array();
                std::set<std::string> traced;
                if (validation.is_array())
                    for (const auto& item : validation) {
                        traced.insert(item.value("conditionId", std::string{}));
                        const auto reason = item.value("reason", std::string{});
                        // Leaf-level reasons already identify the missing work.
                        // A clause-wide incomplete marker adds no locator.
                        if (reason == "condition_evidence_incomplete") continue;
                        if (optionalAlternatives.count(item.value("conditionId", std::string{}))) continue;
                        if (reason != "objective_satisfied" && reason != "objective_contradicted" &&
                            reason != "semantic_supported" && reason != "measurement_verified")
                        {
                            failed.insert(item.value("conditionId", std::string{}));
                            pendingValidation.push_back(item);
                        }
                    }
                std::function<void(const Json&)> unanswered = [&](const Json& node) {
                    if (node.contains("children")) {
                        for (const auto& child : node.at("children")) unanswered(child);
                        return;
                    }
                    const auto cid = node.value("conditionId", std::string{});
                    const auto state = node.value("state", std::string{});
                    if (cid.empty() || traced.count(cid) || optionalAlternatives.count(cid) ||
                        state == "satisfied" || state == "contradicted") return;
                    failed.insert(cid);
                    pendingValidation.push_back({{"conditionId", cid}, {"reason", "model_condition_unanswered"}});
                };
                unanswered(candidate->at("logic"));
                auto& state = candidateStates[id];
                // A source split may omit conditions from an earlier packet.
                // Keep their unresolved tasks until a later packet actually
                // resolves them, together with their original locators.
                if (!state.reviewRequest.is_null()) {
                    for (const auto& item : state.reviewRequest.at("validation")) {
                        const auto cid = item.value("conditionId", std::string{});
                        const bool resolved = state.proofs.resolved(cid);
                        if (!cid.empty() && !traced.count(cid) && !optionalAlternatives.count(cid) && !resolved &&
                            failed.insert(cid).second)
                            pendingValidation.push_back(item);
                    }
                }
                Json prior = Json::array();
                for (const auto& check : checks) {
                    const auto cid = check.value("conditionId", std::string{});
                    if (cid.rfind(id + ":", 0) == 0 && !optionalAlternatives.count(cid) &&
                        (failed.count(cid) || failed.count(id)))
                    {
                        auto locator = check;
                        locator.erase("rationale");
                        prior.push_back(std::move(locator));
                    }
                }
                const bool firstRequest = state.reviewRequest.is_null();
                if (!state.reviewRequest.is_null()) {
                    // A clause may be split across source batches. Keep prior
                    // locators for conditions still unresolved in this trial.
                    for (const auto& check : state.reviewRequest.at("priorChecks")) {
                        const auto cid = check.value("conditionId", std::string{});
                        if ((failed.count(cid) || failed.count(id)) && !optionalAlternatives.count(cid) &&
                            std::find(prior.begin(), prior.end(), check) == prior.end())
                            prior.push_back(check);
                    }
                }
                state.reviewRequest = {{"clauseId", id}, {"validation", pendingValidation}, {"priorChecks", prior}};
                state.reviewQueued = true;
                if (firstRequest) state.reviewOrigin = inputBatches.size() - 1;
            };
            auto rememberPotential = [&](const std::string& id, const Json& validation, const Json& checks,
                                         bool emptyPrimary = false) {
                if (!validation.is_array() || checkClause(standard, id, material, evidence) == false) return;
                const bool grounded = unresolvedGradeProposal(validation, emptyPrimary);
                auto candidate = std::find_if(candidates.begin(), candidates.end(),
                    [&](const Json& c) { return c.at("clauseId") == id; });
                if (grounded && candidate != candidates.end() &&
                    medicalPendingSupport(*candidate, validation, bindCitations(checks), material, evidence))
                    markPotential(id, candidate->at("grade").get<std::string>(), false);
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
            bool primaryAlreadyStored = false;
            bool gradingCitationsInInput = false;
            Json conditionValidation = nullptr;
            Json conditionRebindings = Json::array();
            Json targetedMeasurements = Json::array();
            Json reviewValidation = Json::array();
            Evidence trialEvidence = evidence;
            if (answer.at("status") == "grade" && selected.is_string() &&
                std::find(allowed.begin(), allowed.end(), selected.get<std::string>()) != allowed.end()) {
                const auto checks = unresolvedChecks(selected.get<std::string>(), answer.at("checks"));
                Decision confirmed;
                gradingCitationsInInput = citationsValid(checks);
                if (gradingCitationsInInput) {
                    const auto restored = restoreChecks(selected.get<std::string>(), checks);
                    if (evidenceDriven && restored.empty() && objectiveIds.count(selected.get<std::string>())) {
                        const auto saved = std::find_if(proposals.begin(), proposals.end(), [&](const ValidatedProposal& p) {
                            return p.decision.refs.front().at("id") == selected;
                        });
                        if (saved != proposals.end()) {
                            confirmed = saved->decision;
                            trialEvidence = *saved->evidence;
                            primaryAlreadyStored = true;
                        }
                    }
                    if (!primaryAlreadyStored)
                        confirmed = confirmModelClause(standard, material, trialEvidence, selected.get<std::string>(), restored, evidenceDriven);
                    rememberChecks(selected.get<std::string>(), confirmed);
                }
                if (evidenceDriven) {
                    conditionValidation = confirmed.diagnostics.value("conditionValidation", Json::array());
                    conditionRebindings = confirmed.diagnostics.value("conditionRebindings", Json::array());
                    targetedMeasurements = confirmed.diagnostics.value("targetedMeasurements", Json::array());
                    if (!gradingCitationsInInput)
                        conditionValidation.push_back({{"conditionId", selected}, {"reason", "citation_outside_input"}});
                }
                if (confirmed.status == "preliminary") {
                    decision = std::move(confirmed);
                    accepted = true;
                    if (evidenceDriven && !reviewBatch) batchSelectedClause = selected.get<std::string>();
                    if (!evidenceDriven)
                        evidence = trialEvidence;
                }
            }
            if (evidenceDriven && selected.is_string()) {
                const auto id = selected.get<std::string>();
                if (accepted) {
                    clearPotential(id);
                } else if (answer.at("status") == "grade" && conditionValidation.is_array()) {
                    // A selected grade without its required checks remains
                    // unresolved across batches until reviewed or contradicted.
                    const bool incompleteProposal = answer.at("checks").empty() || !gradingCitationsInInput ||
                        std::any_of(conditionValidation.begin(), conditionValidation.end(), [](const Json& item) {
                            const auto reason = item.value("reason", std::string{});
                            return reason == "duplicate_condition_id" || reason == "invalid_condition_id";
                        });
                    rememberPotential(id, conditionValidation, answer.at("checks"), incompleteProposal);
                } else if (answer.at("status") == "review" &&
                           std::find(allowed.begin(), allowed.end(), id) != allowed.end()) {
                    // A reviewed proposal may still be medically plausible.
                    // Validate its cited conditions without accepting its grade.
                    const auto checks = unresolvedChecks(id, answer.at("checks"));
                    gradingCitationsInInput = citationsValid(checks);
                    if (gradingCitationsInInput && !checks.empty()) {
                        const auto restored = restoreChecks(id, checks);
                        auto reviewed = confirmModelClause(standard, material, trialEvidence, id, restored, true);
                        rememberChecks(id, reviewed);
                        conditionValidation = reviewed.diagnostics.value("conditionValidation", Json::array());
                        rememberPotential(id, conditionValidation, checks);
                    }
                }
            }
            if (evidenceDriven && !answer.at("checks").empty()) {
                const auto bound = bindCitations(answer.at("checks"));
                for (const auto& candidate : candidates) {
                    const auto id = candidate.at("clauseId").get<std::string>();
                    if (selected == id || candidate.value("reviewOnly", false)) continue;
                    Json scoped = Json::array();
                    for (const auto& check : bound)
                        if (check.value("conditionId", std::string{}).rfind(id + ":", 0) == 0)
                            scoped.push_back(check);
                    if (scoped.empty() || !citationsValid(scoped)) continue;
                    auto trial = evidence;
                    auto restored = restoreChecks(id, selectUnresolvedChecks(Json::array({candidate}), id, scoped, material, trial));
                    auto verified = confirmModelClause(standard, material, trial, id, restored, true);
                    rememberChecks(id, verified);
                    if (verified.status == "preliminary") {
                        storeProposal(std::move(verified), std::move(trial), Json::array());
                        additionalNeedsComparison = true;
                        clearPotential(id);
                    } else {
                        const auto validation = verified.diagnostics.value("conditionValidation", Json::array());
                        rememberPotential(id, validation, scoped);
                        if (hasPotential(id)) queueReview(id, scoped, validation);
                    }
                }
            }
            if (evidenceDriven && reviewBatch) {
                const auto bound = bindCitations(answer.at("checks"));
                for (const auto& candidate : candidates) {
                    const auto id = candidate.at("clauseId").get<std::string>();
                    if (!hasPotential(id)) continue;
                    Json scopedChecks = Json::array();
                    for (const auto& check : bound)
                        if (check.value("conditionId", std::string{}).rfind(id + ":", 0) == 0)
                            scopedChecks.push_back(check);
                    const bool citations = !scopedChecks.empty() && exclusionCitationsValid(scopedChecks);
                    if (citations) rememberExclusions(scopedChecks);
                    const bool excluded = citations && confirmExclusions(material, Json::array({candidate}), scopedChecks, &evidence);
                    reviewValidation.push_back({{"clauseId", id}, {"reason", scopedChecks.empty() ? "no_checks" :
                        !citations ? "citation_outside_input" : excluded ? "excluded" : "exclusion_unconfirmed"}});
                    if (excluded) {
                        markExcluded(id);
                    }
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
            // Evidence workflow diagnostics are recorded per batch below.
            // A last-batch summary would misrepresent the global decision.
            if (!evidenceDriven) {
                decision.diagnostics["modelClauseId"] = selected;
                decision.diagnostics["modelGrade"] = nullptr;
                if (selected.is_string())
                    for (const auto& candidate : candidates)
                        if (candidate.at("clauseId") == selected)
                            decision.diagnostics["modelGrade"] = candidate.at("grade");
                decision.diagnostics["modelStatus"] = answer.at("status");
                decision.diagnostics["modelChecks"] = answer.at("checks");
            }
            if (evidenceDriven) {
                auto scopedChecks = answer.at("status") == "not_minor" ? bindCitations(answer.at("checks"))
                                                                        : Json::array();
                const bool validNewExclusions = exclusionCitationsValid(scopedChecks);
                if (answer.at("status") == "not_minor" && validNewExclusions)
                    for (const auto& candidate : candidates) {
                        const auto state = candidateStates.find(candidate.at("clauseId").get<std::string>());
                        if (state == candidateStates.end()) continue;
                        for (const auto& check : state->second.proofs.checks())
                            if (check.value("status", "") == "contradicted" &&
                                std::none_of(scopedChecks.begin(), scopedChecks.end(),
                                             [&](const Json& prior) { return sameProof(prior, check); }))
                                scopedChecks.push_back(check);
                    }
                Json scopedExclusions = answer.at("status") == "not_minor"
                    ? exclusionScope(candidates, scopedChecks, &evidence) : Json::array();
                const bool exclusionProposed = input.type == "injury" && answer.at("status") == "not_minor" &&
                    validNewExclusions &&
                    (selected.is_null() || (selected.is_string() &&
                     std::find(allowed.begin(), allowed.end(), selected.get<std::string>()) != allowed.end())) &&
                    !scopedExclusions.empty();
                const bool excluded = exclusionProposed && confirmExclusions(material, scopedExclusions, scopedChecks, &evidence);
                if (excluded) rememberExclusions(scopedChecks);
                if (excluded && selected.is_null() && !reviewBatch && batches.size() == 1 &&
                    deferredCandidates.empty() && batches[batchIndex].passages.empty() &&
                    std::all_of(allAllowed.begin(), allAllowed.end(), [&](const std::string& id) {
                        return std::find(allowed.begin(), allowed.end(), id) != allowed.end();
                    }) && std::all_of(material.passages.begin(), material.passages.end(), [&](const Passage& p) {
                        return !material.inScope(p) || passageIds.count(p.id()) != 0;
                    }))
                    globalNegativeProposed = true;
                // A batch may establish a clause-level exclusion while still
                // lacking enough evidence for a case-level negative. Preserve
                // that proof for the global comparison without accepting it.
                {
                    const auto bound = bindCitations(answer.at("checks"));
                    for (const auto& candidate : candidates) {
                        const auto id = candidate.at("clauseId").get<std::string>();
                        const auto prefix = id + ":";
                        const auto saved = candidateStates.find(id);
                        std::set<std::string> positiveConditions;
                        if (saved != candidateStates.end())
                            for (const auto& item : saved->second.proofs.checks())
                                if (item.value("status", "") == "satisfied")
                                    positiveConditions.insert(item.at("conditionId").get<std::string>());
                        for (const auto& check : bound)
                            if (check.value("status", std::string{}) == "satisfied")
                                positiveConditions.insert(check.value("conditionId", std::string{}));
                        Json negatives = Json::array();
                        for (const auto& check : bound) {
                            const auto condition = check.value("conditionId", std::string{});
                            // Opposing verdicts for the same condition need
                            // review. Other required conditions may be excluded.
                            if (condition.rfind(prefix, 0) == 0 && !positiveConditions.count(condition) &&
                                check.value("relation", std::string{}) == "contradiction")
                                negatives.push_back(check);
                        }
                        if (!negatives.empty() && exclusionCitationsValid(negatives)) {
                            if (input.type == "injury") rememberExclusions(negatives);
                            if (confirmExclusions(material, Json::array({candidate}), negatives, &evidence))
                                markExcluded(id);
                        }
                    }
                }
                inputBatches.push_back({{"clauseIds", allowed}, {"modelClauseId", selected},
                                        {"status", answer.at("status")}, {"accepted", accepted},
                                        {"checks", answer.at("checks")}, {"excluded", excluded},
                                        {"initialProposal", initialProposal}, {"reviewProposal", reviewProposal},
                                        {"reviewValidation", reviewValidation},
                                        {"citationRepairs", citationRepairs},
                                        {"validation", {{"citationsInInput", citationsInInput},
                                                        {"gradingCitationsInInput", gradingCitationsInInput},
                                                        {"conditionRebindings", conditionRebindings},
                                                        {"targetedMeasurements", targetedMeasurements},
                                                        {"conditionValidation", conditionValidation},
                                                        {"accepted", accepted}, {"excluded", excluded}}}});
                inputBatches.back()["passageIds"] = Json::array();
                for (const auto& p : context["sourcePassages"])
                    inputBatches.back()["passageIds"].push_back(Json(p.at("passageId")));
                inputBatches.back()["factIds"] = Json::array();
                for (const auto& f : context["facts"])
                    inputBatches.back()["factIds"].push_back(Json(f.at("id")));
                inputBatches.back()["additionalValidation"] = Json::array();
                if (reviewBatch) {
                    inputBatches.back()["reviewOf"] = Json::array();
                    for (const auto& id : allowed)
                        if (reviewRequest(id))
                            inputBatches.back()["reviewOf"].push_back({{"clauseId", id}, {"inputBatchIndex", candidateStates.at(id).reviewOrigin}});
                }
                if (accepted || !answer.at("additionalSelections").empty()) {
                    Json independentConclusions = Json::array();
                    std::set<std::string> used;
                    size_t bestValidatedRank = accepted && decision.grade.is_string()
                        ? size_t(gradeRank(decision.grade.get<std::string>())) : gradeOrder.size();
                    auto proofKeys = [&](const Decision& d, const Evidence& source) {
                        std::set<std::string> keys;
                        std::map<std::string, const Fact*> facts;
                        for (const auto& fact : source.facts) facts.emplace(fact.id, &fact);
                        auto collectPath = [&](const Json& path) {
                            for (const auto& condition : path)
                                if (condition.value("met", Json(nullptr)) == true)
                                    for (const auto& fid : condition.at("factIds")) {
                                        const auto found = facts.find(fid.get<std::string>());
                                        if (found == facts.end()) continue;
                                        const auto& fact = *found->second;
                                        if (fact.field.rfind("age_at_", 0) == 0 || fact.field == "injury_date" ||
                                            fact.field == "assessment_date") continue;
                                        keys.insert("quote:" + Json::array({fact.source, fact.event, fact.evidence}).dump());
                                        if (!fact.injuryEntity.empty()) keys.insert("injury:" + fact.injuryEntity);
                                    }
                        };
                        for (const auto& ref : d.refs)
                        {
                            collectPath(ref.at("conditions"));
                            if (ref.contains("proofAlternatives"))
                                for (const auto& path : ref.at("proofAlternatives")) collectPath(path);
                        }
                        return keys;
                    };
                    if (accepted) used = proofKeys(decision, trialEvidence);
                    for (const auto& extra : answer.at("additionalSelections")) {
                        if (!extra.at("clauseId").is_string() || extra.at("separationBasis").get<std::string>().empty())
                            continue;
                        const auto id = extra.at("clauseId").get<std::string>();
                        if (id == selected || std::find(allowed.begin(), allowed.end(), id) == allowed.end())
                            continue;
                        auto extraCandidate = std::find_if(candidates.begin(), candidates.end(), [&](const Json& c) {
                            return c.at("clauseId") == id;
                        });
                        if (extraCandidate != candidates.end() && extraCandidate->value("reviewOnly", false)) {
                            if (groundedReviewOnly(id, extra.at("checks")))
                                markPotential(id, extraCandidate->at("grade").get<std::string>(), true);
                            continue;
                        }
                        auto extraEvidence = trialEvidence;
                        const auto checks = unresolvedChecks(id, extra.at("checks"));
                        const bool mayChangeGrade = bestValidatedRank == gradeOrder.size() || extraCandidate == candidates.end() ||
                            gradeRank(extraCandidate->at("grade").get<std::string>()) <
                                bestValidatedRank;
                        if (!citationsValid(checks)) {
                            inputBatches.back()["additionalValidation"].push_back({{"clauseId", id}, {"accepted", false},
                                                                                  {"reason", "citation_outside_input"}});
                            if (mayChangeGrade)
                                queueReview(id, extra.at("checks"), Json::array({{{"conditionId", id},
                                                                                {"reason", "citation_outside_input"}}}));
                            continue;
                        }
                        const auto restored = restoreChecks(id, checks);
                        auto independent = confirmModelClause(standard, material, extraEvidence, id, restored, true);
                        rememberChecks(id, independent);
                        inputBatches.back()["additionalValidation"].push_back({{"clauseId", id},
                            {"accepted", independent.status == "preliminary"}, {"validation", independent.diagnostics}});
                        if (independent.status != "preliminary") {
                            const auto validation = independent.diagnostics.value("conditionValidation", Json::array());
                            rememberPotential(id, validation, checks);
                            const bool measurementPending = std::any_of(validation.begin(), validation.end(), [](const Json& item) {
                                const auto reason = item.value("reason", std::string{});
                                return reason == "measurement_not_verified" || reason == "measurement_threshold_unconfirmed";
                            });
                            // An ungrounded alternative cannot change an already
                            // confirmed grade. Keep its trace without repeating
                            // the same review for a lower or equal grade.
                            if (mayChangeGrade || hasPotential(id) || measurementPending)
                                queueReview(id, extra.at("checks"), validation);
                            continue;
                        }
                        clearPotential(id);
                        if (independent.grade.is_string())
                            bestValidatedRank = std::min(bestValidatedRank, size_t(gradeRank(independent.grade.get<std::string>())));
                        if (!accepted) {
                            // The model proposed this as an alternative while
                            // its primary choice failed validation. Ask it to
                            // select the final applicable clause explicitly.
                            additionalNeedsComparison = true;
                            storeProposal(std::move(independent), std::move(extraEvidence), Json::array());
                            continue;
                        }
                        const auto keys = proofKeys(independent, extraEvidence);
                        const auto hasInjury = [](const auto& set) {
                            return std::any_of(set.begin(), set.end(), [](const auto& key) { return key.rfind("injury:", 0) == 0; });
                        };
                        const bool overlaps = !hasInjury(used) || !hasInjury(keys) ||
                            std::any_of(keys.begin(), keys.end(), [&](const auto& key) {
                            return used.count(key) != 0;
                        });
                        if (overlaps) {
                            // Competing clauses for the same injury belong in the
                            // global comparison, including specific lower-grade clauses.
                            storeProposal(std::move(independent), std::move(extraEvidence), Json::array());
                            continue;
                        }
                        used.insert(keys.begin(), keys.end());
                        // Independent injuries still compete for the final
                        // grade. Keep both validated decisions in the global
                        // comparison, with the reciprocal conclusion available.
                        Json reciprocal = Json::array({{{"clauseId", selected}, {"grade", decision.grade},
                            {"references", decision.refs}, {"separationBasis", extra.at("separationBasis")},
                            {"requiresReview", true}}});
                        storeProposal(independent, extraEvidence, std::move(reciprocal));
                        trialEvidence = std::move(extraEvidence);
                        independentConclusions.push_back({{"clauseId", id}, {"grade", independent.grade},
                                                          {"references", independent.refs},
                                                          {"separationBasis", extra.at("separationBasis")},
                                                          {"requiresReview", true}});
                    }
                    if (accepted && (!primaryAlreadyStored || !independentConclusions.empty()))
                        storeProposal(decision, std::move(trialEvidence), std::move(independentConclusions));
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
                if (unresolved)
                    queueReview(id, answer.at("checks"), conditionValidation);
            }
            if (evidenceDriven && !inputBatches.empty()) {
                // Distinguish a condition omitted from the actual packet from
                // one delivered to the model but left unanswered.
                std::set<std::string> delivered;
                std::function<void(const OrderedJson&)> collectIds = [&](const OrderedJson& node) {
                    if (node.contains("conditionId") && node.at("conditionId").is_string())
                        delivered.insert(node.at("conditionId").get<std::string>());
                    if (node.contains("children"))
                        for (const auto& child : node.at("children")) collectIds(child);
                };
                for (const auto& clause : context.at("clauses"))
                    if (clause.contains("logic")) collectIds(clause.at("logic"));
                std::map<std::string, std::string> answers;
                auto collectAnswers = [&](const Json& checks) {
                    for (const auto& check : checks)
                        if (check.is_object() && check.contains("conditionId") && check.at("conditionId").is_string())
                            answers[check.at("conditionId").get<std::string>()] = check.value("status", std::string{});
                };
                collectAnswers(answer.at("checks"));
                for (const auto& extra : answer.value("additionalSelections", Json::array()))
                    if (extra.contains("checks")) collectAnswers(extra.at("checks"));
                std::function<void(Json&)> annotate = [&](Json& value) {
                    if (value.is_object()) {
                        if (value.contains("executionState") && value.contains("conditionId")) {
                            const auto id = value.at("conditionId").get<std::string>();
                            const auto state = value.at("executionState").get<std::string>();
                            if (state == "not_answered_or_delivered" || state == "semantic_unverified") {
                                const auto found = answers.find(id);
                                value["executionState"] = !delivered.count(id) ? "not_delivered" :
                                    found == answers.end() ? "model_not_answered" :
                                    found->second == "unknown" ? "model_unknown" : "semantic_unverified";
                            }
                        }
                        for (auto& child : value) annotate(child);
                    } else if (value.is_array()) {
                        for (auto& child : value) annotate(child);
                    }
                };
                annotate(inputBatches.back());
                inputBatches.back()["deliveredConditionIds"] = delivered;
            }
            ++batchIndex;
            if (evidenceDriven && batchIndex == batches.size()) {
                // Collect outstanding proposals from every necessary retrieval
                // batch before reviewing them together.
                expandRelevant(batchIndex);
                // A model may choose one clause without answering another
                // medically supported, higher-grade candidate. Queue that
                // unresolved proof once instead of treating silence as exclusion.
                if (batchIndex == batches.size()) {
                    size_t best = gradeOrder.size();
                    for (const auto& proposal : proposals)
                        if (proposal.decision.grade.is_string())
                            best = std::min(best, size_t(gradeRank(proposal.decision.grade.get<std::string>())));
                    for (size_t origin = 0; origin < batches.size(); ++origin) {
                        if (batches[origin].review) continue;
                        for (const auto& candidate : batches[origin].candidates) {
                            const auto id = candidate.at("clauseId").get<std::string>();
                            const auto state = candidateStates.find(id);
                            // A lower or equal grade can be the more specific
                            // standard for the same injury. Compare applicability
                            // before discarding it by nominal rank.
                            const bool related = std::any_of(proposals.begin(), proposals.end(), [&](const ValidatedProposal& p) {
                                return sharesProvenInjury(candidate, p);
                            });
                            if (candidate.value("reviewOnly", false) ||
                                (size_t(gradeRank(candidate.at("grade").get<std::string>())) >= best && !related) ||
                                isExcluded(id) || (state != candidateStates.end() &&
                                (state->second.pending || !state->second.reviewRequest.is_null())) ||
                                std::any_of(proposals.begin(), proposals.end(), [&](const ValidatedProposal& p) {
                                    return p.decision.refs.front().at("id") == id;
                                })) continue;
                            Json validation = Json::array();
                            std::function<void(const Json&)> collect = [&](const Json& node) {
                                if (node.contains("children")) {
                                    for (const auto& child : node.at("children")) collect(child);
                                } else if (node.contains("conditionId"))
                                    validation.push_back({{"conditionId", node.at("conditionId")},
                                        {"reason", node.value("state", "") == "satisfied" ? "objective_satisfied" : "semantic_unresolved"}});
                            };
                            collect(candidate.at("logic"));
                            if (!medicalPendingSupport(candidate, validation, Json::array(), material, evidence)) continue;
                            const auto sent = std::find_if(inputBatches.begin(), inputBatches.end(), [&](const Json& batch) {
                                const auto& ids = batch.at("clauseIds");
                                return std::find(ids.begin(), ids.end(), Json(id)) != ids.end();
                            });
                            if (sent == inputBatches.end()) continue;
                            markPotential(id, candidate.at("grade").get<std::string>(), false);
                            auto& queued = candidateStates[id];
                            queued.reviewRequest = {{"clauseId", id}, {"validation", validation}, {"priorChecks", Json::array()}};
                            queued.reviewQueued = true;
                            queued.reviewOrigin = size_t(sent - inputBatches.begin());
                        }
                    }
                }
                const bool hasQueuedReview = std::any_of(candidateStates.begin(), candidateStates.end(),
                    [](const auto& entry) { return entry.second.reviewQueued; });
                if (batchIndex == batches.size() && hasQueuedReview) {
                    Json reviewCandidates = Json::array();
                    for (auto& [id, state] : candidateStates) {
                        if (!state.reviewQueued) continue;
                        bool found = false;
                        for (const auto& batch : batches) {
                            const auto candidate = std::find_if(batch.candidates.begin(), batch.candidates.end(),
                                [&](const Json& c) { return c.at("clauseId") == id; });
                            if (candidate == batch.candidates.end()) continue;
                            auto item = *candidate;
                            if (candidateStates.at(id).bindingPending) item["bindingPending"] = true;
                            reviewCandidates.push_back(std::move(item));
                            found = true;
                            break;
                        }
                        if (!found) throw std::logic_error("missing review candidate");
                        state.reviewQueued = false;
                    }
                    // A later proposal may already have verified a clause
                    // queued earlier in this batch. Its old review request
                    // must not cause another model call or overwrite it.
                    std::set<std::string> verifiedIds;
                    for (const auto& proposal : proposals)
                        verifiedIds.insert(proposal.decision.refs.front().at("id").get<std::string>());
                    Json unverified = Json::array();
                    for (const auto& candidate : reviewCandidates) {
                        const auto id = candidate.at("clauseId").get<std::string>();
                        // An omitted citation is not proof of absent evidence.
                        // The review may locate a decisive finding in the source.
                        if (!verifiedIds.count(id))
                            unverified.push_back(candidate);
                    }
                    reviewCandidates = std::move(unverified);
                    // Keep lower-grade clauses when they may be a more
                    // specific match for the same injury or category.
                    if (!proposals.empty()) {
                        size_t bestRank = gradeOrder.size();
                        for (const auto& p : proposals)
                            if (p.decision.grade.is_string())
                                bestRank = std::min(bestRank, size_t(gradeRank(p.decision.grade.get<std::string>())));
                        Json relevant = Json::array();
                        for (const auto& candidate : reviewCandidates)
                            if (reviewCanAffect(candidate, bestRank))
                                relevant.push_back(candidate);
                        reviewCandidates = std::move(relevant);
                    }
                    if (!proposals.empty() && !reviewCandidates.empty()) {
                        size_t bestRank = gradeOrder.size();
                        for (const auto& proposal : proposals)
                            if (proposal.decision.grade.is_string())
                                bestRank = std::min(bestRank, size_t(gradeRank(proposal.decision.grade.get<std::string>())));
                        // The global comparison budgets its actual compact
                        // packet and splits unresolved candidates if needed.
                        Json remaining = Json::array();
                        for (const auto& candidate : reviewCandidates) {
                            const auto id = candidate.at("clauseId").get<std::string>();
                            const auto potential = candidateStates.find(id);
                            if (hasPotential(id) && size_t(gradeRank(potential->second.grade)) < bestRank)
                                appendUnique(deferredGlobalReviews, id);
                            else
                                remaining.push_back(candidate);
                        }
                        reviewCandidates = std::move(remaining);
                    }
                    partition(groupCandidates(reviewCandidates), true);
                }
            }
        }
        if (evidenceDriven) {
            Json comparison = nullptr;
            Json comparisonRounds = Json::array();
            Json revokedProposals = Json::array();
            Json targetedReviewResults = Json::array();
            size_t chosen = 0;
            bool comparisonValid = false;
            std::set<std::string> targetedComparisons;
            bool rebuildComparison;
            do {
            rebuildComparison = false;
            // Only a verified conflict on the same source witness can
            // invalidate a saved proof. Missing later answers do not.
            for (auto it = proposals.begin(); it != proposals.end();) {
                auto& ref = it->decision.refs.front();
                if (!allProofPathsDisputed(evidence, *it->evidence, ref)) { ++it; continue; }
                const auto id = ref.at("id").get<std::string>();
                revokedProposals.push_back({{"clauseId", id}, {"reason", "disputed_source_witness"}});
                markPotential(id, it->decision.grade.get<std::string>(), false);
                it = proposals.erase(it);
            }
            comparison = nullptr;
            if (proposals.empty() && !revokedProposals.empty()) {
                bestDecision = baseDecision;
                bestDecision.status = "needs_review";
                bestDecision.grade = nullptr;
                bestDecision.refs = Json::array();
                comparison = {{"validationReason", "disputed_source_witness"}};
                break;
            }
            // One clause can have distinct proofs for different injuries.
            // Preserve them until comparison instead of dropping later batches.
            std::set<std::string> uniqueProposals;
            for (const auto& p : proposals)
                uniqueProposals.insert(p.decision.refs.front().at("id").get<std::string>());
            // Objective alternatives were already verified and synchronized
            // when their candidates entered the workflow.
            size_t bestProposalRank = gradeOrder.size();
            for (const auto& proposal : proposals)
                if (proposal.decision.grade.is_string())
                    bestProposalRank = std::min(bestProposalRank, size_t(gradeRank(proposal.decision.grade.get<std::string>())));
            bool pendingMayChangeGrade = false;
            for (const auto& batch : batches)
                for (const auto& candidate : batch.candidates)
                    if (hasPotential(candidate.at("clauseId").get<std::string>()) && reviewCanAffect(candidate, bestProposalRank))
                        pendingMayChangeGrade = true;
            // Alternative proofs of the same clause already establish the
            // same grade. Compare clauses or unresolved applicability instead.
            const bool requiresExplicitComparison = !objectiveIds.empty() || additionalNeedsComparison || pendingMayChangeGrade;
            for (const auto& id : objectiveIds) {
                appendUnique(programConfirmedIds, id);
            }
            // A complete packet, or fully covered packets with every other
            // candidate explicitly excluded, already have a model choice.
            bool batchCompared = false;
            if (!batchSelectedClause.empty() && proposals.size() == 1 && uniqueProposals.size() == 1 &&
                std::all_of(batches.begin(), batches.end(), [](const ModelBatch& batch) { return batch.passages.empty(); }) &&
                !pendingMayChangeGrade &&
                !additionalNeedsComparison && !inputBatches.empty()) {
                std::set<std::string> sent;
                for (const auto& batch : inputBatches)
                    for (const auto& id : batch.at("clauseIds")) sent.insert(id.get<std::string>());
                const bool complete = std::all_of(allAllowed.begin(), allAllowed.end(), [&](const std::string& id) {
                    return sent.count(id) && (batches.size() == 1 || id == batchSelectedClause || isExcluded(id));
                });
                Strings validatedGrades;
                for (const auto& p : proposals) appendUnique(validatedGrades, p.decision.grade.get<std::string>());
                auto selected = std::find_if(proposals.begin(), proposals.end(), [&](const ValidatedProposal& p) {
                    return p.decision.refs.front().at("id") == batchSelectedClause;
                });
                if (complete && selected != proposals.end() && gradeSelectionConsistent(gradeOrder,
                        selected->decision.grade.get<std::string>(), validatedGrades)) {
                    chosen = size_t(selected - proposals.begin());
                    batchCompared = true;
                    comparison = {{"clauseId", batchSelectedClause}, {"source", "complete_batch_selection"}};
                }
            }
            comparisonValid = batchCompared || (uniqueProposals.size() == 1 && !requiresExplicitComparison);
            if (!batchCompared && (uniqueProposals.size() > 1 || requiresExplicitComparison)) {
                OrderedJson choices = OrderedJson::array();
                OrderedJson comparisonEvidence = OrderedJson::array();
                OrderedJson proofPassages = OrderedJson::array();
                std::set<std::string> includedPassages;
                std::map<std::string, std::string> evidenceIds;
                std::map<std::string, size_t> choicePositions;
                std::map<std::string, std::set<std::string>> proofSignatures;
                Strings ids, grades;
                for (const auto& proposal : proposals) {
                    const auto& ref = proposal.decision.refs.front();
                    const auto clauseId = ref.at("id").get<std::string>();
                    std::map<std::string, const Fact*> factsById;
                    for (const auto& fact : proposal.evidence->facts)
                        factsById.emplace(fact.id, &fact);
                    appendUnique(ids, clauseId);
                    appendUnique(grades, proposal.decision.grade.get<std::string>());
                    Json paths = Json::array({ref.at("conditions")});
                    if (ref.contains("proofAlternatives"))
                        for (const auto& path : ref.at("proofAlternatives")) paths.push_back(path);
                    // Overlapping combinations of one distinct-count condition
                    // share a scope. Send their witnesses once, retaining the
                    // minimum in the requirement and separate disjoint scopes.
                    if (paths.size() > 1 && ref.at("conditions").size() == 1 &&
                        ref.at("conditions").front().contains("verifiedRequirement") &&
                        ref.at("conditions").front().at("verifiedRequirement").contains("distinctMinimum")) {
                        std::vector<Json> groups;
                        for (auto path : paths) {
                            if (path.size() != 1) { groups.push_back(std::move(path)); continue; }
                            auto& witnesses = path.front()["factIds"];
                            for (auto it = groups.begin(); it != groups.end();) {
                                if (it->size() != 1 || std::none_of(it->front().at("factIds").begin(), it->front().at("factIds").end(),
                                    [&](const Json& id) { return std::find(witnesses.begin(), witnesses.end(), id) != witnesses.end(); })) {
                                    ++it;
                                    continue;
                                }
                                for (const auto& id : it->front().at("factIds"))
                                    if (std::find(witnesses.begin(), witnesses.end(), id) == witnesses.end()) witnesses.push_back(id);
                                it = groups.erase(it);
                            }
                            groups.push_back(std::move(path));
                        }
                        paths = Json(groups);
                    }
                    for (const auto& path : paths) {
                    OrderedJson conditions = OrderedJson::array();
                    for (const auto& condition : path) {
                        Strings quotes;
                        OrderedJson measurements = OrderedJson::array();
                        const auto requirement = condition.value("verifiedRequirement", Json::object());
                        for (const auto& fid : condition.at("factIds")) {
                            const auto foundFact = factsById.find(fid.get<std::string>());
                            if (foundFact != factsById.end()) {
                                const auto& fact = *foundFact->second;
                                // Identical measurement wording can describe different joints.
                                // Keep the scoped observation distinct in the comparison packet.
                                const auto key = comparisonFactKey(fact).dump();
                                auto [entry, inserted] = evidenceIds.emplace(key, "Q" + std::to_string(evidenceIds.size() + 1));
                                if (inserted) {
                                    OrderedJson item = {{"id", entry->second}, {"quote", fact.evidence},
                                        {"sourceId", fact.source}, {"eventId", fact.event}, {"injuryId", fact.injuryEntity}};
                                    OrderedJson locations = OrderedJson::array();
                                    for (const auto& passage : material.passages) {
                                        if (fact.evidence.empty() || !material.inScope(passage) || passage.source != fact.source ||
                                            (!fact.event.empty() && !passage.event.empty() && fact.event != passage.event) ||
                                            passage.text == fact.evidence || !contains(passage.text, fact.evidence)) continue;
                                        locations.push_back(passage.id());
                                        if (includedPassages.insert(passage.id()).second)
                                            proofPassages.push_back({{"passageId", passage.id()}, {"sourceId", passage.source},
                                                {"eventId", passage.event}, {"text", passage.text}});
                                    }
                                    if (fact.field == "joint_function_loss_percent" && fact.attributes.contains("anatomy")) {
                                        item["anatomy"] = fact.attributes.at("anatomy");
                                        for (const auto& ref : fact.refs) {
                                            const auto pid = ref.value("passageId", std::string{});
                                            const auto quote = ref.value("evidence", std::string{});
                                            if (quote.empty() || quote == fact.evidence) continue;
                                            for (const auto& passage : material.passages)
                                                if (passage.id() == pid && material.inScope(passage) && contains(passage.text, quote)) {
                                                    item["scopeReferences"].push_back({{"passageId", pid}, {"quote", quote}});
                                                    if (includedPassages.insert(pid).second)
                                                        proofPassages.push_back({{"passageId", pid}, {"sourceId", passage.source},
                                                            {"eventId", passage.event}, {"text", passage.text}});
                                                }
                                        }
                                    }
                                    if (!locations.empty()) item["passageIds"] = std::move(locations);
                                    comparisonEvidence.push_back(std::move(item));
                                }
                                appendUnique(quotes, entry->second);
                                if (fact.number) {
                                    OrderedJson measurement = {{"evidenceId", entry->second}, {"field", fact.field},
                                        {"value", *fact.number}, {"unit", fact.unit}};
                                    if (!requirement.empty() && fact.field == "fractured_rib_count" &&
                                        requirement.value("field", "") == "fracture_site_count" &&
                                        requirement.value("operator", "") == "gte")
                                        measurement["verifiedMinimum"] = {{"field", "fracture_site_count"},
                                            {"value", *fact.number}, {"unit", "处"}};
                                    measurements.push_back(std::move(measurement));
                                }
                            }
                        }
                        OrderedJson verified = {{"condition", condition.at("condition")}, {"state", "satisfied"},
                                                {"evidenceIds", quotes}};
                        if (!requirement.empty()) verified["requirement"] = OrderedJson(requirement);
                        if (!measurements.empty()) verified["measurements"] = std::move(measurements);
                        conditions.push_back(std::move(verified));
                    }
                    auto [position, inserted] = choicePositions.emplace(clauseId, choices.size());
                    if (inserted)
                        choices.push_back({{"clauseId", ref.at("id")}, {"grade", proposal.decision.grade},
                                           {"text", ref.at("text")}, {"proofAlternatives", OrderedJson::array()}});
                    if (proofSignatures[clauseId].insert(conditions.dump()).second)
                        choices[position->second]["proofAlternatives"].push_back(conditions);
                    }
                }
                OrderedJson comparisonContext = {{"assessmentType", input.type}, {"choices", choices},
                                                 {"evidence", comparisonEvidence}};
                if (!proofPassages.empty()) comparisonContext["sourcePassages"] = proofPassages;
                Json pending = Json::array();
                for (const auto& batch : batches)
                    for (const auto& candidate : batch.candidates) {
                        const auto id = candidate.at("clauseId").get<std::string>();
                        if (hasPotential(id) && reviewCanAffect(candidate, bestProposalRank) &&
                            std::find(ids.begin(), ids.end(), id) == ids.end() &&
                            std::none_of(pending.begin(), pending.end(), [&](const Json& p) { return p.at("clauseId") == id; }))
                            pending.push_back(candidate);
                    }
                auto scopedLocations = [&](const Json& candidates, std::set<std::string> locations) {
                    std::set<std::string> candidateIds;
                    std::function<void(const Json&)> collect = [&](const Json& node) {
                        if (node.contains("children"))
                            for (const auto& child : node.at("children")) collect(child);
                        if (node.contains("factIds"))
                            for (const auto& fid : node.at("factIds"))
                                for (const auto& pid : factPassages[fid.get<std::string>()]) locations.insert(pid);
                    };
                    for (const auto& candidate : candidates) {
                        const auto id = candidate.at("clauseId").get<std::string>();
                        candidateIds.insert(id);
                        collect(candidate.at("logic"));
                        if (reviewRequest(id)) {
                            const auto request = reviewPacket(id);
                            for (const auto* field : {"priorChecks", "verifiedProofs"})
                                if (request.contains(field))
                                    for (const auto& check : request.at(field))
                                        locations.insert(check.value("passageId", std::string{}));
                        }
                    }
                    for (size_t i = 0; i < passageHits.size(); ++i) {
                        const bool hit = std::any_of(passageHits[i].begin(), passageHits[i].end(), [&](const std::pair<size_t, int>& entry) {
                            return candidateIds.count(standard.document.at("clauses")[entry.first].at("id").get<std::string>()) != 0;
                        });
                        if (!hit || !material.inScope(material.passages[i])) continue;
                        locations.insert(material.passages[i].id());
                        if (i && material.passages[i-1].source == material.passages[i].source)
                            locations.insert(material.passages[i-1].id());
                        if (i+1 < material.passages.size() && material.passages[i+1].source == material.passages[i].source)
                            locations.insert(material.passages[i+1].id());
                    }
                    return locations;
                };
                bool comparePending = !pending.empty();
                std::optional<bool> comparisonFit;
                if (comparePending) {
                    comparisonContext["clauses"] = OrderedJson(compactClauses(pending));
                    comparisonContext["reviewRequests"] = OrderedJson::array();
                    for (const auto& candidate : pending) {
                        const auto id = candidate.at("clauseId").get<std::string>();
                        if (reviewRequest(id)) comparisonContext["reviewRequests"].push_back(OrderedJson(reviewPacket(id)));
                    }
                    comparisonContext["sourcePassages"] = OrderedJson::array();
                    for (const auto& p : material.passages)
                        if (material.inScope(p))
                            comparisonContext["sourcePassages"].push_back({{"passageId", p.id()},
                                {"sourceId", p.source}, {"eventId", p.event}, {"text", p.text}});
                    comparisonFit = withinBudget(comparisonContext.dump(), 11500);
                    if (!*comparisonFit) {
                        const auto relevantPassages = scopedLocations(pending, includedPassages);
                        OrderedJson scopedPassages = OrderedJson::array();
                        for (const auto& p : material.passages)
                            if (material.inScope(p) && relevantPassages.count(p.id()))
                                scopedPassages.push_back({{"passageId", p.id()}, {"sourceId", p.source},
                                    {"eventId", p.event}, {"text", p.text}});
                        comparisonContext["sourcePassages"] = std::move(scopedPassages);
                        comparisonContext["sourcePassagesScoped"] = true;
                        comparisonFit = tokenCount(comparisonContext.dump()) <= 11500;
                    }
                    if (!*comparisonFit) {
                        // Resolve important candidates separately when the joint
                        // packet cannot fit. Rebuild the global choices after
                        // any new proof, so it participates in the final choice.
                        for (const auto& candidate : pending) {
                            const auto id = candidate.at("clauseId").get<std::string>();
                            if (!targetedComparisons.insert(id).second) continue;
                            const auto locations = scopedLocations(Json::array({candidate}), {});
                            OrderedJson passages = OrderedJson::array();
                            std::set<std::tuple<std::string, std::string, std::string, std::string, std::string, bool, bool>> seenPassages;
                            for (size_t i = 0; i < material.passages.size(); ++i) {
                                const auto& p = material.passages[i];
                                if (material.inScope(p) && locations.count(p.id())) {
                                    // Repeated unlinked text with identical local
                                    // context needs one model citation. Keep all
                                    // original passages in the evidence store.
                                    if (!passageFacts.count(p.id())) {
                                        const auto before = i && material.passages[i - 1].source == p.source
                                            ? material.passages[i - 1].text : std::string{};
                                        const auto after = i + 1 < material.passages.size() && material.passages[i + 1].source == p.source
                                            ? material.passages[i + 1].text : std::string{};
                                        if (!seenPassages.emplace(p.source, p.event, p.text, before, after,
                                                                  p.current, p.priorHistoryStart >= 0).second) continue;
                                    }
                                    passages.push_back({{"passageId", p.id()}, {"sourceId", p.source},
                                                        {"eventId", p.event}, {"text", p.text}});
                                }
                            }
                            Json checks = Json::array();
                            bool proposedGrade = false;
                            // A single candidate can still exceed the budget.
                            // Review disjoint source ranges and validate their
                            // combined checks before changing candidate state.
                            std::function<void(const OrderedJson&)> reviewPassages = [&](const OrderedJson& parts) {
                                if (parts.empty()) return;
                                OrderedJson packet = {{"assessmentType", input.type}, {"clauses", compactClauses(Json::array({candidate}))},
                                    {"sourcePassages", parts}, {"sourcePassagesScoped", true}, {"facts", OrderedJson::array()},
                                    {"reviewRequests", OrderedJson::array()}};
                                if (reviewRequest(id)) packet["reviewRequests"].push_back(OrderedJson(reviewPacket(id)));
                                if (!withinBudget(packet.dump(), 11500)) {
                                    if (parts.size() < 2) return;
                                    OrderedJson left = OrderedJson::array(), right = OrderedJson::array();
                                    for (size_t i = 0; i < parts.size(); ++i)
                                        (i < parts.size() / 2 ? left : right).push_back(parts[i]);
                                    reviewPassages(left);
                                    reviewPassages(right);
                                    return;
                                }
                                std::set<std::string> visible;
                                for (const auto& p : parts) visible.insert(p.at("passageId").get<std::string>());
                                const auto result = model.complete(Stage::Review, assessmentInstruction(true, true) +
                                    std::string("本批仅提供部分原文，缺少记录不能作为否定依据。"), packet.dump(),
                                    Strings{id}, Strings{candidate.at("grade").get<std::string>()}, true);
                                targetedReviewResults.push_back({{"clauseId", id}, {"passageIds", visible}, {"result", result}});
                                proposedGrade |= result.value("status", std::string{}) == "grade" &&
                                                 result.value("clauseId", Json(nullptr)) == id;
                                for (const auto& check : result.at("checks"))
                                    if (check.value("conditionId", std::string{}).rfind(id + ":", 0) == 0 &&
                                        check.at("factIds").empty() &&
                                        (check.value("status", std::string{}) == "unknown" ||
                                         visible.count(check.value("passageId", std::string{}))) &&
                                        std::find(checks.begin(), checks.end(), check) == checks.end())
                                        checks.push_back(check);
                            };
                            if (passages.empty()) continue;
                            reviewPassages(passages);
                            if (!proposedGrade && confirmExclusions(material, Json::array({candidate}), checks, &evidence)) {
                                rememberExclusions(checks);
                                markExcluded(id);
                                rebuildComparison = true;
                            } else {
                                // A review may return usable condition evidence
                                // without selecting a grade. Validate it now;
                                // the global comparison still decides applicability.
                                auto trial = evidence;
                                auto restored = restoreChecks(id, selectUnresolvedChecks(Json::array({candidate}), id, checks, material, trial));
                                auto verified = confirmModelClause(standard, material, trial, id, restored, true);
                                rememberChecks(id, verified);
                                if (verified.status == "preliminary") {
                                    storeProposal(std::move(verified), std::move(trial), Json::array());
                                    appendUnique(programConfirmedIds, id);
                                    clearPotential(id);
                                    rebuildComparison = true;
                                }
                            }
                        }
                        if (rebuildComparison) continue;
                        comparisonContext.erase("clauses");
                        comparisonContext.erase("reviewRequests");
                        if (proofPassages.empty()) comparisonContext.erase("sourcePassages");
                        else comparisonContext["sourcePassages"] = proofPassages;
                        comparePending = false;
                        comparisonFit.reset();
                    }
                }
                // Context is helpful but the exact verified quotes remain
                // sufficient for comparison if surrounding passages do not fit.
                bool comparisonFits = comparisonFit ? *comparisonFit : withinBudget(comparisonContext.dump(), 11500);
                if (!comparePending && !comparisonFits) {
                    comparisonContext.erase("sourcePassages");
                    for (auto& item : comparisonContext["evidence"]) item.erase("passageIds");
                    comparisonFits = withinBudget(comparisonContext.dump(), 11500);
                }
                if (comparisonFits) {
                    for (const auto& id : ids)
                        appendUnique(globalModelIds, id);
                    if (comparePending) {
                        Strings allowed = ids;
                        for (const auto& candidate : pending) {
                            const auto id = candidate.at("clauseId").get<std::string>();
                            appendUnique(allowed, id);
                            appendUnique(globalModelIds, id);
                        }
                        comparison = model.complete(Stage::Reference,
                            "比较已核验的choices与仍待核的clauses。待核条例仅在全部必要条件有原文支持时才可选。"
                            "若选择待核条例，checks填写其未解决条件的逐字原文、passageId、relation和rationale。"
                            "已核验条件直接复用。确定主参考条例时status填grade且clauseId填该条例编号。"
                            "reviewRequests中的verifiedProofs无需重复引用，程序将重新核验。"
                            "choices中state为satisfied的条件及measurements数值已核验，结合原文归属比较适用关系。"
                            "distinctMinimum表示组内至少需要该数量的不同关节，limbGroups限定同一肢体。"
                            "requirement为已核验条件的阈值，verifiedMinimum为证据可确认的数量下界。"
                            "sourcePassages提供已引用证据的原文语境。"
                            "sourcePassagesScoped为true时仅提供相关引文语境，缺少证据不能作为反证。"
                            "checks可同时填写其他待核条例已找到的条件证据或明确反证，缺材料填unknown。同一条件的同一引文只输出一次。"
                            "无法确定较重候选适用关系时status填review且clauseId为null。"
                            "同一损伤选择实际适用的最高等级，独立损伤分别核对。已核验条例无需重复引文。",
                            comparisonContext.dump(), allowed, grades, true);
                        const auto selectedClause = comparison.value("clauseId", Json(nullptr));
                        std::set<std::string> sentPassages;
                        for (const auto& passage : comparisonContext.at("sourcePassages"))
                            sentPassages.insert(passage.at("passageId").get<std::string>());
                        auto locatedChecks = [&](const std::string& id) {
                            Json located = Json::array();
                            for (auto check : comparison.at("checks"))
                                if (check.value("conditionId", std::string{}).rfind(id + ":", 0) == 0 &&
                                    (check.value("status", std::string{}) == "unknown" ||
                                     sentPassages.count(check.value("passageId", std::string{})))) {
                                    check["factIds"] = Json::array();
                                    located.push_back(std::move(check));
                                }
                            return located;
                        };
                        for (const auto& alternative : pending) {
                            const auto otherId = alternative.at("clauseId").get<std::string>();
                            if (comparison.value("status", std::string{}) == "grade" && selectedClause == otherId) continue;
                            const auto checks = locatedChecks(otherId);
                            if (checks.empty()) continue;
                            rememberExclusions(checks);
                            Json validation = Json::array();
                            const bool excluded = confirmExclusions(material, Json::array({alternative}), checks,
                                                                    &evidence, false, &validation);
                            comparison["pendingExclusions"].push_back({{"clauseId", otherId}, {"excluded", excluded},
                                                                      {"validation", validation}});
                            if (excluded) {
                                rememberExclusions(checks);
                                markExcluded(otherId);
                            }
                            else {
                                // A comparison can also supply a complete proof for a
                                // nonselected candidate. Retain it for the next global
                                // choice instead of leaving it as an unresolved blocker.
                                auto trial = evidence;
                                auto restored = restoreChecks(otherId, selectUnresolvedChecks(
                                    Json::array({alternative}), otherId, checks, material, trial));
                                auto verified = confirmModelClause(standard, material, trial, otherId, restored, true);
                                rememberChecks(otherId, verified);
                                if (verified.status == "preliminary") {
                                    storeProposal(std::move(verified), std::move(trial), Json::array());
                                    appendUnique(programConfirmedIds, otherId);
                                    clearPotential(otherId);
                                    rebuildComparison = true;
                                }
                            }
                        }
                        if (comparison.value("status", std::string{}) == "grade" && selectedClause.is_string()) {
                            const auto id = selectedClause.get<std::string>();
                            auto candidate = std::find_if(pending.begin(), pending.end(),
                                [&](const Json& c) { return c.at("clauseId") == id; });
                            if (candidate != pending.end()) {
                                auto trial = evidence;
                                auto checks = selectUnresolvedChecks(pending, id,
                                    locatedChecks(id), material, trial);
                                const auto restored = restoreChecks(id, checks);
                                auto verified = confirmModelClause(standard, material, trial, id, restored, true);
                                rememberChecks(id, verified);
                                comparison["pendingValidation"] = verified.diagnostics;
                                if (verified.status == "preliminary") {
                                    appendUnique(programConfirmedIds, id);
                                    storeProposal(std::move(verified), std::move(trial), Json::array());
                                    clearPotential(id);
                                }
                            }
                        }
                        if (rebuildComparison) {
                            comparisonRounds.push_back(comparison);
                            continue;
                        }
                    } else comparison = model.complete(Stage::Reference,
                        "比较已核验的候选条例和条件证据，区分同一损伤、独立损伤及更具体的适用条件。"
                        "proofAlternatives为分别成立的证据方案，每个方案的evidenceIds引用原文及损伤归属，禁止跨方案拼接。"
                        "sourcePassages提供引文周边的事件及限定语境。"
                        "state为satisfied的条件及measurements数值已核验，结合损伤归属比较条例。"
                        "distinctMinimum表示组内至少需要该数量的不同关节，limbGroups限定同一肢体。"
                        "requirement为已核验条件的阈值，verifiedMinimum为证据可确认的数量下界。"
                        "结合标准适用范围和证据选择主参考条例。同一损伤选择实际适用的最高等级。"
                        "证据不足以选择时clauseId填null。仅从给出的条例中选择，简述理由。", comparisonContext.dump(), ids, grades);
                } else if (!comparePending && choices.size() > 1) {
                    // Compare complete, verified proofs in bounded packets when
                    // the joint packet cannot fit. Every choice enters the
                    // comparison; an unresolved pair leaves the result open.
                    Json rounds = Json::array();
                    std::string winner = choices.front().at("clauseId").get<std::string>();
                    for (size_t i = 1; i < choices.size() && !winner.empty(); ++i) {
                        const auto challenger = choices.at(i).at("clauseId").get<std::string>();
                        auto findChoice = [&](const std::string& id) -> const OrderedJson& {
                            for (const auto& choice : choices)
                                if (choice.at("clauseId") == id) return choice;
                            throw std::logic_error("missing comparison choice");
                        };
                        OrderedJson pairChoices = OrderedJson::array({findChoice(winner), findChoice(challenger)});
                        std::set<std::string> needed;
                        for (const auto& choice : pairChoices)
                            for (const auto& path : choice.at("proofAlternatives"))
                                for (const auto& condition : path)
                                    for (const auto& id : condition.at("evidenceIds"))
                                        needed.insert(id.get<std::string>());
                        OrderedJson pairEvidence = OrderedJson::array();
                        std::set<std::string> locations;
                        for (const auto& item : comparisonEvidence)
                            if (needed.count(item.at("id").get<std::string>())) {
                                if (item.contains("passageIds"))
                                    for (const auto& id : item.at("passageIds")) locations.insert(id.get<std::string>());
                                if (item.contains("scopeReferences"))
                                    for (const auto& ref : item.at("scopeReferences"))
                                        locations.insert(ref.at("passageId").get<std::string>());
                                auto compact = item;
                                compact.erase("passageIds");
                                pairEvidence.push_back(std::move(compact));
                            }
                        OrderedJson packet = {{"assessmentType", input.type}, {"choices", pairChoices},
                                              {"evidence", pairEvidence}};
                        OrderedJson passages = OrderedJson::array();
                        for (const auto& passage : proofPassages)
                            if (locations.count(passage.at("passageId").get<std::string>())) passages.push_back(passage);
                        if (!passages.empty()) {
                            packet["sourcePassages"] = std::move(passages);
                            if (!withinBudget(packet.dump(), 11500)) packet.erase("sourcePassages");
                        }
                        Json result = {{"clauseId", nullptr}, {"reason", "成对证明超过上下文预算"}};
                        Strings pairGrades;
                        appendUnique(pairGrades, findChoice(winner).at("grade").get<std::string>());
                        appendUnique(pairGrades, findChoice(challenger).at("grade").get<std::string>());
                        if (withinBudget(packet.dump(), 11500))
                            result = model.complete(Stage::Reference,
                                "比较两项已核验条例的医学适用关系。proofAlternatives为独立证明，禁止跨路径拼接。"
                                "distinctMinimum表示组内至少需要该数量的不同关节，limbGroups限定同一肢体。"
                                "结合证据的损伤归属及阈值，同一损伤选择实际适用的最高等级，独立损伤分别核对。"
                                "选择主参考条例并填写clauseId，无法确定时填null，简述理由。",
                                packet.dump(), Strings{winner, challenger}, pairGrades);
                        rounds.push_back({{"left", winner}, {"right", challenger}, {"result", result}});
                        const auto selected = result.value("clauseId", Json(nullptr));
                        winner = result.value("status", std::string("grade")) == "grade" && selected.is_string() &&
                            (selected == winner || selected == challenger)
                            ? selected.get<std::string>() : std::string{};
                    }
                    comparison = {{"clauseId", winner.empty() ? Json(nullptr) : Json(winner)},
                                  {"status", winner.empty() ? "review" : "grade"},
                                  {"pairwiseComparisons", std::move(rounds)}};
                } else
                    comparison = {{"clauseId", nullptr}, {"reason", "全局比较证据超过上下文预算"}};
                auto selected = comparePending && comparison.value("status", std::string{}) != "grade"
                    ? Json(nullptr) : comparison.value("clauseId", Json(nullptr));
                auto selectedId = selected.is_string() ? selected.get<std::string>() : std::string{};
                auto found = std::find_if(proposals.begin(), proposals.end(), [&](const ValidatedProposal& p) {
                    return p.decision.refs.front().at("id") == selectedId;
                });
                Strings validatedGrades;
                for (const auto& proposal : proposals)
                    appendUnique(validatedGrades, proposal.decision.grade.get<std::string>());
                auto proofScope = [](const ValidatedProposal& proposal) {
                    std::set<std::pair<std::string, std::string>> injuries;
                    bool unbound = false;
                    std::map<std::string, const Fact*> facts;
                    for (const auto& fact : proposal.evidence->facts) facts.emplace(fact.id, &fact);
                    auto collect = [&](const Json& path) {
                        for (const auto& condition : path)
                            for (const auto& id : condition.at("factIds")) {
                                const auto found = facts.find(id.get<std::string>());
                                if (found == facts.end()) { unbound = true; continue; }
                                const auto& fact = *found->second;
                                if (fact.field.rfind("age_at_", 0) == 0 || fact.field == "injury_date" ||
                                    fact.field == "assessment_date") continue;
                                if (fact.injuryEntity.empty() || fact.event.empty() || fact.event.front() == 'U') unbound = true;
                                else injuries.emplace(fact.injuryEntity, fact.event);
                            }
                    };
                    const auto& ref = proposal.decision.refs.front();
                    collect(ref.at("conditions"));
                    if (ref.contains("proofAlternatives"))
                        for (const auto& path : ref.at("proofAlternatives")) collect(path);
                    return std::make_pair(injuries, unbound || injuries.empty());
                };
                auto selectionConsistent = [&](const ValidatedProposal& selected) {
                    if (gradeSelectionConsistent(gradeOrder, selected.decision.grade.get<std::string>(), validatedGrades)) return true;
                    const auto selectedScope = proofScope(selected);
                    bool consistent = true;
                    for (const auto& other : proposals) {
                        if (gradeRank(other.decision.grade.get<std::string>()) >= gradeRank(selected.decision.grade.get<std::string>())) continue;
                        const auto otherScope = proofScope(other);
                        bool overlap = false;
                        for (const auto& injury : selectedScope.first) overlap |= otherScope.first.count(injury) != 0;
                        const bool unknown = selectedScope.second || otherScope.second;
                        const auto id = other.decision.refs.front().at("id");
                        const bool separatelyProposed = std::any_of(selected.independent.begin(), selected.independent.end(),
                            [&](const Json& item) { return item.value("clauseId", Json(nullptr)) == id; });
                        comparison["conflictScopes"].push_back({{"clauseId", id},
                            {"relation", overlap ? "same_injury" : unknown ? "unresolved" : "independent_injury"},
                            {"separatelyProposed", separatelyProposed}});
                        if (overlap || unknown || !separatelyProposed) consistent = false;
                    }
                    return consistent;
                };
                // The global comparison already considered these proofs.
                // Repeating the same model call cannot independently
                // resolve a conflict with a verified higher proposal.
                if (found == proposals.end()) {
                    bestDecision = baseDecision;
                    bestDecision.status = "needs_review";
                    appendUnique(bestDecision.warnings, "多个已核验条例的整体适用关系需要复核。");
                } else {
                    // A conflicting higher proposal requires review. Entity
                    // identity alone cannot decide which medical condition
                    // applies, so never replace the model's global choice.
                    if (selectionConsistent(*found)) {
                        comparison["programSelectedClauseId"] = found->decision.refs.front().at("id");
                        chosen = size_t(found - proposals.begin());
                        comparisonValid = true;
                    } else {
                        // Preserve the actual clauses responsible for the
                        // ordering conflict. Injury identity alone does not
                        // establish their medical applicability.
                        comparison["blockingClauses"] = Json::array();
                        const auto selectedRank = gradeRank(found->decision.grade.get<std::string>());
                        for (const auto& proposal : proposals)
                            if (gradeRank(proposal.decision.grade.get<std::string>()) < selectedRank) {
                                const auto& ref = proposal.decision.refs.front();
                                if (std::find(comparison["blockingClauses"].begin(), comparison["blockingClauses"].end(),
                                              ref.at("id")) == comparison["blockingClauses"].end())
                                    comparison["blockingClauses"].push_back(ref.at("id"));
                            }
                        bool resolvedConflict = false;
                        if (!comparison.at("blockingClauses").empty()) {
                            // Only the strongest complete proof can change the
                            // grade after this pair is resolved.
                            auto higher = proposals.end();
                            for (auto it = proposals.begin(); it != proposals.end(); ++it)
                                if (gradeRank(it->decision.grade.get<std::string>()) < selectedRank &&
                                    (higher == proposals.end() || gradeRank(it->decision.grade.get<std::string>()) <
                                     gradeRank(higher->decision.grade.get<std::string>()))) higher = it;
                            const auto higherId = higher->decision.refs.front().at("id").get<std::string>();
                            OrderedJson packetChoices = OrderedJson::array(), packetEvidence = OrderedJson::array();
                            std::set<std::string> needed, passages;
                            for (const auto& choice : choices) {
                                const auto id = choice.at("clauseId").get<std::string>();
                                if (id != selectedId && id != higherId) continue;
                                packetChoices.push_back(choice);
                                for (const auto& path : choice.at("proofAlternatives"))
                                    for (const auto& condition : path)
                                        for (const auto& evidenceId : condition.at("evidenceIds")) needed.insert(evidenceId.get<std::string>());
                            }
                            for (const auto& item : comparisonEvidence) {
                                if (!needed.count(item.at("id").get<std::string>())) continue;
                                packetEvidence.push_back(item);
                                if (item.contains("passageIds"))
                                    for (const auto& p : item.at("passageIds")) passages.insert(p.get<std::string>());
                                if (item.contains("scopeReferences"))
                                    for (const auto& p : item.at("scopeReferences")) passages.insert(p.at("passageId").get<std::string>());
                            }
                            OrderedJson packet = {{"assessmentType", input.type}, {"choices", packetChoices},
                                {"evidence", packetEvidence}, {"selectionConflict", {{"selected", selectedId}, {"higher", higherId}}}};
                            packet["sourcePassages"] = OrderedJson::array();
                            for (const auto& p : proofPassages)
                                if (passages.count(p.at("passageId").get<std::string>())) packet["sourcePassages"].push_back(p);
                            if (higher != proposals.end() && packetChoices.size() == 2 && withinBudget(packet.dump(), 11500)) {
                                try {
                                    auto recheck = model.complete(Stage::Reference,
                                        "全局选择与另一已核验的较重条例冲突。只比较这两项的完整证明、损伤归属和适用范围。"
                                        "核对数值、时间及同一损伤关系，选择实际适用的主条例。无法消除冲突时clauseId填null。",
                                        packet.dump(), Strings{selectedId, higherId},
                                        Strings{found->decision.grade.get<std::string>(), higher->decision.grade.get<std::string>()});
                                    comparison["selectionRecheck"] = recheck;
                                    if (recheck.value("clauseId", Json(nullptr)) == higherId) {
                                        chosen = size_t(higher - proposals.begin());
                                        comparison["programSelectedClauseId"] = higherId;
                                        comparisonValid = resolvedConflict = true;
                                    }
                                } catch (const Error& error) {
                                    if (error.code != "OUTPUT_TRUNCATED" && error.code != "CONTEXT_TOO_LONG" &&
                                        error.code != "MODEL_CONTEXT_EXCEEDED") throw;
                                }
                            }
                        }
                        if (!resolvedConflict) {
                            bestDecision = baseDecision;
                            bestDecision.status = "needs_review";
                            appendUnique(bestDecision.warnings, "全局选择与已核验的较重条例不一致，需复核适用关系。");
                            comparison["validationReason"] = "higher_validated_grade";
                        }
                    }
                }
            }
            } while (rebuildComparison);
            const bool haveAccepted = !proposals.empty();
            // Collect diagnostics once, including proposals resolved by global review.
            Json validatedProposals = Json::array();
            for (const auto& proposal : proposals) {
                std::set<std::string> usedFacts;
                const auto& ref = proposal.decision.refs.front();
                auto collectProof = [&](const Json& conditions) {
                    for (const auto& condition : conditions)
                        for (const auto& id : condition.at("factIds")) usedFacts.insert(id.get<std::string>());
                };
                collectProof(ref.at("conditions"));
                if (ref.contains("proofAlternatives"))
                    for (const auto& path : ref.at("proofAlternatives")) collectProof(path);
                Json proof = Json::array();
                for (const auto& fact : proposal.evidence->facts)
                    if (usedFacts.count(fact.id))
                        proof.push_back({{"factId", fact.id}, {"sourceId", fact.source},
                            {"eventId", fact.event}, {"injuryId", fact.injuryEntity}, {"quote", fact.evidence}});
                validatedProposals.push_back({{"grade", proposal.decision.grade}, {"references", proposal.decision.refs},
                    {"proofEvidence", proof}, {"independent", proposal.independent}});
            }
            if (comparisonValid) {
                // Separate batches can prove the same clause for different
                // injuries. Their trial evidence may reuse fact IDs.
                auto& selectedProposal = proposals[chosen];
                // Merging alternative proofs must not change a snapshot shared
                // by other proposals.
                if (!selectedProposal.evidence.unique())
                    selectedProposal.evidence = std::make_shared<Evidence>(*selectedProposal.evidence);
                auto& selectedRef = selectedProposal.decision.refs.front();
                auto& selectedFacts = selectedProposal.evidence->facts;
                std::map<std::string, size_t> factPositions;
                for (size_t i = 0; i < selectedFacts.size(); ++i) factPositions.emplace(selectedFacts[i].id, i);
                for (size_t i = 0; i < proposals.size(); ++i) {
                    if (i == chosen) continue;
                    const auto& other = proposals[i];
                    const auto& ref = other.decision.refs.front();
                    if (ref.at("id") != selectedRef.at("id")) continue;
                    auto& facts = selectedFacts;
                    std::map<std::string, std::string> remap;
                    std::vector<size_t> added;
                    std::set<std::string> needed;
                    std::vector<std::string> pendingFacts;
                    auto need = [&](const Json& ids) {
                        for (const auto& id : ids)
                            if (id.is_string() && needed.insert(id.get<std::string>()).second)
                                pendingFacts.push_back(id.get<std::string>());
                    };
                    auto needPath = [&](const Json& path) {
                        for (const auto& condition : path) {
                            need(condition.at("factIds"));
                            if (condition.contains("model") && condition.at("model").contains("factIds"))
                                need(condition.at("model").at("factIds"));
                        }
                    };
                    needPath(ref.at("conditions"));
                    if (ref.contains("proofAlternatives"))
                        for (const auto& path : ref.at("proofAlternatives")) needPath(path);
                    for (const auto& conflict : other.evidence->conflicts)
                        if (conflict.contains("factIds")) need(conflict.at("factIds"));
                    std::map<std::string, const Fact*> sourceFacts;
                    for (const auto& fact : other.evidence->facts) sourceFacts.emplace(fact.id, &fact);
                    for (size_t j = 0; j < pendingFacts.size(); ++j) {
                        const auto foundFact = sourceFacts.find(pendingFacts[j]);
                        if (foundFact == sourceFacts.end()) continue;
                        for (const auto& parent : foundFact->second->parents)
                            if (needed.insert(parent).second) pendingFacts.push_back(parent);
                    }
                    for (const auto& fact : other.evidence->facts) {
                        if (!needed.count(fact.id)) continue;
                        const auto position = factPositions.find(fact.id);
                        auto comparable = fact;
                        bool parentsResolved = true;
                        for (auto& parent : comparable.parents) {
                            const auto mapped = remap.find(parent);
                            if (mapped == remap.end()) parentsResolved = false;
                            else parent = mapped->second;
                        }
                        const auto* existing = position == factPositions.end() ? nullptr : &facts[position->second];
                        if (existing && parentsResolved && existing->event == comparable.event &&
                            existing->eligible == comparable.eligible && existing->number == comparable.number &&
                            existing->unit == comparable.unit && existing->side == comparable.side && existing->json() == comparable.json()) {
                            remap[fact.id] = fact.id;
                            continue;
                        }
                        auto copy = fact;
                        if (existing) {
                            size_t next = facts.size() + 1;
                            do { copy.id = "F" + std::to_string(next++); }
                            while (factPositions.count(copy.id));
                        }
                        remap[fact.id] = copy.id;
                        added.push_back(facts.size());
                        factPositions.emplace(copy.id, facts.size());
                        facts.push_back(std::move(copy));
                    }
                    for (auto at : added)
                        for (auto& parent : facts[at].parents)
                            if (remap.count(parent)) parent = remap.at(parent);
                    for (auto conflict : other.evidence->conflicts) {
                        if (conflict.contains("factIds"))
                            for (auto& id : conflict["factIds"])
                                if (id.is_string() && remap.count(id.get<std::string>())) id = remap.at(id.get<std::string>());
                        if (std::find(selectedProposal.evidence->conflicts.begin(), selectedProposal.evidence->conflicts.end(), conflict) ==
                            selectedProposal.evidence->conflicts.end()) selectedProposal.evidence->conflicts.push_back(std::move(conflict));
                    }
                    auto remapPath = [&](Json path) {
                        for (auto& condition : path) {
                            for (auto& id : condition.at("factIds"))
                                if (id.is_string() && remap.count(id.get<std::string>())) id = remap.at(id.get<std::string>());
                            if (condition.contains("model") && condition.at("model").contains("factIds"))
                                for (auto& id : condition["model"]["factIds"])
                                    if (id.is_string() && remap.count(id.get<std::string>())) id = remap.at(id.get<std::string>());
                        }
                        return path;
                    };
                    auto appendPath = [&](const Json& path) {
                        auto mapped = remapPath(path);
                        auto samePath = [&](const Json& existing) {
                            if (existing.size() != mapped.size()) return false;
                            for (size_t j = 0; j < mapped.size(); ++j)
                                if (existing[j].at("condition") != mapped[j].at("condition") ||
                                    existing[j].at("factIds") != mapped[j].at("factIds")) return false;
                            return true;
                        };
                        if (samePath(selectedRef.at("conditions"))) return;
                        if (!selectedRef.contains("proofAlternatives")) selectedRef["proofAlternatives"] = Json::array();
                        auto& alternatives = selectedRef["proofAlternatives"];
                        if (std::none_of(alternatives.begin(), alternatives.end(), samePath)) alternatives.push_back(std::move(mapped));
                    };
                    appendPath(ref.at("conditions"));
                    if (ref.contains("proofAlternatives"))
                        for (const auto& path : ref.at("proofAlternatives")) appendPath(path);
                }
                bestDecision = std::move(proposals[chosen].decision);
                bestEvidence = std::move(*proposals[chosen].evidence);
                separateConclusions = std::move(proposals[chosen].independent);
            }
            // An opaque clause proposed as medically applicable cannot be
            // silently discarded in favor of a lower verified grade.
            const auto selectedRank = comparisonValid && bestDecision.grade.is_string()
                ? size_t(gradeRank(bestDecision.grade.get<std::string>())) : gradeOrder.size();
            for (const auto& [id, candidate] : candidateStates)
                if (candidate.pending && candidate.reviewOnly && size_t(gradeRank(candidate.grade)) < selectedRank) {
                    bestDecision = baseDecision;
                    bestDecision.status = "needs_review";
                    appendUnique(bestDecision.warnings, "存在可能改变等级且条件尚待复核的条例。");
                    comparisonValid = false;
                    comparison["validationReason"] = "unresolved_review_only_clause";
                    separateConclusions = Json::array();
                    break;
                }
            if (comparisonValid)
                for (const auto& [id, candidate] : candidateStates) {
                    if (!candidate.pending || candidate.reviewOnly) continue;
                    const auto rank = size_t(gradeRank(candidate.grade));
                    // A lower nominal grade can still be the more specific
                    // applicable clause for the same injury. Use the same
                    // relevance test as the comparison, including when its
                    // context budget prevented a complete review.
                    bool affectsGrade = rank < selectedRank;
                    if (rank > selectedRank)
                        for (const auto& batch : batches)
                            for (const auto& item : batch.candidates)
                                if (item.at("clauseId") == id && reviewCanAffect(item, selectedRank))
                                    affectsGrade = true;
                    if (affectsGrade) {
                        bestDecision = baseDecision;
                        bestDecision.status = "needs_review";
                        appendUnique(bestDecision.warnings, "可能改变等级的候选存在原文依据但必要条件尚未解决，需复核。");
                        comparisonValid = false;
                        comparison["validationReason"] = "unresolved_relevant_clause";
                        comparison["unresolvedClauseId"] = id;
                        separateConclusions = Json::array();
                        break;
                    }
                }
            decision = std::move(bestDecision);
            if (haveAccepted && decision.status == "preliminary")
                evidence = std::move(bestEvidence);
            Json exclusionComparison = nullptr;
            Json exclusionValidation = Json::array();
            Json exclusionChecks = Json::array();
            for (const auto& [id, state] : candidateStates)
                for (const auto& check : state.proofs.checks())
                    if (check.value("status", "") == "contradicted") exclusionChecks.push_back(check);
            // A plausible unresolved injury clause prevents a global negative
            // conclusion even when a different batch supplied exclusions.
            bool globallyExcluded = globalNegativeProposed && !haveAccepted && input.type == "injury" && !exclusionChecks.empty()
                                    && std::none_of(candidateStates.begin(), candidateStates.end(), [](const auto& entry) {
                                        return entry.second.pending;
                                    });
            // Inspect source examinations even when extraction found no negative fact.
            const bool reviewExclusion = !haveAccepted && revokedProposals.empty() && input.type == "injury" &&
                !(completeBatchOutcome == "insufficient" && batches.size() == 1);
            if (reviewExclusion) {
                Json allCandidates = Json::array();
                std::set<std::string> exclusionCandidateIds;
                auto retainCandidate = [&](const Json& candidate) {
                    if (exclusionCandidateIds.insert(candidate.at("clauseId").get<std::string>()).second)
                        allCandidates.push_back(candidate);
                };
                for (const auto& batch : batches)
                    for (const auto& candidate : batch.candidates) retainCandidate(candidate);
                for (const auto& candidate : deferredCandidates) retainCandidate(candidate);
                // Exact source exclusions can identify clauses omitted by
                // ranked retrieval. Include them in the same global scope.
                decision.diagnostics["sourceExclusionCandidateIds"] = Json::array();
                for (auto& candidate : sourceCandidates) {
                    decision.diagnostics["sourceExclusionCandidateIds"].push_back(candidate.at("clauseId"));
                    auto existing = std::find_if(allCandidates.begin(), allCandidates.end(), [&](const Json& item) {
                        return item.at("clauseId") == candidate.at("clauseId");
                    });
                    if (existing == allCandidates.end()) allCandidates.push_back(std::move(candidate));
                    else (*existing)["sourceExclusionCandidate"] = true;
                }
                // Rebuild the scope globally, including partially supported
                // alternatives from batches that did not propose exclusion.
                auto globalScope = exclusionScope(allCandidates, exclusionChecks, &evidence, &material);
                if (globalScope.empty())
                    globallyExcluded = false;
                // A complete initial review already considered the entire case.
                // Reuse its negative only after the same global coverage check
                // required for a separate review has independently passed.
                globallyExcluded = globallyExcluded && globalNegativeProposed &&
                    confirmExclusions(material, globalScope, exclusionChecks, &evidence, true,
                                      &exclusionValidation, &exclusionQuotes);
                OrderedJson passages = OrderedJson::array();
                for (const auto& p : material.passages)
                    if (material.inScope(p))
                        passages.push_back({{"passageId", p.id()}, {"sourceId", p.source}, {"text", p.text}});
                OrderedJson scoped = OrderedJson::array();
                OrderedJson otherCandidates = OrderedJson::array();
                OrderedJson facts = OrderedJson::array();
                for (const auto& fact : evidence.facts) {
                    if (!fact.eligible && fact.certainty != "excluded" && fact.certainty != "uncertain" &&
                        fact.certainty != "conflicted")
                        continue;
                    facts.push_back(OrderedJson(modelFact(fact, factPassages[fact.id], wholePassageFacts.count(fact.id) != 0)));
                }
                Strings ids, grades;
                std::set<std::string> scopedIds;
                for (const auto& candidate : globalScope) {
                    ids.push_back(candidate.at("clauseId").get<std::string>());
                    scopedIds.insert(ids.back());
                    scoped.push_back(OrderedJson(compactClause(candidate)));
                }
                // Scoped clauses already contain their full text and grade.
                // Keep the remaining clauses visible once for applicability review.
                for (const auto& candidate : allCandidates)
                    if (!scopedIds.count(candidate.at("clauseId").get<std::string>()))
                        otherCandidates.push_back({{"clauseId", candidate.at("clauseId")}, {"grade", candidate.at("grade")},
                                                   {"text", candidate.at("text")}});
                OrderedJson context = {{"assessmentType", input.type}, {"otherCandidates", otherCandidates},
                                       {"exclusionCandidates", scoped}, {"sourcePassages", passages}, {"facts", facts},
                                       {"priorChecks", OrderedJson(exclusionChecks)}};
                // Extraction may have missed an explicit counterexample in the
                // source. Let the model inspect the original passages for the
                // medically relevant scope even without a prior negative proposal.
                // The result still requires independent global proof validation.
                decision.diagnostics["exclusionScopeClauseIds"] = ids;
                const bool completeNegativeDecision = completeBatchOutcome == "not_minor" && batches.size() == 1;
                const bool exclusionFits = !globallyExcluded && !completeNegativeDecision && !ids.empty() && !passages.empty() &&
                    withinBudget(context.dump(), 11500);
                if (exclusionFits) {
                    try {
                        for (const auto& id : ids)
                            appendUnique(globalModelIds, id);
                        exclusionComparison = model.complete(Stage::Reference,
                        "全局复核是否不构成轻微伤。根据全部原文和候选条例判断真实损伤及医学适用范围。"
                        "otherCandidates为复核范围外的候选，若仍可能适用则填review。"
                        "facts未列assertion表示reported，passageIds定位原文。"
                        "仅在所有合理适用的条例均有明确排除依据时填not_minor，clauseId填null。"
                        "checks仅列exclusionCandidates中足以排除相关条例的条件及逐字原文。"
                        "明确反证的relation填contradiction，未知条件填unknown。"
                        "数值低于必要下限且原文明确覆盖该指标时，relation填contradiction。"
                        "仅缺少数值或未记载时填unknown。direct表示条件成立，不能用于排除条件。"
                        "程序已核实反证的条件仅填conditionId和relation，引用字段留空。"
                        "若其他候选仍可能适用、证据不足或冲突，填insufficient或review。"
                        "无关条例无需逐条排除。additionalSelections填[]。", context.dump(), ids, grades, true);
                    } catch (const Error& error) {
                        if (error.code != "OUTPUT_TRUNCATED" && error.code != "CONTEXT_TOO_LONG" &&
                            error.code != "MODEL_CONTEXT_EXCEEDED")
                            throw;
                    }
                    if (exclusionComparison.is_object() && exclusionComparison.at("status") == "not_minor") {
                        Json checks = exclusionChecks;
                        for (const auto& check : exclusionComparison.at("checks"))
                            if (std::none_of(checks.begin(), checks.end(), [&](const Json& prior) { return sameProof(prior, check); }))
                                checks.push_back(check);
                        auto scope = exclusionScope(allCandidates, checks, &evidence, &material);
                        std::set<std::string> permitted(ids.begin(), ids.end());
                        const bool inScope = !scope.empty() && std::all_of(scope.begin(), scope.end(), [&](const Json& c) {
                            return permitted.count(c.at("clauseId").get<std::string>()) != 0;
                        });
                        const bool completeScope = inScope && std::all_of(ids.begin(), ids.end(), [&](const std::string& id) {
                            return std::any_of(scope.begin(), scope.end(), [&](const Json& c) {
                                return c.at("clauseId") == id;
                            });
                        });
                        if (!completeScope)
                            exclusionValidation.push_back({{"reason", "exclusion_scope_unconfirmed"}});
                        globallyExcluded = completeScope &&
                            confirmExclusions(material, scope, checks, &evidence, true, &exclusionValidation, &exclusionQuotes);
                    }
                } else if (!globallyExcluded && !completeNegativeDecision && ids.size() > 1 && !passages.empty()) {
                    // Preserve the complete source and all other clause descriptions
                    // in each packet. Only the detailed proof trees are partitioned.
                    Json combined = exclusionChecks;
                    Json rounds = Json::array();
                    std::function<bool(size_t, size_t)> resolve = [&](size_t begin, size_t end) {
                        OrderedJson packet = context;
                        packet["exclusionCandidates"] = OrderedJson::array();
                        packet["otherCandidates"] = otherCandidates;
                        packet["priorChecks"] = OrderedJson::array();
                        Strings allowed, packetGrades;
                        Json subset = Json::array(), checks = Json::array();
                        for (size_t i = 0; i < globalScope.size(); ++i) {
                            const auto& candidate = globalScope.at(i);
                            const auto id = candidate.at("clauseId").get<std::string>();
                            if (i < begin || i >= end) {
                                packet["otherCandidates"].push_back({{"clauseId", id},
                                    {"grade", candidate.at("grade")}, {"text", candidate.at("text")}});
                                continue;
                            }
                            allowed.push_back(id);
                            appendUnique(packetGrades, candidate.at("grade").get<std::string>());
                            subset.push_back(candidate);
                            packet["exclusionCandidates"].push_back(OrderedJson(compactClause(candidate)));
                        }
                        for (const auto& check : exclusionChecks) {
                            const auto cid = check.value("conditionId", std::string{});
                            if (std::any_of(allowed.begin(), allowed.end(), [&](const auto& id) {
                                    return cid.rfind(id + ":", 0) == 0;
                                })) {
                                checks.push_back(check);
                                packet["priorChecks"].push_back(OrderedJson(check));
                            }
                        }
                        auto split = [&]() {
                            if (end - begin <= 1) return false;
                            const auto middle = begin + (end - begin) / 2;
                            return resolve(begin, middle) && resolve(middle, end);
                        };
                        if (!withinBudget(packet.dump(), 11500)) return split();
                        Json answer;
                        try {
                            for (const auto& id : allowed) appendUnique(globalModelIds, id);
                            answer = model.complete(Stage::Reference,
                                "仅核对本批exclusionCandidates的必要条件反证。otherCandidates由其他批次处理。"
                                "全部本批条例均有明确反证时填not_minor，clauseId填null，checks逐字引用。"
                                "缺记录或存在冲突填unknown及review。程序将对所有批次和完整原文统一核验。",
                                packet.dump(), allowed, packetGrades, true);
                        } catch (const Error& error) {
                            if (error.code == "OUTPUT_TRUNCATED" || error.code == "CONTEXT_TOO_LONG" ||
                                error.code == "MODEL_CONTEXT_EXCEEDED") return split();
                            throw;
                        }
                        rounds.push_back(answer);
                        if (!answer.is_object() || answer.value("status", std::string{}) != "not_minor") return false;
                        for (const auto& check : answer.at("checks")) {
                            const auto cid = check.value("conditionId", std::string{});
                            if (std::none_of(allowed.begin(), allowed.end(), [&](const auto& id) {
                                    return cid.rfind(id + ":", 0) == 0;
                                })) return false;
                            if (std::none_of(checks.begin(), checks.end(), [&](const Json& prior) { return sameProof(prior, check); }))
                                checks.push_back(check);
                        }
                        if (!confirmExclusions(material, subset, checks, &evidence)) return false;
                        for (const auto& check : checks)
                            if (std::none_of(combined.begin(), combined.end(), [&](const Json& prior) { return sameProof(prior, check); }))
                                combined.push_back(check);
                        return true;
                    };
                    const bool resolved = resolve(0, ids.size());
                    exclusionComparison = {{"packetReviews", std::move(rounds)}};
                    if (resolved) {
                        const auto scope = exclusionScope(allCandidates, combined, &evidence, &material);
                        const bool sameScope = scope.size() == globalScope.size() &&
                            std::all_of(scope.begin(), scope.end(), [&](const Json& candidate) {
                                return scopedIds.count(candidate.at("clauseId").get<std::string>()) != 0;
                            });
                        const bool proofComplete = sameScope &&
                            confirmExclusions(material, scope, combined, &evidence, true, &exclusionValidation, &exclusionQuotes);
                        // Packet decisions establish condition witnesses.
                        // A case-level conclusion still requires a model choice.
                        if (proofComplete) {
                            OrderedJson finalPacket = context;
                            finalPacket.erase("otherCandidates");
                            finalPacket["facts"] = OrderedJson::array();
                            finalPacket["priorChecks"] = OrderedJson(combined);
                            finalPacket["caseDecision"] = true;
                            if (withinBudget(finalPacket.dump(), 11500)) {
                                try {
                                    for (const auto& id : ids) appendUnique(globalModelIds, id);
                                    auto final = model.complete(Stage::Reference,
                                        "根据全部原文和已核验的条件反证作全案选择。只有所有医学上合理适用的条例均已排除，"
                                        "且检查范围覆盖本次全部损伤时才填not_minor，clauseId填null。"
                                        "存在未解决的适用关系填review，材料不足填insufficient。"
                                        "priorChecks为已核验见证，无需重复引用。", finalPacket.dump(), ids, grades, true);
                                    exclusionComparison["caseDecision"] = final;
                                    globallyExcluded = final.value("status", std::string{}) == "not_minor" &&
                                        final.at("clauseId").is_null();
                                } catch (const Error& error) {
                                    if (error.code != "OUTPUT_TRUNCATED" && error.code != "CONTEXT_TOO_LONG" &&
                                        error.code != "MODEL_CONTEXT_EXCEEDED") throw;
                                }
                            }
                        }
                        if (!globallyExcluded)
                            exclusionValidation.push_back({{"reason", "exclusion_scope_unconfirmed"}});
                    } else exclusionValidation.push_back({{"reason", "exclusion_packet_unresolved"}});
                }
                if (completeNegativeDecision && !globallyExcluded) {
                    decision.status = "needs_review";
                    appendUnique(decision.warnings, "模型提出全案否定，现有条件或检查范围证明仍需复核。");
                    exclusionValidation.push_back({{"reason", "whole_case_negative_unconfirmed"}});
                }
            }
            if (globallyExcluded) {
                decision.status = "not_minor";
                decision.grade = nullptr;
                decision.missing.clear();
                negativeEvidence = join(exclusionQuotes, "；");
            }
            // Retention includes candidates actually expanded later in the
            // workflow, including those resolved without a model batch.
            stages["retainedClauseIds"] = allAllowed;
            decision.diagnostics.update(stages);
            decision.diagnostics["inputBatches"] = std::move(inputBatches);
            decision.diagnostics["globalComparison"] = std::move(comparison);
            decision.diagnostics["comparisonRounds"] = std::move(comparisonRounds);
            decision.diagnostics["targetedReviewResults"] = std::move(targetedReviewResults);
            decision.diagnostics["exclusionComparison"] = std::move(exclusionComparison);
            decision.diagnostics["exclusionValidation"] = std::move(exclusionValidation);
            Json proofCounts = {{"satisfied", 0}, {"contradicted", 0}};
            for (const auto& [id, state] : candidateStates)
                for (const auto& proof : state.proofs.checks()) {
                    const auto status = proof.value("status", std::string{});
                    if (proofCounts.contains(status)) proofCounts[status] = proofCounts.at(status).get<int>() + 1;
                }
            decision.diagnostics["verifiedConditionProofCount"] = std::move(proofCounts);
            decision.diagnostics["validatedProposals"] = std::move(validatedProposals);
            decision.diagnostics["revokedProposals"] = std::move(revokedProposals);
            decision.diagnostics["categoryExpansion"] = categoryExpansion;
            decision.diagnostics["deferredGlobalReviewClauseIds"] = deferredGlobalReviews;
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
            decision.diagnostics["independentConclusions"] = std::move(separateConclusions);
            decision.diagnostics["extractionCoverage"] = extractionCoverage;
            decision.diagnostics["workflow"] = "EVIDENCE";
        }
    }
    // Publish a grade only with a supporting reference for that same grade.
    // Keep failed proposals in diagnostics, never as supporting conclusions.
    if (decision.status == "preliminary" && (!decision.grade.is_string() ||
        std::none_of(decision.refs.begin(), decision.refs.end(), [&](const Json& ref) {
            return ref.value("relation", std::string{}) == "supports" && ref.value("grade", Json(nullptr)) == decision.grade;
        }))) {
        decision.status = "needs_review";
        appendUnique(decision.warnings, "等级与支持条款不一致，需复核。");
    }
    if (decision.status == "not_minor" && negativeEvidence.empty()) {
        decision.status = "needs_review";
        appendUnique(decision.warnings, "否定结论缺少可回查的排除依据，需复核。");
    }
    if (decision.status != "preliminary") {
        decision.grade = nullptr;
        for (auto& ref : decision.refs)
            if (ref.value("relation", std::string{}) == "supports") ref["relation"] = "incomplete";
        if (decision.diagnostics.contains("finalClauseIds")) decision.diagnostics["finalClauseIds"] = Json::array();
        if (decision.diagnostics.contains("independentConclusions")) decision.diagnostics["independentConclusions"] = Json::array();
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
