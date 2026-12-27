#pragma once

#include <array>
#include <chrono>
#include <functional>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace appraisal {
using Json = nlohmann::json;
using OrderedJson = nlohmann::ordered_json;
using Strings = std::vector<std::string>;
using Clock = std::chrono::steady_clock;

struct Error : std::runtime_error {
    Error(int status, std::string code, const std::string& message)
        : std::runtime_error(message), status(status), code(std::move(code)) {}
    int status;
    std::string code;
};

std::string sha256(const std::string& data);
std::string timestamp(std::time_t when, const char* format);
std::time_t utc_mktime(std::tm* value);
std::string trimInput(const std::string& text);
std::string normalize(const std::string& text);
std::string clinicalSourceText(const std::string& text);
int length16(const std::string& text);
Strings chunks(const std::string& text, int limit);
std::string slice16(const std::string& text, int start, int end);
std::string firstChars(const std::string& text, int limit);
bool contains(const std::string& text, const std::string& term);
bool hasAny(const std::string& text, std::initializer_list<const char*> words);
void appendUnique(Strings& list, const std::string& value);
std::string join(const Strings& parts, const std::string& separator);
struct Match {
    Strings group;
    int start, end;
}; // offsets in UTF-16
std::vector<Match> matches(const std::string& text, const std::string& pattern, int limit = 0);

Match quotedClause(const std::string& source, const Match& quote);
Match firstQuotedClause(const std::string& source, const std::string& phrase);

struct Input {
    std::string type, description, date, treatment;
    Json images;
    bool force, excludedAppraisalText = false;
};
Input parseInput(Json request);

struct Fact;
struct Catalog {
    explicit Catalog(const std::string& type);
    // Keep the original order for serialized prompts and the rule-set fingerprint.
    OrderedJson sourceDocument;
    Json document;
    struct FieldIndex {
        std::map<std::string, std::vector<std::pair<size_t, unsigned>>> postings;
        std::vector<size_t> lengths;
        double averageLength = 0;
    };
    std::array<FieldIndex, 2> fields;
    std::map<std::string, std::vector<size_t>> conditionFields;
    std::vector<std::string> conditionTexts;
    std::set<std::string> literalFindings;
    std::map<std::string, std::set<size_t>> measurementAnchors;
    std::map<std::string, size_t> clauseIndices;
    // Paths into the loaded condition tree, in the same order as condition IDs.
    std::map<std::string, std::vector<std::vector<size_t>>> conditionLeafPaths;
    const Json* findClause(const std::string& id) const;
    std::vector<const Json*> conditionLeaves(const std::string& id) const;
    std::vector<size_t> search(const std::string& text, size_t limit, const std::vector<Fact>& facts = {},
                               bool includeRuleMatches = true) const;
    std::vector<size_t> searchEvidence(const std::string& text, size_t limit, const std::vector<Fact>& facts) const;
    std::vector<size_t> structuredCandidates(const std::vector<Fact>& facts) const;
    std::string hints(const std::vector<size_t>& candidates) const;
};
const Catalog& catalog(const std::string& type);
bool literalAliasComplete(const Json& condition, const std::string& alias);
std::optional<std::pair<std::string, std::string>> explicitInjurySite(const std::string& finding);
const std::string& rulesVersion();
std::set<std::string> logicFields(const Json& node);

struct Source {
    std::string id, text;
};
struct Passage {
    std::string source, text, event;
    int start;
    bool current;
    int priorHistoryStart = -1;
    std::string id() const { return source + "@" + std::to_string(start); }
};
struct Material {
    std::vector<Passage> passages;
    std::map<std::string, std::string> datedEvents;
    std::set<std::string> unresolvedLimbSources;
    std::map<int, std::string> eventStarts;
    std::string selectedEvent, reviewReason;
    Material(const std::vector<Source>& sources, const std::string& date);
    bool inScope(const Passage& passage) const;
};
enum class FactOrigin { Parser, Model };
struct Fact {
    std::string id, field, evidence, source, event, certainty;
    Json value, refs;
    bool eligible;
    // Only values independently read from the material enter numeric predicates.
    std::optional<double> number;
    std::string unit, side;
    Strings parents, sourceFactIds;
    std::string assertedCertainty;
    int measurementAt = -1;
    std::string aggregateRegion;
    Json regionEvidence;
    FactOrigin origin = FactOrigin::Parser;
    bool eventFromExtraction = false;
    Strings unpositionedQuotes;
    Json attributes = Json::object();
    std::string injuryEntity = {};
    Json dimensions() const;
    Json json() const;
};
Json modelFact(const Fact& fact, const Strings& passageIds, bool exactPassage = false);
struct Evidence {
    std::vector<Fact> facts;
    Json audit = Json::array(), conflicts = Json::array();
    Strings missing, reviewReasons, warnings;
    bool factLimitExceeded = false;
};
void resolveSourceReferences(Evidence& evidence, const std::vector<Source>& sources);
std::optional<Evidence> filterQuotedEvidence(const Evidence& extracted, const std::vector<Source>& sources);
void mergeClinicalFindings(Evidence& evidence);
const std::vector<Strings>& injuryTypeGroups();
Strings coordinatedFractureFindings(const std::string& text);
void linkSourceEvents(Evidence& evidence, const Material& material, const Source& source);
struct WoundReading {
    int position, start;
    double value;
    std::string evidence;
};
std::vector<WoundReading> woundReadings(const std::string& text);
struct WoundTotal {
    std::string evidence, event, region;
    Strings parents;
    double value;
    int start;
};
std::vector<WoundTotal> woundTotals(const Source& source, const std::vector<Fact>& facts);
bool woundMatchesPredicate(const Fact& fact, const Json& groups);
bool scalpParentsSupportTotal(const Fact& total, const std::vector<Fact>& facts);
bool facialParentsSupportTotal(const Fact& total, const std::vector<Fact>& facts);
bool woundSupportsFinding(const Fact& fact, const std::string& finding);
OrderedJson extractedFact(const Fact& fact);
std::string factsDigest(const Evidence& evidence);
void finalizeEvidence(Evidence& evidence);
std::string recordSemanticQuote(Evidence& evidence, const Material& material, const std::string& quote,
                                const std::string& passageId = "", std::string* failureReason = nullptr,
                                bool functionalAbsence = false, bool verifiedExclusion = false);
std::string recordVerifiedMeasurement(Evidence& evidence, const Passage& passage, const Json& predicate,
                                      const std::string& quote, double value, const std::string& parent);
bool linkedFactForPassage(const Evidence& evidence, const std::string& factId, const std::string& passageId,
                          const std::string& quote);
Evidence verify(const Material& material, const std::vector<Source>& sources, const Json& extractions, bool compact,
                const Catalog* literalCatalog = nullptr);

struct Decision {
    Json refs = Json::array();
    Json diagnostics = Json::object();
    Json grade = nullptr;
    std::string status = "insufficient";
    Strings pending, reviewClauses, missing, warnings;
};
Decision evaluate(const Catalog& standard, const Material& material, const Evidence& evidence, const Input& input,
                  const Json& review = nullptr);
std::optional<bool> checkClause(const Catalog& standard, const std::string& id, const Material& material,
                                const Evidence& evidence);
Json checkClauses(const Catalog& standard, const Strings& ids, const Material& material, const Evidence& evidence);
Json modelCandidates(const Catalog& standard, const Material& material, const Evidence& evidence,
                     const std::string& text, Strings& ids);
Json evidenceCandidates(const Catalog& standard, const Material& material, const Evidence& evidence, Strings& ids,
                        Json* stages = nullptr, Json* deferred = nullptr);
Json selectUnresolvedChecks(const Json& candidates, const std::string& id, const Json& checks,
                            const Material& material, const Evidence& evidence);
Json comparisonFactKey(const Fact& fact);
bool allProofPathsDisputed(const Evidence& current, const Evidence& saved, Json& reference);
Json reusableConditionChecks(const Catalog& standard, const std::string& sourceId,
                             const std::string& targetId, const Json& checks);
Decision confirmModelClause(const Catalog& standard, const Material& material, Evidence& evidence,
                            const std::string& id, const Json& checks, bool evidenceDriven = false);
bool confirmExclusions(const Material& material, const Json& candidates, const Json& checks, const Evidence* evidence,
                       bool globalCoverage = false, Json* validation = nullptr, Strings* proofQuotes = nullptr);
bool gradeSelectionConsistent(const Strings& order, const std::string& selected, const Strings& validated);
bool clauseEvidenceSiteCompatible(const std::string& clause, const std::string& quote);
bool medicalPendingSupport(const Json& candidate, const Json& validation, const Json& checks,
                           const Material& material, const Evidence& evidence);
bool unresolvedGradeProposal(const Json& validation, bool emptyPrimary);
Json sourceExclusionCandidates(const Catalog& standard, const Material& material, const Evidence& evidence);
Json exclusionScope(const Json& candidates, const Json& checks, const Evidence* evidence = nullptr,
                    const Material* material = nullptr);

struct Config {
    std::string host, upstream, textModel, visionModel;
    int port, timeoutMs, chunkChars, maxTokens;
    static Config load();
};
struct ModelInfo {
    std::string text, vision;
    std::optional<bool> visionAvailable;
};
void checkDeadline(Clock::time_point deadline);
ModelInfo discover(const Config& config, const std::function<bool()>& cancelled,
                   Clock::time_point deadline = Clock::time_point::max());
enum class Stage { Transcribe, Extract, Review, Reference };
struct Model {
    const Config& config;
    ModelInfo info;
    Clock::time_point deadline;
    std::function<bool()> cancelled;
    mutable std::array<size_t, 4> calls{};
    mutable size_t promptTokens = 0, completionTokens = 0;
    mutable double inferenceMs = 0;
    Json metrics() const {
        return {{"calls", calls}, {"promptTokens", promptTokens}, {"completionTokens", completionTokens},
                {"inferenceMs", inferenceMs}};
    }
    size_t tokenCount(const std::string& text) const;
    Json complete(Stage stage, const std::string& system, const OrderedJson& user,
                  const Strings& allowedClauses = {}, const Strings& allowedGrades = {},
                  bool structuredAssessment = false) const;
};
Json assess(const Input& input, const Catalog& standard, const Model& model, const std::string& requestId);
std::optional<Json> assessT7b(const Input& input, const Model& model, const std::string& requestId,
                              const std::string& recognized, const std::vector<Source>& sources);
Json envelope(const Json& result);
} // namespace appraisal
