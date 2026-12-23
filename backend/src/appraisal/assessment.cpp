#include "appraisal.hpp"
#include "model_contract.hpp"
#include <algorithm>
#include <ctime>

namespace appraisal {
namespace {
constexpr char factPrompt[] =
    "逐字摘录本段病历明确记载的主要事实。field用提示中的字段或clinical_finding，value用原文短语。"
    "evidence复制原文连续短句。肯定记载填reported，否定填excluded，疑似填uncertain。保留部位、数字和单位。两个记录"
    "明确矛盾才填conflicts和requiresReview=true，否则分别填[]和false。";
constexpr char reviewPrompt[] =
    "按给定条款核对待核条件。只引用已核实的事实编号和逐字引文，缺少依据返回空references。";
constexpr char referencePrompt[] =
    "仅在所列条款内提出单独的参考意见。材料不足时grade、clauseId和confidence填null。reason简短说明。";
constexpr char imagePrompt[] =
    "逐张转录图片中的可读报告原文。不要诊断或补字。pages逐页返回imageIndex、text和issues。";

Strings clauseOptions(const Catalog& standard, const std::vector<size_t>& indexes, size_t limit) {
    Strings options;
    for (auto i : indexes) {
        const auto& c = standard.document["clauses"][i];
        options.push_back(c["id"].get<std::string>() + "｜" + c["grade"].get<std::string>() + "｜" +
                          c["text"].get<std::string>());
        if (options.size() == limit)
            break;
    }
    return options;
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

std::string narrativeKey(const std::string& text) {
    auto value = normalize(text);
    for (const std::string side : {"左", "右", "双"}) {
        std::string token = side + "侧";
        for (auto pos = value.find(token); pos != std::string::npos; pos = value.find(token, pos + side.size()))
            value.replace(pos, token.size(), side);
    }
    return value;
}

void reviewNotes(const Json& review, const std::string& source, const Evidence& evidence, const Decision& decision,
                 Strings& nextSteps, Strings& warnings) {
    std::string factsText;
    for (const auto& f : evidence.facts)
        factsText += f.evidence + " " + (f.value.is_string() ? f.value.get<std::string>() : f.value.dump()) + " ";
    const auto verified = narrativeKey(source + " " + factsText);
    std::set<std::string> supported;
    for (const auto& r : decision.refs)
        if (r["relation"] == "supports" && r["grade"] == decision.grade)
            supported.insert(r["id"].get<std::string>());
    const auto checked = [&](std::string note, bool warning) -> std::string {
        if (note.empty() ||
            !matches(note, R"(\bF\d+\b|身份标识|身份资料|身份证|个人身份信息|(?:患者|伤者|被鉴定人|受检者)姓名)", 1)
                 .empty())
            return {};
        if (!matches(note,
                     R"((?i)\beventId\b|\bfactIds?\b|\bconditionLogic\b|\bschema\b|规范事实数据|映射到条款条件)", 1)
                 .empty())
            return hasAny(note, {"eventId", "事件归属"}) ? "补充原始病历以确认相关事实是否属于同一次外伤事件。"
                                                         : "补充原始病历以核实相关事实依据。";
        if (warning && evidence.conflicts.empty() && hasAny(note, {"冲突", "矛盾", "不一致", "存在差异"}))
            return {};
        auto text = narrativeKey(note);
        if (hasAny(text, {"张口", "咬合", "咀嚼", "颞颌", "颞下颌"}) &&
            !hasAny(verified, {"颌骨", "颞颌", "颞下颌", "牙齿", "口腔", "张口", "咬合", "咀嚼"}))
            return {};
        for (
            const auto& token : matches(
                text,
                R"((?:左|右|双)(?:耳道|耳|眼|鼻|肋骨|肺|额部|额叶|颞部|颞叶|顶骨|枕骨|上肢|下肢|肢体|手背|手部|足部|肩|膝|脊柱|肾|脾))"))
            if (!contains(verified, token.group[0]))
                return {};
        for (
            const auto& claim : matches(
                text,
                R"((?:脑|颅|神经|血管|肺|胸|腹|肾|脾|肝|心|眼|耳|鼻|颈|脊髓|肢体|骨|硬膜|内脏|外伤)\p{Han}{0,10}(?:疾病|病史|病|症|损伤|漏|癫痫|梗死|疝|气胸|血胸|出血|血肿|挫伤|挫裂伤|骨折|断裂|破裂|脱位|积液|撕裂|瘫痪|失语|软化灶|水肿|动脉瘤|积血|受压))"))
            if (!contains(verified, claim.group[0]))
                return {};
        for (const auto& omission : matches(text, R"((?:未提供|未记载|未提及|缺乏|没有提供|未明确)[^,。;]{0,20})"))
            for (const auto term : {"GCS", "格拉斯哥", "瞳孔", "对光反射", "Babinski", "巴彬斯基", "昏迷", "肌力",
                                    "肌张力", "蛛网膜下腔出血", "脑挫裂伤", "硬膜下出血", "耳道出血"})
                if (contains(omission.group[0], term) && contains(verified, term))
                    return {};
        if (hasAny(text, {"化学中毒", "毒物中毒", "中毒性脑病", "氟乙酸盐", "氟乙酰胺"}) &&
            hasAny(text, {"不属于", "不在", "超出", "不适用", "不纳入"}) &&
            hasAny(text, {"人体损伤程度鉴定标准", "本标准"}))
            return {};
        if (!hasAny(text, {"未映射", "不在本次官方原文依据"})) {
            for (const auto& id : matches(text, R"([456]\.\d+\.\d+(?:\.[a-z]|\.\d+|[a-z])?)"))
                if (!supported.count(id.group[0]))
                    return {};
            for (const auto& grade :
                 matches(text, "轻微伤|轻伤[一二三]级|重伤[一二三]级|[一二三四五六七八九十]+级伤残"))
                if (grade.group[0] != decision.grade &&
                    (!decision.grade.is_null() ||
                     matches(text,
                             "(?:未|不能|无法|不应|未能|不支持).{0,24}(?:满足|认定|定级|匹配|评估|成立|适用|结论)", 1)
                         .empty()))
                    return {};
        }
        return note;
    };
    for (const auto& item : review.at("nextSteps"))
        appendUnique(nextSteps, checked(item.get<std::string>(), false));
    for (const auto& item : review.at("warnings"))
        appendUnique(warnings, checked(item.get<std::string>(), true));
}

Json snapshot(const Input& input, const Model& model, const Evidence& evidence) {
    using Ordered = nlohmann::ordered_json;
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
        {"factPrompt", model.config.chunkChars ? sha256(factPrompt) : std::string(contract::factPromptVersion)},
        {"assessmentPrompt", model.config.chunkChars
                                 ? sha256(std::string(reviewPrompt) + referencePrompt + imagePrompt)
                                 : sha256(std::string(contract::assessmentRules) + "\n" + contract::reviewInstruction)},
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
    auto sources = transcribe(input, model, recognized, warnings);
    if (auto routed = assessT7b(input, model, requestId, recognized, sources)) {
        for (const auto& warning : warnings) (*routed)["warnings"].push_back(warning);
        return *routed;
    }
    Material material(sources, input.date);
    Json extracted = Json::array();
    const std::string sourceText = input.description + "\n" + recognized;
    if (model.config.chunkChars == 0) {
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
            auto parts = chunks(source.text, model.config.chunkChars);
            for (size_t i = 0; i < parts.size();) {
                const auto& chunk = parts[i];
                if (trimInput(chunk).empty()) {
                    ++i;
                    continue;
                }
                auto hints = firstChars(standard.hints(standard.search(chunk, 40)), 240);
                auto prompt =
                    std::string(factPrompt) + "\nsource=" + (source.id == "description" ? "description" : "image");
                if (!hints.empty())
                    prompt += "\n可能涉及的字段：\n" + hints;
                try {
                    auto batch = model.complete(Stage::Extract, prompt, chunk);
                    extracted.push_back({{"sourceId", source.id}, {"output", std::move(batch)}});
                    ++i;
                } catch (const Error& e) {
                    const bool sizeLimit = e.code == "CONTEXT_TOO_LONG" || e.code == "OUTPUT_TRUNCATED";
                    const int size = length16(chunk);
                    if (!sizeLimit || size <= 32)
                        throw;
                    auto smaller = chunks(chunk, (size + 1) / 2);
                    parts.erase(parts.begin() + i);
                    parts.insert(parts.begin() + i, smaller.begin(), smaller.end());
                }
            }
        }
    }
    const bool compact = model.config.chunkChars > 0;
    auto extractedEvidence = verify(material, sources, extracted, compact);
    auto filtered = filterQuotedEvidence(extractedEvidence, sources);
    const auto& evidence = filtered ? *filtered : extractedEvidence;
    if (!material.selectedEvent.empty() && material.datedEvents.size() > 1)
        appendUnique(warnings, "已按用户所选受伤日期对应的原文事件限定本次评估；其他事件事实未用于定级。");
    auto decision = evaluate(standard, material, evidence, input);
    const auto& reviewIds = compact ? decision.pending : decision.reviewClauses;
    if (!reviewIds.empty() && decision.status != "needs_review") {
        auto clauses = OrderedJson::array(), conditions = OrderedJson::array(), available = OrderedJson::array();
        std::set<std::string> fields, factIds, availableFields;
        auto inScope = [&](const Fact& f) {
            return material.selectedEvent.empty() || f.event.empty() || f.event == material.selectedEvent;
        };
        for (const auto& f : evidence.facts)
            if (inScope(f))
                availableFields.insert(f.field);
        for (const auto& ref : decision.refs) {
            const auto& conditions = ref.at("conditions");
            if (ref.at("relation") != "incomplete" ||
                std::none_of(conditions.begin(), conditions.end(), [](const Json& c) { return c.at("met") == true; }) ||
                std::none_of(conditions.begin(), conditions.end(), [](const Json& c) { return c.at("met").is_null(); }))
                continue;
            for (const auto& condition : conditions)
                for (const auto& id : condition.at("factIds"))
                    factIds.insert(id.get<std::string>());
        }
        Strings options;
        for (const auto& clause : standard.sourceDocument.at("clauses")) {
            const auto id = clause.at("id").get<std::string>();
            if (std::find(reviewIds.begin(), reviewIds.end(), id) == reviewIds.end())
                continue;
            clauses.push_back(clause);
            options.push_back(id + " " + clause.at("text").get<std::string>());
            const auto& logic = clause.at("conditionLogic").at("logic");
            auto required = logicFields(logic);
            fields.insert(required.begin(), required.end());
            auto pending = OrderedJson::array();
            for (const auto& ref : decision.refs) {
                if (ref["id"] != id)
                    continue;
                for (const auto& condition : ref["conditions"]) {
                    if (condition["met"].is_null())
                        pending.push_back({{"condition", condition["condition"]},
                                           {"evidence", condition["evidence"]},
                                           {"factIds", condition["factIds"]},
                                           {"met", nullptr}});
                }
            }
            if (pending.empty())
                pending.push_back({{"condition", clause.at("text")},
                                   {"evidence", ""},
                                   {"factIds", Json::array()},
                                   {"met", nullptr}});
            conditions.push_back({{"clauseId", id}, {"conditionLogic", logic}, {"conditions", pending}});
            if (compact && options.size() == 6)
                break;
        }
        const auto direct = factIds;
        for (const auto& f : extractedEvidence.facts)
            if (direct.count(f.id))
                factIds.insert(f.parents.begin(), f.parents.end());
        std::set<std::string> sentIds;
        for (const auto& fact : extractedEvidence.facts)
            if (inScope(fact) &&
                (factIds.count(fact.id) || (availableFields.count(fact.field) && fields.count(fact.field))) &&
                sentIds.insert(fact.id).second) {
                available.push_back(compact ? OrderedJson{{"id", fact.id}, {"evidence", firstChars(fact.evidence, 80)}}
                                            : extractedFact(fact));
                if (compact && available.size() == 12)
                    break;
            }
        OrderedJson payload;
        std::string instructions;
        if (compact) {
            instructions = reviewPrompt;
            payload = {{"clauses", options}, {"facts", available}};
        } else {
            OrderedJson context = {{"standard", standard.sourceDocument.at("standard")},
                                   {"principles", standard.sourceDocument.at("principles")},
                                   {"clauses", clauses}};
            instructions = std::string(contract::assessmentRules) + "\n\n" + contract::reviewInstruction +
                           "\n\n本次评估类型：" + input.type + "\n官方原文依据：" + context.dump();
            payload = {{"assessmentType", input.type},         {"facts", available},
                       {"conflicts", Json::array()},           {"requiresReview", false},
                       {"missingMaterials", evidence.missing}, {"injuryDate", input.date},
                       {"treatmentStatus", input.treatment},   {"reviewConditions", conditions}};
        }
        auto user = compact ? payload.dump() : "<verified_facts>\n" + payload.dump() + "\n</verified_facts>";
        auto review = model.complete(Stage::Review, instructions, user);
        auto& proposals = review.at("references");
        proposals.erase(std::remove_if(proposals.begin(), proposals.end(),
                                       [&](const Json& item) {
                                           return std::none_of(
                                               clauses.begin(), clauses.end(), [&](const OrderedJson& c) {
                                                   return c.at("id").get_ref<const std::string&>() ==
                                                          item.at("clauseId").get_ref<const std::string&>();
                                               });
                                       }),
                        proposals.end());
        decision = evaluate(standard, material, evidence, input, review);
        if (!compact)
            reviewNotes(review, sourceText, evidence, decision, nextSteps, warnings);
    }
    // Disability requires the model to confirm the applicable clause after
    // source and condition checks. A rule match alone cannot release a grade.
    if (input.type == "disability" && decision.status == "preliminary") {
        OrderedJson candidates = OrderedJson::array(), verified = OrderedJson::array();
        for (const auto& ref : decision.refs)
            if (ref.at("relation") == "supports")
                candidates.push_back({{"clauseId", ref.at("id")}, {"grade", ref.at("grade")},
                                      {"text", ref.at("text")}, {"conditions", ref.at("conditions")}});
        for (const auto& fact : evidence.facts)
            if (fact.eligible && (material.selectedEvent.empty() || fact.event.empty() ||
                                  fact.event == material.selectedEvent))
                verified.push_back(extractedFact(fact));
        auto answer = model.complete(Stage::Reference,
            "依据已核验事实和伤残标准候选条款独立判级。核对功能障碍、鉴定时机、因果关系及条款限定。"
            "比较全部候选的医学适用性，选择证据完整支持的最高等级条款，grade须与该条款一致。"
            "无法确定时grade和clauseId均填null。"
            "reason简述依据，confidence填写high、medium或low。",
            OrderedJson{{"assessmentType", input.type}, {"facts", verified}, {"clauses", candidates},
                        {"treatmentStatus", input.treatment}}.dump());
        bool supported = false;
        if (answer.at("clauseId").is_string() && answer.at("grade").is_string())
            for (const auto& ref : decision.refs)
                if (ref.at("relation") == "supports" && ref.at("id") == answer.at("clauseId") &&
                    ref.at("grade") == answer.at("grade")) {
                    decision.grade = answer.at("grade");
                    supported = true;
                    break;
                }
        if (!supported) {
            decision.grade = nullptr;
            decision.status = "insufficient";
            appendUnique(decision.missing, "需核实模型未能确认的伤残条款适用条件。");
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
    if (decision.grade.is_null()) {
        auto candidates = standard.search(sourceText, 40, extractedEvidence.facts);
        if (!candidates.empty()) {
            auto options = clauseOptions(standard, candidates, compact ? 8 : 15);
            auto text = firstChars(sourceText, compact ? model.config.chunkChars : 4000);
            try {
                auto prompt = compact ? referencePrompt : contract::referencePrompt;
                auto user =
                    "<material>\n" + text + "\n</material>\n\n<clauses>\n" + join(options, "\n") + "\n</clauses>";
                result["reference"] = model.complete(Stage::Reference, prompt, user);
            } catch (const Error& e) {
                if (e.status == 499)
                    throw;
                if (e.status == 504)
                    warnings.insert(warnings.begin(), "模型生成参考意见超时，已返回核实后的主结论。");
            } // The main decision is already verified.
        }
    }
    if (warnings.size() > 20)
        warnings.resize(20);
    result["warnings"] = std::move(warnings);
    return result;
}

Json envelope(const Json& result) {
    Strings refs, notes = result["warnings"].get<Strings>();
    for (const auto& r : result["references"])
        refs.push_back(r["id"].get<std::string>() + " " + r["text"].get<std::string>());
    for (const auto& s : result["missingMaterials"])
        notes.push_back(s);
    Json legacy = {{"grade", result["grade"].is_null()
                                 ? (result["status"] == "not_applicable" ? "不适用当前标准" : "需补充材料")
                                 : result["grade"].get<std::string>()},
                   {"summary", result["summary"]},
                   {"logic", result["reasoning"]},
                   {"matches", refs},
                   {"explanation", join(notes, "\n")}};
    Json part = {{"text", legacy.dump()}};
    return {{"result", result}, {"candidates", Json::array({{{"content", {{"parts", Json::array({part})}}}}})}};
}
} // namespace appraisal
