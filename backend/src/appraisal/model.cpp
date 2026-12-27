#include "appraisal.hpp"
#include "model_contract.hpp"
#include "httplib.h"
#include <algorithm>
#include <cstdlib>
#include <condition_variable>
#include <mutex>
#include <set>
#include <thread>

namespace appraisal {
namespace {
Json str(int max = 1000) {
    return {{"type", "string"}, {"maxLength", max}};
}
Json array(Json item, int max) {
    return {{"type", "array"}, {"items", std::move(item)}, {"maxItems", max}};
}
Json object(Json properties) {
    Json keys = Json::array();
    for (const auto& kv : properties.items())
        keys.push_back(kv.key());
    return {{"type", "object"},
            {"properties", std::move(properties)},
            {"required", keys},
            {"additionalProperties", false}};
}
Json enumeration(Json values) {
    return {{"enum", std::move(values)}};
}

const Json& compactSchema(Stage stage) {
    static const Json extraction =
        object({{"facts", array(object({{"field", str(64)},
                                        {"value", str(80)},
                                        {"evidence", str(120)},
                                        {"source", enumeration({"description", "image"})},
                                        {"certainty", enumeration({"observed", "reported", "derived", "uncertain",
                                                                   "excluded", "conflicted", "unknown"})}}),
                                8)},
                {"missingMaterials", array(str(), 8)},
                {"requiresReview", {{"type", "boolean"}}},
                {"conflicts", array(object({{"factIds", array(str(24), 30)}, {"reason", str()}}), 8)}});
    static const Json transcription =
        object({{"pages", array(object({{"imageIndex", {{"type", "integer"}, {"minimum", 1}, {"maximum", 6}}},
                                        {"text", str(8000)},
                                        {"issues", array(str(), 15)}}),
                                6)}});
    static const Json review =
        object({{"references",
                 array(object({{"clauseId", str(40)}, {"factIds", array(str(24), 30)}, {"evidence", str()}}), 16)}});
    static const Json reference = object({{"clauseId", {{"type", {"string", "null"}}, {"maxLength", 40}}},
                                          {"grade", {{"type", {"string", "null"}}, {"maxLength", 30}}},
                                          {"confidence", enumeration({"high", "medium", "low", nullptr})},
                                          {"reason", str(300)}});
    switch (stage) {
    case Stage::Transcribe:
        return transcription;
    case Stage::Extract:
        return extraction;
    case Stage::Review:
        return review;
    case Stage::Reference:
        return reference;
    }
    throw std::logic_error("未知推理阶段");
}

constexpr std::array<const char*, 4> schemaText = {contract::imageSchema, contract::extractSchema,
                                                   contract::reviewSchema, contract::referenceSchema};
const OrderedJson& schema(Stage stage, bool compact) {
    auto schemasFor = [](bool compact) {
        std::array<OrderedJson, schemaText.size()> schemas;
        for (size_t i = 0; i < schemas.size(); ++i)
            schemas[i] =
                compact ? OrderedJson(compactSchema(static_cast<Stage>(i))) : OrderedJson::parse(schemaText[i]);
        return schemas;
    };
    if (compact) {
        static const auto small = schemasFor(true);
        return small.at(static_cast<size_t>(stage));
    }
    // llama-server uses the declared property order when compiling the output grammar.
    static const auto full = schemasFor(false);
    return full.at(static_cast<size_t>(stage));
}

// Validate the wire schemas even if the upstream runs without constrained decoding.
bool conforms(const Json& value, const OrderedJson& spec) {
    if (spec.contains("$ref"))
        return spec["$ref"] == "#/$defs/__schema0"; // The fact's value may be any JSON value.
    if (spec.contains("enum"))
        return std::find(spec["enum"].begin(), spec["enum"].end(), OrderedJson(value)) != spec["enum"].end();
    if (spec.contains("anyOf"))
        return std::any_of(spec["anyOf"].begin(), spec["anyOf"].end(),
                           [&](const OrderedJson& s) { return conforms(value, s); });
    const auto& type = spec.at("type");
    if (type.is_array()) {
        for (const auto& t : type) {
            OrderedJson variant = spec;
            variant["type"] = t;
            if (conforms(value, variant))
                return true;
        }
        return false;
    }
    if (type == "object") {
        if (!value.is_object())
            return false;
        for (const auto& key : spec.at("required"))
            if (!value.contains(key.get_ref<const std::string&>()))
                return false;
        for (const auto& field : spec.at("properties").items())
            if (value.contains(field.key()) && !conforms(value[field.key()], field.value()))
                return false;
        return true;
    }
    if (type == "array") {
        return value.is_array() && value.size() <= spec.value("maxItems", size_t(-1)) &&
               value.size() >= spec.value("minItems", size_t(0)) &&
               std::all_of(value.begin(), value.end(), [&](const auto& v) { return conforms(v, spec["items"]); });
    }
    if (type == "string") {
        if (!value.is_string())
            return false;
        auto& text = value.get_ref<const std::string&>();
        auto n = length16(text);
        return n >= spec.value("minLength", 0) && n <= spec.value("maxLength", INT32_MAX) &&
               (!spec.contains("pattern") || !matches(text, spec.at("pattern"), 1).empty());
    }
    if (type == "integer")
        return value.is_number_integer() && value.get<double>() >= spec.value("minimum", -1e20) &&
               value.get<double>() <= spec.value("maximum", 1e20);
    if (type == "null")
        return value.is_null();
    return type == "boolean" && value.is_boolean();
}

void normalizeExtraction(Json& value) {
    if (!value.is_object())
        return;
    auto alias = [](Json& object, const char* target, const char* fallback) {
        if ((!object.contains(target) || object[target].is_null()) && object.contains(fallback))
            object[target] = object[fallback];
    };
    alias(value, "missingMaterials", "missing_information");
    alias(value, "requiresReview", "requires_review");
    if (value.contains("facts") && value["facts"].is_array()) {
        for (auto& f : value["facts"]) {
            if (!f.is_object())
                continue;
            if (!f.contains("source") || f["source"].is_null() || f["source"] == "")
                f["source"] = f.value("source_type", Json(nullptr)) == "image_observation" ? "image" : "description";
            if (!f.contains("evidence") || !f["evidence"].is_string()) {
                auto quote = f.find("source_excerpt");
                f["evidence"] = quote != f.end() && quote->is_string() ? *quote : Json("");
            }
        }
    }
    if (value.contains("conflicts") && value["conflicts"].is_array()) {
        for (auto& c : value["conflicts"]) {
            if (c.is_string()) {
                auto reason = normalize(c);
                Strings ids;
                for (const auto& m : matches(reason, R"(\bF[0-9]+\b)"))
                    appendUnique(ids, m.group[0]);
                c = {{"reason", firstChars(reason, 1000)}, {"factIds", ids}};
            } else if (c.is_object()) {
                alias(c, "factIds", "fact_ids");
                alias(c, "factIds", "between");
                alias(c, "reason", "description");
                if (!c.contains("factIds"))
                    c["factIds"] = Json::array();
            }
        }
    }
}

void normalizeAssessmentChecks(Json& value) {
    auto normalizeChecks = [](Json& checks) {
        if (!checks.is_array()) return;
        std::set<std::string> seen;
        Json distinct = Json::array();
        for (auto& check : checks) {
            const auto relation = check.value("relation", std::string{});
            check["status"] = relation == "conflict" ? "conflict" : relation == "contradiction" ? "contradicted" :
                (relation == "direct" || relation == "synonym" || relation == "subtype" || relation == "causal")
                    ? "satisfied" : "unknown";
            // Repeated explanations of the same witness are one proof.
            // Keep different relations, passages, facts and site mappings.
            Json identity = Json::object();
            for (const char* key : {"conditionId", "relation", "quote", "passageId", "factIds", "siteMapping"})
                if (check.contains(key)) identity[key] = check.at(key);
            if (seen.insert(identity.dump()).second) distinct.push_back(check);
        }
        checks = std::move(distinct);
    };
    normalizeChecks(value["checks"]);
    if (value.contains("additionalSelections"))
        for (auto& selection : value["additionalSelections"])
            normalizeChecks(selection["checks"]);
}
[[noreturn]] void timeout() {
    throw Error(504, "ANALYSIS_TIMEOUT", "评估超时，请稍后重试。");
}
[[noreturn]] void cancel() {
    throw Error(499, "CLIENT_CANCELLED", "本次分析已取消。");
}
[[noreturn]] void unavailable() {
    throw Error(503, "MODEL_UNAVAILABLE", "本地模型不可用，请检查 llama-server。");
}

// Interrupt the socket even when the upstream keeps sending a partial reply.
class UpstreamWatchdog {
    std::mutex mutex;
    std::condition_variable wake;
    bool done = false;
    std::thread worker;

  public:
    UpstreamWatchdog(httplib::Client& client, Clock::time_point deadline, const std::function<bool()>& cancelled)
        : worker([this, &client, deadline, &cancelled] {
              std::unique_lock<std::mutex> lock(mutex);
              while (!done) {
                  auto next = std::min(deadline, Clock::now() + std::chrono::milliseconds(150));
                  if (wake.wait_until(lock, next, [this] { return done; }))
                      return;
                  if (Clock::now() >= deadline || cancelled()) {
                      client.stop();
                      return;
                  }
              }
          }) {}
    ~UpstreamWatchdog() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            done = true;
        }
        wake.notify_one();
        worker.join();
    }
};

template <typename Send>
httplib::Result modelRequest(const Config& config, Clock::time_point deadline, const std::function<bool()>& cancelled,
                             std::chrono::milliseconds connectTimeout, Send send) {
    httplib::Client client(config.upstream);
    auto budget = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now());
    if (budget.count() <= 0)
        timeout();
    if (cancelled())
        cancel();
    client.set_connection_timeout(std::min(connectTimeout, budget));
    client.set_read_timeout(budget);
    client.set_write_timeout(budget);
    client.set_max_timeout(budget);
    client.set_payload_max_length(2 * 1024 * 1024);

    httplib::Result response;
    {
        UpstreamWatchdog watchdog(client, deadline, cancelled);
        response = send(client);
    }
    if (cancelled())
        cancel();
    checkDeadline(deadline);
    if (response && (response->status == 408 || response->status == 504))
        timeout();
    if (!response && (response.error() == httplib::Error::Timeout ||
                      response.error() == httplib::Error::ConnectionTimeout))
        timeout();
    return response;
}
} // namespace

void checkDeadline(Clock::time_point deadline) {
    if (Clock::now() >= deadline)
        timeout();
}

size_t Model::tokenCount(const std::string& text) const {
    const auto payload = Json{{"content", text}, {"add_special", false}, {"parse_special", false}}.dump();
    auto response = modelRequest(config, std::min(deadline, Clock::now() + std::chrono::seconds(5)), cancelled,
                                 std::chrono::seconds(2), [&](httplib::Client& client) {
        return client.Post("/tokenize", payload, "application/json");
    });
    if (response && response->status == 200) {
        const auto body = Json::parse(response->body, nullptr, false);
        if (body.contains("tokens") && body["tokens"].is_array())
            return body["tokens"].size();
    }
    // Compatible servers without tokenization use a conservative byte bound.
    return text.size();
}

ModelInfo discover(const Config& config, const std::function<bool()>& cancelled, Clock::time_point deadline) {
    auto lookupDeadline = std::min(deadline, Clock::now() + std::chrono::seconds(3));
    auto response = modelRequest(config, lookupDeadline, cancelled, std::chrono::seconds(2),
                                 [](httplib::Client& client) { return client.Get("/v1/models"); });
    if (!response || response->status != 200)
        unavailable();
    auto body = Json::parse(response->body, nullptr, false);
    Strings ids;
    if (body.contains("data") && body["data"].is_array()) {
        for (const auto& item : body["data"])
            if (item.contains("id") && item["id"].is_string())
                appendUnique(ids, item["id"].get<std::string>());
    }
    if (ids.empty())
        unavailable();
    auto text = config.textModel.empty() ? ids.front() : config.textModel;
    auto vision = config.visionModel.empty() ? text : config.visionModel;
    if (std::find(ids.begin(), ids.end(), text) == ids.end() ||
        std::find(ids.begin(), ids.end(), vision) == ids.end())
        unavailable();
    std::optional<bool> visionAvailable;
    for (const auto& item : body["data"]) {
        if (!item.contains("id") || item["id"] != vision || !item.contains("architecture"))
            continue;
        const auto& arch = item["architecture"];
        if (arch.contains("input_modalities") && arch["input_modalities"].is_array()) {
            const auto& modes = arch["input_modalities"];
            visionAvailable = std::find(modes.begin(), modes.end(), "image") != modes.end();
        }
    }
    return {text, vision, visionAvailable};
}

Json Model::complete(Stage stage, const std::string& system, const OrderedJson& user,
                     const Strings& allowedClauses, const Strings& allowedGrades, bool structuredAssessment) const {
    if (stage == Stage::Transcribe && info.visionAvailable == false)
        throw Error(503, "VISION_UNAVAILABLE", "当前 llama-server 只接受文本，请提交病历文字或配置视觉模型。");
    const char* names[] = {"medical_report_transcription", "fact_extraction", "assessment_result", "reference_grade"};
    const bool compact = config.chunkChars > 0;
    const char* workflow = std::getenv("APPRAISAL_WORKFLOW");
    const bool evidenceDriven = workflow && std::string(workflow) == "EVIDENCE";
    const bool structuredPrompt = compact || evidenceDriven;
    auto spec = schema(stage == Stage::Review && structuredAssessment ? Stage::Reference : stage, structuredPrompt);
    const bool comparisonOnly = evidenceDriven && stage == Stage::Reference && !structuredAssessment && !allowedClauses.empty();
    if (comparisonOnly) {
        OrderedJson ids = OrderedJson::array();
        for (const auto& id : allowedClauses)
            ids.push_back(id);
        ids.push_back(nullptr);
        // Global comparison selects among already verified clauses. Their
        // grades and condition proofs are owned by the program.
        spec = OrderedJson{{"type", "object"}, {"additionalProperties", false},
            {"properties", {{"clauseId", {{"enum", ids}}}, {"reason", OrderedJson(str(300))}}},
            {"required", {"clauseId", "reason"}}};
    }
    if (stage == Stage::Extract && evidenceDriven) {
        auto& facts = spec["properties"]["facts"];
        facts["maxItems"] = contract::evidenceFactLimit;
        auto& fact = facts["items"];
        fact["properties"]["id"] = OrderedJson(str(24));
        fact["properties"]["eventId"] = OrderedJson{{"type", {"string", "null"}}, {"maxLength", 24}};
        fact["properties"]["injuryId"] = OrderedJson{{"type", {"string", "null"}}, {"maxLength", 12}};
        fact["properties"]["value"] = OrderedJson{{"anyOf", {{{"type", "string"}, {"maxLength", 240}},
                                                           {{"type", "number"}}, {{"type", "boolean"}},
                                                           {{"type", "array"}, {"items", {{"type", "integer"}}},
                                                            {"maxItems", 32}}}}};
        fact["properties"]["evidence"] = OrderedJson(str(1000));
        fact["required"].push_back("id");
        Json dimensions = {{"type", "object"}, {"properties", Json::object()},
                           {"required", Json::array()}, {"additionalProperties", false}};
        for (const char* key : {"anatomy", "injury", "magnitude", "function", "temporal", "causality"})
            dimensions["properties"][key] = str(240);
        spec["properties"]["facts"]["items"]["properties"]["dimensions"] = OrderedJson(dimensions);
    }
    if ((stage == Stage::Reference || stage == Stage::Review) && structuredAssessment) {
        auto ids = OrderedJson::array();
        for (const auto& id : allowedClauses)
            ids.push_back(id);
        (void)allowedGrades;
        ids.push_back(nullptr);
        spec["properties"]["clauseId"]["enum"] = std::move(ids);
        spec["properties"].erase("grade");
        const Json checks = {{"type", "array"}, {"maxItems", 32}, {"items", {
            {"type", "object"}, {"additionalProperties", false}, {"required", {"index", "status", "quote"}},
            {"properties", {{"index", {{"type", "integer"}, {"minimum", 0}, {"maximum", 31}}},
                            {"status", {{"enum", {"satisfied", "contradicted", "unknown"}}}},
                            {"quote", {{"type", "string"}, {"maxLength", 240}}}}}}}};
        spec["properties"]["checks"] = OrderedJson(checks);
        if (evidenceDriven) {
            spec["properties"]["checks"]["maxItems"] = 256;
            auto& check = spec["properties"]["checks"]["items"];
            check["properties"].erase("index");
            check["properties"].erase("status");
            check["properties"]["conditionId"] = OrderedJson(str(80));
            check["properties"]["passageId"] = OrderedJson(str(100));
            check["properties"]["factIds"] = OrderedJson(array(str(24), 12));
            // Constrain references to the evidence actually supplied in this
            // batch. Empty references remain valid for unknown conditions.
            const auto context = user.is_string()
                ? OrderedJson::parse(user.get_ref<const std::string&>(), nullptr, false) : user;
            if (context.is_object()) {
                std::set<std::string> conditions, passages, facts;
                std::function<void(const OrderedJson&)> collect = [&](const OrderedJson& node) {
                    if (node.contains("conditionId") && node.at("conditionId").is_string())
                        conditions.insert(node.at("conditionId").get<std::string>());
                    if (node.contains("children"))
                        for (const auto& child : node.at("children")) collect(child);
                };
                for (const char* key : {"clauses", "exclusionCandidates"})
                    if (context.contains(key) && context.at(key).is_array())
                        for (const auto& clause : context.at(key))
                            if (clause.contains("logic")) collect(clause.at("logic"));
                for (const auto& p : context.value("sourcePassages", OrderedJson::array()))
                    if (p.contains("passageId")) passages.insert(p.at("passageId").get<std::string>());
                for (const auto& f : context.value("facts", OrderedJson::array()))
                    if (f.contains("id")) facts.insert(f.at("id").get<std::string>());
                auto enumerationFor = [](const std::set<std::string>& values, bool emptyAllowed) {
                    OrderedJson valuesJson = OrderedJson::array();
                    for (const auto& value : values) valuesJson.push_back(value);
                    if (emptyAllowed) valuesJson.push_back("");
                    return OrderedJson{{"enum", valuesJson}};
                };
                // A condition can have independent injury witnesses or
                // opposing source findings. Keep room for both in one call.
                const size_t witnesses = std::max({size_t(2), facts.size(), passages.size()});
                const size_t limit = conditions.empty() ? 0 :
                    conditions.size() > 256 / witnesses ? 256 : conditions.size() * witnesses;
                spec["properties"]["checks"]["maxItems"] = std::min<size_t>(256, limit);
                if (!conditions.empty())
                    check["properties"]["conditionId"] = enumerationFor(conditions, false);
                check["properties"]["passageId"] = enumerationFor(passages, true);
                if (facts.empty())
                    check["properties"]["factIds"]["maxItems"] = 0;
                else
                    check["properties"]["factIds"]["items"] = enumerationFor(facts, false);
            }
            check["properties"]["rationale"] = OrderedJson(str(100));
            check["properties"]["relation"] = OrderedJson(enumeration(
                {"direct", "synonym", "subtype", "causal", "contradiction", "unknown", "missing", "conflict"}));
            check["properties"]["siteMapping"] = {{"type", "object"}, {"additionalProperties", false},
                {"properties", {{"source", OrderedJson(str(16))}, {"standard", OrderedJson(str(16))}}},
                {"required", {"source", "standard"}}};
            check["required"] = OrderedJson{"conditionId", "quote", "passageId", "factIds",
                                            "rationale", "relation"};
        }
        spec["properties"]["reason"]["maxLength"] = 120;
        spec["properties"]["status"] = OrderedJson{{"enum", {"grade", "not_minor", "insufficient", "review"}}};
        spec["properties"]["evidenceQuote"] = OrderedJson{{"type", "string"}, {"maxLength", 240}};
        spec["required"] = OrderedJson{"clauseId", "confidence", "reason", "checks", "status", "evidenceQuote"};
        if (evidenceDriven) {
            spec["properties"].erase("confidence");
            spec["properties"].erase("evidenceQuote");
            spec["required"] = OrderedJson{"clauseId", "reason", "checks", "status"};
            OrderedJson separate = {
                {"type", "object"}, {"additionalProperties", false},
                {"properties", {{"clauseId", spec["properties"]["clauseId"]},
                                {"checks", spec["properties"]["checks"]},
                                {"separationBasis", OrderedJson(str(240))}}},
                {"required", {"clauseId", "checks", "separationBasis"}}};
            spec["properties"]["additionalSelections"] = {
                {"type", "array"}, {"items", separate}, {"maxItems", 12}};
            spec["required"].push_back("additionalSelections");
            const auto context = user.is_string()
                ? OrderedJson::parse(user.get_ref<const std::string&>(), nullptr, false) : user;
            if (context.is_object() && context.contains("choices") && context.contains("clauses")) {
                // Select the decision state before generating its supporting
                // checks and explanation in the global comparison.
                spec["properties"]["status"] = OrderedJson{{"enum", {"grade", "review"}}};
                OrderedJson properties = OrderedJson::object();
                for (const char* key : {"status", "clauseId", "checks", "reason"})
                    properties[key] = spec["properties"][key];
                spec["properties"] = std::move(properties);
                spec["required"] = OrderedJson{"status", "clauseId", "checks", "reason"};
            }
        }
    }
    auto instruction = structuredPrompt ? system
                                               : std::string("只输出符合以下JSON Schema的完整JSON对象：") +
                                                     schemaText.at(static_cast<size_t>(stage)) + "\n\n" + system;
    if (evidenceDriven && structuredAssessment)
        instruction += "解剖部位使用不同称呼时，可用siteMapping填写引文中的部位原词source和条例中的对应部位standard。"
                       "复核时独立核对该对应，无法确认时填unknown。";
    auto messages =
        OrderedJson::array({{{"role", "system"}, {"content", instruction}}, {{"role", "user"}, {"content", user}}});
    for (int attempt = 0; attempt < 2; ++attempt) {
        const auto& modelId = stage == Stage::Transcribe ? info.vision : info.text;
        OrderedJson payload = {
            {"model", modelId},
            {"messages", messages},
            {"response_format",
             {{"type", "json_schema"},
              {"json_schema", {{"name", names[static_cast<int>(stage)]}, {"strict", true}, {"schema", spec}}}}},
            {"max_tokens", comparisonOnly ? 256 : evidenceDriven && stage == Stage::Extract ? 4096 :
                           evidenceDriven && (stage == Stage::Reference || stage == Stage::Review) ? 3072 :
                           compact ? (stage == Stage::Extract ? 1024 : stage == Stage::Transcribe ? 1536 : 2048)
                                   : config.maxTokens},
            {"chat_template_kwargs", {{"enable_thinking", false}}}};
        if (modelId == "kimi-k2.5" || modelId == "kimi-k2.6")
            payload["thinking"] = {{"type", "disabled"}};
        payload["temperature"] = 0;
        auto data = payload.dump();
        ++calls[static_cast<size_t>(stage)];
        const auto started = Clock::now();
        auto response = modelRequest(config, deadline, cancelled, std::chrono::seconds(3), [&](httplib::Client& client) {
            return client.Post("/v1/chat/completions", data, "application/json");
        });
        inferenceMs += std::chrono::duration<double, std::milli>(Clock::now() - started).count();
        if (!response || response->status >= 500 || response->status == 404 || response->status == 429)
            unavailable();
        if (response->status != 200) {
            auto error = Json::parse(response->body, nullptr, false);
            if (error.contains("error") && error["error"].is_object() &&
                error["error"].value("type", Json(nullptr)) == "exceed_context_size_error") {
                if (config.chunkChars)
                    throw Error(502, "CONTEXT_TOO_LONG", "本段材料超过模型上下文。");
                const auto& detail = error["error"];
                std::string sizes;
                if (detail.value("n_prompt_tokens", Json(nullptr)).is_number_integer() &&
                    detail.value("n_ctx", Json(nullptr)).is_number_integer())
                    sizes = "（输入 " + detail["n_prompt_tokens"].dump() + " token，单槽上限 " +
                            detail["n_ctx"].dump() + " token）";
                throw Error(502, "MODEL_CONTEXT_EXCEEDED",
                            "本地 llama-server 的上下文不足" + sizes + "，请增大单槽上下文后重试。");
            }
            if (stage == Stage::Transcribe)
                throw Error(502, "VISION_UNAVAILABLE", "模型未接受图片，请使用带视觉投影的模型或提交报告文字。");
            throw Error(502, "UPSTREAM_REJECTED", "模型拒绝了本次请求，请核对上下文长度和模型配置。");
        }
        auto body = Json::parse(response->body, nullptr, false);
        if (body.contains("usage") && body["usage"].is_object()) {
            const auto& usage = body["usage"];
            if (usage.contains("prompt_tokens") && usage["prompt_tokens"].is_number_unsigned())
                promptTokens += usage["prompt_tokens"].get<size_t>();
            if (usage.contains("completion_tokens") && usage["completion_tokens"].is_number_unsigned())
                completionTokens += usage["completion_tokens"].get<size_t>();
        }
        if (body.contains("choices") && body["choices"].is_array() && !body["choices"].empty()) {
            const auto& choice = body["choices"][0];
            if (choice.is_object() && choice.value("finish_reason", Json(nullptr)) == "length")
                throw Error(502, "OUTPUT_TRUNCATED", "模型输出被截断，未生成评估结论。");
            if (choice.contains("message") && choice["message"].contains("content") &&
                choice["message"]["content"].is_string()) {
                auto reply = trimInput(choice["message"]["content"]);
                if (reply.rfind("```", 0) == 0) {
                    auto start = reply.find('\n');
                    auto end = reply.rfind("```");
                    if (start != std::string::npos && end > start)
                        reply = reply.substr(start + 1, end - start - 1);
                }
                auto parsed = Json::parse(reply, nullptr, false);
                if (stage == Stage::Extract)
                    normalizeExtraction(parsed);
                if (!parsed.is_discarded() && conforms(parsed, spec)) {
                    if (evidenceDriven && structuredAssessment)
                        normalizeAssessmentChecks(parsed);
                    return parsed;
                }
            }
        }
        if (!structuredPrompt && body.contains("choices") && body["choices"].is_array() && !body["choices"].empty()) {
            auto previous = body["choices"][0].value("message", Json::object()).value("content", Json(nullptr));
            if (previous.is_string())
                messages.push_back({{"role", "assistant"}, {"content", previous}});
            messages.push_back(
                {{"role", "user"},
                 {"content",
                  "刚才的回复未通过JSON结构校验。请只修正JSON格式与字段类型，输出完整对象，不得增加材料中没有的事实。所有必填字段必须存在，未知项使用空数组或null。"}});
        } else {
            messages[0]["content"] =
                instruction + "\n上次返回未通过 JSON 结构校验。按当前任务和字段约束重新输出完整对象，未知项使用空数组或 null。";
        }
    }
    throw Error(502, "INVALID_RESULT", "模型回复两次未通过结构校验，未生成评估结论。");
}
} // namespace appraisal
