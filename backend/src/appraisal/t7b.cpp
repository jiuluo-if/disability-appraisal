#include "appraisal.hpp"
#include "runtime_paths.hpp"
#include <algorithm>
#include <atomic>
#include <ctime>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <csignal>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace appraisal {
namespace {
std::string setting(const char* name, const std::string& fallback) {
    const char* value = std::getenv(name);
    return value && *value ? value : fallback;
}
[[noreturn]] void bridgeError() {
    throw Error(503, "T7B_UNAVAILABLE", "T7b 适配服务不可用，请检查 Python、参考目录及模型配置。");
}

// Each request has its own pipes. Material and credentials never enter the command line.
Json invoke(const Model& model, const Json& request) {
    auto script = setting("T7B_BRIDGE_PATH", (assessmentCoreDirectory() / "service.py").u8string());
#ifdef _WIN32
    auto bundledPython = executableDirectory().parent_path() / "runtime/python/python.exe";
    std::error_code pythonError;
    auto python = setting("T7B_PYTHON", std::filesystem::is_regular_file(bundledPython, pythonError)
                                        ? bundledPython.u8string() : "python.exe");
    auto quote = [](const std::string& s) {
        if (s.find('"') != std::string::npos || s.empty() || s.back() == '\\')
            bridgeError();
        return L"\"" + std::filesystem::u8path(s).wstring() + L"\"";
    };
    auto command = quote(python) + L" -I -B " + quote(script);
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE childIn = nullptr, parentIn = nullptr, parentOut = nullptr, childOut = nullptr;
    static std::mutex creation;
    PROCESS_INFORMATION process{};
    {
        std::lock_guard<std::mutex> lock(creation);
        if (!CreatePipe(&childIn, &parentIn, &security, 0)) bridgeError();
        if (!CreatePipe(&parentOut, &childOut, &security, 0)) {
            CloseHandle(childIn); CloseHandle(parentIn); bridgeError();
        }
        SetHandleInformation(parentIn, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(parentOut, HANDLE_FLAG_INHERIT, 0);
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdInput = childIn;
        startup.hStdOutput = childOut;
        startup.hStdError = childOut;
        bool ok = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                 nullptr, nullptr, &startup, &process);
        CloseHandle(childIn); CloseHandle(childOut);
        if (!ok) { CloseHandle(parentIn); CloseHandle(parentOut); bridgeError(); }
    }
    auto writePipe = [&](const std::string& data) {
        size_t pos = 0;
        while (pos < data.size()) {
            DWORD n = 0;
            if (!WriteFile(parentIn, data.data() + pos, static_cast<DWORD>(std::min<size_t>(65536, data.size() - pos)), &n, nullptr) || !n) break;
            pos += n;
        }
        CloseHandle(parentIn);
    };
    std::string output;
    auto readPipe = [&] {
        char buffer[8192]; DWORD n;
        while (ReadFile(parentOut, buffer, sizeof(buffer), &n, nullptr) && n)
            if (output.size() < 1024 * 1024) output.append(buffer, n);
        CloseHandle(parentOut);
    };
    std::thread writer(writePipe, request.dump()), reader(readPipe);
    while (WaitForSingleObject(process.hProcess, 100) == WAIT_TIMEOUT) {
        if (model.cancelled() || Clock::now() >= model.deadline) {
            TerminateProcess(process.hProcess, 1);
            break;
        }
    }
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD code = 1; GetExitCodeProcess(process.hProcess, &code);
    writer.join(); reader.join();
    CloseHandle(process.hThread); CloseHandle(process.hProcess);
#else
    auto python = setting("T7B_PYTHON", "python3");
    int input[2], outputPipe[2];
    if (pipe(input) != 0) bridgeError();
    if (pipe(outputPipe) != 0) { close(input[0]); close(input[1]); bridgeError(); }
    for (int fd : {input[0], input[1], outputPipe[0], outputPipe[1]}) fcntl(fd, F_SETFD, FD_CLOEXEC);
    auto pid = fork();
    if (pid == 0) {
        dup2(input[0], STDIN_FILENO); dup2(outputPipe[1], STDOUT_FILENO);
        close(input[0]); close(input[1]); close(outputPipe[0]); close(outputPipe[1]);
        execlp(python.c_str(), python.c_str(), "-I", "-B", script.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    close(input[0]); close(outputPipe[1]);
    if (pid < 0) { close(input[1]); close(outputPipe[0]); bridgeError(); }
    auto writePipe = [&](const std::string& data) {
        size_t pos = 0;
        while (pos < data.size()) {
            auto n = write(input[1], data.data() + pos, data.size() - pos);
            if (n <= 0) break;
            pos += static_cast<size_t>(n);
        }
        close(input[1]);
    };
    std::string output;
    auto readPipe = [&] {
        char buffer[8192]; ssize_t n;
        while ((n = read(outputPipe[0], buffer, sizeof(buffer))) > 0)
            if (output.size() < 1024 * 1024) output.append(buffer, static_cast<size_t>(n));
        close(outputPipe[0]);
    };
    std::thread writer(writePipe, request.dump()), reader(readPipe);
    int status = 0;
    while (waitpid(pid, &status, WNOHANG) == 0) {
        if (model.cancelled() || Clock::now() >= model.deadline) {
            kill(pid, SIGKILL); waitpid(pid, &status, 0); break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    writer.join(); reader.join();
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
#endif
    if (model.cancelled()) throw Error(499, "CLIENT_CANCELLED", "本次分析已取消。");
    checkDeadline(model.deadline);
    if (code != 0) bridgeError();
    auto result = Json::parse(output, nullptr, false);
    if (!result.is_object() || !result.contains("action") || !result.contains("selected")) bridgeError();
    return result;
}
} // namespace

std::optional<Json> assessT7b(const Input& input, const Model& model, const std::string& id,
                               const std::string& recognized, const std::vector<Source>& sources) {
    auto mode = setting("INJURY_ASSESSMENT_MODE", "R9");
    if (mode == "legacy-r9") mode = "R9";
    if (input.type != "injury" || mode == "legacy") return std::nullopt;
    if (mode != "A" && mode != "T7b" && mode != "R8" && mode != "R9")
        throw Error(503, "INVALID_MODE", "伤情评估模式配置无效。");
    // The reference prompts accept text only; contextual fields must not be silently lost.
    auto statement = input.description;
    if (!recognized.empty()) statement += "\n" + recognized;
    if (!input.date.empty()) statement += "\n用户选择的受伤日期：" + input.date;
    Json request = {{"reference_dir", setting("T7B_REFERENCE_DIR", assessmentCoreDirectory().u8string())},
                    {"statement", statement}, {"record_id", id}, {"mode", mode},
                    {"model", model.info.text}, {"upstream", model.config.upstream},
                    {"timeout_seconds", model.config.timeoutMs / 1000.0}};
    if (mode == "R9")
        request["pipeline"] = {{"prepare_only", true}};
    auto routed = invoke(model, request);
    auto selected = routed.at("selected");
    // Reuse the same source and measurement checks as the disability path.
    Material material(sources, input.date);
    auto verifyRoute = [&](const Json& route, const Json& selection) {
        Json extractions = Json::array();
        Json extractedFacts = Json::array();
        auto appendQuote = [&](const std::string& rawQuote, const std::string& certainty) {
            const auto quote = normalize(rawQuote);
            if (quote.empty())
                return;
            for (const auto& source : sources) {
                if (!contains(source.text, quote))
                    continue;
                extractedFacts.push_back({{"field", "clinical_finding"}, {"value", quote}, {"evidence", quote},
                    {"source", source.id == "description" ? "description" : "image"}, {"certainty", certainty}});
                break;
            }
        };
        if (mode == "R9" && route.contains("extracted_index") && route.at("extracted_index").contains("injuries")) {
            for (const auto& item : route.at("extracted_index").at("injuries")) {
                const auto certainty = item.at("certainty").get<std::string>();
                appendQuote(item.at("quote").get<std::string>(), certainty == "confirmed" ? "reported" :
                            certainty == "suspected" ? "uncertain" : "excluded");
            }
        }
        if (mode == "R9" && selection.is_object() && selection.value("status", "") == "grade" &&
            selection.contains("evidence_quote") && selection.at("evidence_quote").is_string())
            appendQuote(selection.at("evidence_quote").get<std::string>(), "reported");
        // Source IDs are resolved from exact quotations by the common verifier.
        if (!extractedFacts.empty())
            extractions.push_back({{"sourceId", "all"}, {"output", {{"facts", extractedFacts},
                {"missingMaterials", Json::array()}, {"conflicts", Json::array()}, {"requiresReview", false}}}});
        return verify(material, sources, extractions, true);
    };
    auto evidence = verifyRoute(routed, selected);
    const auto& standard = catalog(input.type);
    Json clauseChecks = Json::object();
    if (mode == "R9" && routed.contains("extracted_index") && routed.contains("candidate_clause_ids")) {
        auto ids = routed.at("candidate_clause_ids").get<Strings>();
        clauseChecks = checkClauses(standard, ids, material, evidence);
        Json facts = Json::array();
        for (const auto& fact : evidence.facts) {
            if (facts.size() == 100)
                break;
            facts.push_back({{"field", fact.field}, {"value", fact.value}, {"evidence", fact.evidence},
                             {"certainty", fact.certainty}, {"eligible", fact.eligible}, {"event", fact.event}});
        }
        request["pipeline"] = {{"index", routed.at("extracted_index")}, {"clause_checks", clauseChecks}, {"facts", facts}};
        routed = invoke(model, request);
        selected = routed.at("selected");
        evidence = verifyRoute(routed, selected);
    }
    bool grade = routed.at("action") == "select" && selected.is_object() && selected.value("status", "") == "grade" &&
                 selected["grade"].is_string();
    auto quoteEligible = [&](const Json& selection) {
        if (!selection.is_object() || !selection.contains("evidence_quote") || !selection["evidence_quote"].is_string())
            return false;
        const auto quote = normalize(selection["evidence_quote"].get<std::string>());
        return !quote.empty() && std::any_of(evidence.facts.begin(), evidence.facts.end(), [&](const Fact& f) {
            return f.eligible && contains(f.evidence, quote);
        });
    };
    auto checked = evaluate(standard, material, evidence, input);
    if (checked.status == "needs_review")
        grade = false;
    bool contradicted = false;
    if (grade && selected["primary_clause"].is_string()) {
        auto condition = checkClause(standard, selected["primary_clause"].get<std::string>(), material, evidence);
        contradicted = condition == false || (mode == "R9" && !quoteEligible(selected));
        if (contradicted)
            grade = false;
    }
    if (contradicted && mode == "R9" && routed.contains("extracted_index") &&
        routed.contains("cost") && routed["cost"].value("thinking_calls", 0) == 0) {
        // Reuse the extraction and request one semantic review of the contradiction.
        request["review_context"] = {{"index", routed["extracted_index"]},
                                     {"clause_id", selected["primary_clause"]}};
        routed = invoke(model, request);
        selected = routed.at("selected");
        evidence = verifyRoute(routed, selected);
        grade = routed.at("action") == "select" && selected.is_object() &&
                selected.value("status", "") == "grade" && selected["grade"].is_string() &&
                selected["primary_clause"].is_string();
        contradicted = grade && (checkClause(standard, selected["primary_clause"].get<std::string>(),
                                             material, evidence) == false || !quoteEligible(selected));
        if (contradicted)
            grade = false;
    }
    // The historical text-only reference has no deterministic event binding.
    if (grade && (!input.date.empty() || !selected["evidence_quote"].is_string() ||
                  (input.description.find(selected["evidence_quote"].get<std::string>()) == std::string::npos &&
                   recognized.find(selected["evidence_quote"].get<std::string>()) == std::string::npos)))
        grade = false;
    auto status = grade ? "preliminary" : "needs_review";
    std::string reason = "模型结果需要专业人员复核。";
    if (!input.date.empty()) reason = "所选受伤日期对应事件须人工核对，暂不自动输出等级。";
    else if (checked.status == "needs_review") reason = "关键事实存在冲突，需核对原始材料。";
    else if (contradicted) reason = "模型选择的条款与可核验条件矛盾，需核对原始材料。";
    else if (!grade && routed.at("action") == "select") reason = "模型引文未能回查材料，需专业人员复核。";
    if (!grade && selected.is_object()) {
        auto special = selected.value("status", "");
        if (special == "not_minor") reason = "模型认为不构成轻微伤，需专业人员复核。";
        if (special == "insufficient") reason = "模型认为材料不足，需核实缺失材料。";
        if (special == "insufficient") status = "insufficient";
    }
    Json refs = Json::array();
    Json facts = Json::array();
    for (const auto& fact : evidence.facts)
        facts.push_back(fact.json());
    if (grade && selected["primary_clause"].is_string()) {
        auto clause = selected["primary_clause"];
        for (const auto& c : standard.document.at("clauses"))
            if (c.at("id") == clause) {
                Json reference = c;
                reference["relation"] = "supports";
                reference["evidence"] = firstChars(selected.value("evidence_quote", ""), 1000);
                reference["reasoning"] = "模型选择的条款，需人工核对。";
                reference["sourceUrl"] = standard.document.at("standard").at("sourceUrl");
                reference["conditions"] = Json::array({{{"condition", "条款适用条件"},
                    {"evidence", selected.value("evidence_quote", "")}, {"met", nullptr}}});
                for (const auto& ref : checked.refs)
                    if (ref.at("id") == clause && ref.at("relation") == "supports") {
                        reference["conditions"] = ref.at("conditions");
                        break;
                    }
                refs.push_back(reference); break;
            }
    }
    if (grade) reason = "模型依据候选条款给出初步等级，须由专业人员核对完整材料与适用条款。";
    Json routing = {{"action", grade ? "select" : "review"}, {"source", grade ? routed.at("source") : Json(nullptr)},
                    {"reason", routed.at("reason")}, {"invalid_stages", routed.at("invalid_stages")}};
    if (!grade && routed.at("action") == "select")
        routing["reason"] = input.date.empty() ? "quote_not_in_material" : "event_binding_required";
    if (selected.is_object()) routing["modelStatus"] = selected.value("status", "");
    if (mode == "R9") {
        Json counts = {{"satisfied", 0}, {"excluded", 0}, {"unknown", 0}};
        for (const auto& item : clauseChecks) {
            const auto key = item.is_null() ? "unknown" : item.get<bool>() ? "satisfied" : "excluded";
            counts[key] = counts.at(key).get<int>() + 1;
        }
        routing["conditionCounts"] = counts;
        if (selected.is_object() && selected.contains("primary_clause") && selected["primary_clause"].is_string()) {
            auto id = selected["primary_clause"].get<std::string>();
            routing["selectedCondition"] = clauseChecks.contains(id) ? clauseChecks.at(id) : Json(nullptr);
        }
    }
    std::string reasoning = reason;
    if (selected.is_object() && selected.contains("evidence_quote") && selected["evidence_quote"].is_string()) {
        auto quote = selected["evidence_quote"].get<std::string>();
        if (!quote.empty() && (input.description.find(quote) != std::string::npos || recognized.find(quote) != std::string::npos))
            reasoning += " 材料引文：" + quote;
    }
    Json result = {{"schemaVersion", 2}, {"assessmentType", "injury"}, {"standard", standard.document.at("standard")},
                   {"status", status}, {"grade", grade ? selected["grade"] : Json(nullptr)},
                   {"summary", reason}, {"reasoning", reasoning}, {"facts", facts}, {"factAudit", evidence.audit},
                   {"references", refs}, {"conflicts", evidence.conflicts}, {"requiresReview", !grade},
                   {"recognizedText", recognized}, {"missingMaterials", Json::array()}, {"nextSteps", Json::array()},
                   {"createdAt", timestamp(std::time(nullptr), "%Y-%m-%dT%H:%M:%SZ")}, {"requestId", id},
                   {"model", model.info.text}, {"warnings", Json::array({"原子小项为待审核草稿，结果须经专业人员复核。"})},
                   {"routing", routing}};
    result["standard"].erase("sourceSha256"); result["standard"].erase("noticeUrl");
    return result;
}
} // namespace appraisal
