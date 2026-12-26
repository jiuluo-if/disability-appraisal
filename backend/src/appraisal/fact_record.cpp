#include "appraisal.hpp"
#include <algorithm>
#include <cmath>
#include <unicode/coll.h>
#include <memory>

namespace appraisal {
namespace {
std::string finding(const Fact& fact, const std::string& certainty) {
    static const std::map<std::string, std::string> labels = {
        {"anatomical_site", "解剖部位"},
        {"injury_site", "受伤部位"},
        {"injury_cause", "致伤机制"},
        {"injury_date", "受伤时间"},
        {"age_at_injury_years", "受伤时年龄（周岁）"},
        {"age_at_assessment_years", "评残/鉴定时年龄（周岁）"},
        {"injury_type", "损伤类型"},
        {"laterality", "侧别"},
        {"fractured_rib_numbers", "骨折肋骨序号"},
        {"fractured_rib_count", "骨折肋骨根数"},
        {"fracture_site_count", "骨折处数"},
        {"symptom", "症状"},
        {"contusion_tbsa_percent", "挫伤占体表面积比例（百分比）"},
        {"burn_tbsa_ii_plus_percent", "II度以上烧烫伤体表面积比例（百分比）"},
        {"burn_tbsa_deep_ii_plus_percent", "深II度以上烧烫伤体表面积比例（百分比）"},
        {"burn_tbsa_iii_percent", "III度烧烫伤体表面积比例（百分比）"},
        {"burn_area_face_first_degree_cm2", "面部I度烧烫伤面积（平方厘米）"},
        {"burn_area_neck_first_degree_cm2", "颈部I度烧烫伤面积（平方厘米）"},
        {"burn_area_neck_superficial_second_degree_cm2", "颈部浅II度烧烫伤面积（平方厘米）"},
        {"burn_area_body_first_degree_cm2", "体表I度烧烫伤面积（平方厘米）"},
        {"burn_area_body_superficial_second_degree_cm2", "体表浅II度烧烫伤面积（平方厘米）"},
        {"scalp_defect_area_cm2", "头皮皮肤缺损面积（平方厘米）"},
        {"skull_defect_area_cm2", "颅骨缺损面积（平方厘米）"},
        {"organ_hematoma_diameter_cm", "肝脾实质内血肿直径（厘米）"},
        {"scalp_avulsion_area_cm2", "头皮撕脱伤面积（平方厘米）"},
        {"skin_avulsion_area_cm2", "皮肤撕脱伤面积（平方厘米）"},
        {"skin_defect_area_cm2", "皮肤缺损面积（平方厘米）"},
        {"skin_abrasion_area_cm2", "皮肤擦伤面积（平方厘米）"},
        {"skin_contusion_area_cm2", "皮肤挫伤面积（平方厘米）"},
        {"scalp_abrasion_area_cm2", "头皮擦伤面积（平方厘米）"},
        {"diagnosis", "诊断"},
        {"imaging_finding", "影像检查结果"},
        {"treatment", "治疗情况"},
        {"clinical_finding", "临床事实"},
        {"gcs_score", "GCS评分"},
        {"orbital_enophthalmos_cm", "眼球内陷深度（厘米）"},
        {"limb_length_difference_cm", "双侧肢体长度差（厘米）"},
        {"bone_shortening_cm", "骨折缩短长度（厘米）"},
        {"bone_angulation_degrees", "骨折成角度数（度）"},
        {"joint_function_loss_percent", "具名关节功能丧失比例（百分比）"},
        {"functional_impairment", "功能情况"},
        {"prior_injury", "既往损伤"},
        {"wound_length_cm", "创口或瘢痕长度（厘米）"},
        {"aggregate_wound_length_cm", "多处创口累计长度（厘米）"},
        {"facial_scar_width_cm", "面部条状瘢痕宽度（厘米）"},
        {"aggregate_facial_scar_length_cm", "面部条状瘢痕累计长度（厘米）"},
        {"facial_center_scar_length_cm", "面部中心区条状瘢痕长度（厘米）"},
        {"surface_scar_area_cm2", "瘢痕单块面积（平方厘米）"},
        {"aggregate_surface_scar_area_cm2", "瘢痕累计面积（平方厘米）"},
        {"dental_loss_count", "牙齿缺失或折断数"},
        {"lip_wound_length_cm", "唇部创口或瘢痕长度（厘米）"},
        {"lip_through_wound_length_cm", "唇部贯通创相关皮肤长度（厘米）"},
        {"scoped_tooth_loss_count", "可核对牙齿脱落数量的原文"},
        {"scoped_tooth_fracture_count", "可核对牙折数量的原文"},
        {"scoped_pelvic_fracture_count", "可核对骨盆骨折处数的原文"},
        {"scoped_vertebral_body_fracture_count", "可核对椎体骨折节位的原文"},
        {"scoped_vertebral_process_fracture_count", "可核对横突、棘突或椎弓骨折处数的原文"},
        {"scoped_pleural_lung_collapse_percent", "可核对胸部损伤与肺萎陷比例的原文"},
        {"scoped_abdominal_bleeding_surgery", "可核对腹部损伤与手术关系的原文"},
        {"cross_region_wound_ratio", "头面部跨部位创口系数和"},
        {"ear_scalp_wound_ratio", "同一耳廓/头皮创口系数和"},
        {"auricle_defect_ratio", "耳廓缺损面积占对侧耳面积比例"},
        {"facial_skin_abnormality_area_cm2", "面部色素异常/沉着或细小瘢痕面积（平方厘米）"},
        {"facial_skin_abnormality_area_percent", "面部瘢痕或色素异常占面部面积比例（百分比）"},
    };
    const auto label =
        labels.find(fact.field == "aggregate_wound_length_cm" && certainty == "derived" && fact.parents.size() < 2
                        ? "wound_length_cm"
                        : fact.field);
    auto display = [](const Json& value) {
        if (value.is_string())
            return value.get<std::string>();
        if (value.is_number_float()) {
            auto number = value.dump();
            if (number.size() >= 2 && number.compare(number.size() - 2, 2, ".0") == 0)
                number.resize(number.size() - 2);
            return number;
        }
        return value.is_null() ? std::string{} : value.dump();
    };
    Strings parts;
    if (fact.value.is_array()) {
        for (const auto& item : fact.value)
            parts.push_back(display(item));
    } else
        parts.push_back(display(fact.value));
    const char* qualifier = certainty == "uncertain"    ? "（疑似/待核实）"
                            : certainty == "excluded"   ? "（已排除）"
                            : certainty == "conflicted" ? "（存在冲突）"
                                                        : "";
    return firstChars((label == labels.end() ? "其他事实" : label->second) + std::string("：") + join(parts, "、") +
                          qualifier,
                      1000);
}

bool contradictory(const Fact& a, const Fact& b) {
    static const std::set<std::string> checked = {
        "injury_type",         "diagnosis",           "anatomical_site", "fractured_rib_numbers",
        "fractured_rib_count", "fracture_site_count", "laterality"};
    if (a.field != b.field || !checked.count(a.field) || (!a.event.empty() && !b.event.empty() && a.event != b.event))
        return false;
    auto side = [](const std::string& s) {
        bool left = contains(s, "左"), right = contains(s, "右");
        return left == right ? 0 : left ? -1 : 1;
    };
    if (side(a.evidence) * side(b.evidence) < 0)
        return false;
    // Separate injuries within one extraction batch can each have their own
    // count. Aggregate readings still share the event-wide scope.
    if ((a.field == "fractured_rib_count" || a.field == "fracture_site_count") &&
        a.aggregateRegion.empty() && b.aggregateRegion.empty() && a.parents.size() <= 1 && b.parents.size() <= 1 &&
        !a.injuryEntity.empty() && !b.injuryEntity.empty() && a.injuryEntity != b.injuryEntity) {
        const auto x = a.injuryEntity.rfind(':'), y = b.injuryEntity.rfind(':');
        if (x != std::string::npos && y != std::string::npos &&
            a.injuryEntity.substr(0, x) == b.injuryEntity.substr(0, y)) return false;
    }
    if (a.value == b.value)
        return (a.certainty == "excluded" && (b.eligible || b.certainty == "uncertain")) ||
               (b.certainty == "excluded" && (a.eligible || a.certainty == "uncertain"));
    if (a.field == "injury_type" && ((a.value == "fracture" && b.value == "rib_fracture") ||
                                     (b.value == "fracture" && a.value == "rib_fracture"))) {
        const auto& generic = a.value == "fracture" ? a : b;
        if (!hasAny(generic.evidence, {"颅骨", "锁骨", "肱骨", "桡骨", "尺骨", "前臂", "股骨", "胫骨", "腓骨", "跟骨",
                                       "踝", "肩胛", "鼻骨", "椎骨", "髌骨"}) &&
            ((a.certainty == "uncertain" && b.certainty == "excluded") ||
             (a.certainty == "excluded" && b.certainty == "uncertain")))
            return true;
    }
    return (a.field == "fractured_rib_count" || a.field == "fracture_site_count") && a.evidence != b.evidence &&
           hasAny(a.evidence, {"报告", "病历", "复查", "检查"}) &&
           hasAny(b.evidence, {"报告", "病历", "复查", "检查"});
}
} // namespace

Json Fact::dimensions() const {
    Json result = {{"assertion", certainty},
                   {"provenance", {{"sourceId", source}, {"references", refs}}}};
    if (!event.empty() && event.front() != 'U')
        result["temporal"]["eventId"] = event;
    if (!side.empty())
        result["anatomy"]["side"] = side;
    if (field == "anatomical_site")
        result["anatomy"]["site"] = value;
    if (field == "diagnosis" || field == "injury_type" || field == "imaging_finding" || field == "clinical_finding")
        result["injury"]["finding"] = value;
    if (field == "functional_impairment")
        result["function"]["finding"] = value;
    if (number) {
        result["magnitude"]["value"] = *number;
        if (!unit.empty())
            result["magnitude"]["unit"] = unit;
    }
    if (field == "injury_date" || field == "age_at_injury_years" || field == "age_at_assessment_years" ||
        field == "treatment")
        result["temporal"]["record"] = value;
    for (const auto& item : attributes.items())
        result[item.key()]["quote"] = item.value();
    return result;
}

Json modelFact(const Fact& fact, const Strings& passageIds, bool exactPassage) {
    Json result = {{"id", fact.id}, {"field", fact.field}};
    if (passageIds.empty())
        result["evidence"] = fact.evidence;
    else
        result["passageIds"] = passageIds;
    if (!fact.injuryEntity.empty())
        result["injuryId"] = fact.injuryEntity;

    auto dimensions = fact.dimensions();
    dimensions.erase("provenance");
    if (dimensions.at("assertion") != "reported")
        result["assertion"] = dimensions.at("assertion");
    dimensions.erase("assertion");
    auto moveAttribute = [&](const char* group, const char* key, const char* target) {
        if (!dimensions.contains(group) || !dimensions.at(group).is_object() ||
            !dimensions.at(group).contains(key))
            return;
        const auto value = dimensions.at(group).at(key);
        if (result.contains(target) && result.at(target) != value)
            return;
        const bool quotedFinding = std::string(key) == "finding" && value == fact.evidence &&
            (result.contains("evidence") || (exactPassage && passageIds.size() == 1));
        if (!quotedFinding)
            result[target] = value;
        dimensions[group].erase(key);
        if (dimensions.at(group).empty())
            dimensions.erase(group);
    };
    moveAttribute("anatomy", "site", "site");
    moveAttribute("anatomy", "side", "side");
    moveAttribute("injury", "finding", "finding");
    moveAttribute("function", "finding", "finding");
    moveAttribute("magnitude", "value", "number");
    moveAttribute("magnitude", "unit", "unit");
    moveAttribute("temporal", "eventId", "eventId");
    moveAttribute("temporal", "record", "record");
    // A whole-passage quotation is already present in sourcePassages.
    // Keep narrower quotations when the passage contains other findings.
    if (!passageIds.empty() && !exactPassage && (!result.contains("finding") || result.at("finding") != fact.evidence))
        result["quote"] = fact.evidence;
    if (!dimensions.empty())
        result["attributes"] = std::move(dimensions);
    return result;
}

Json Fact::json() const {
    bool image = source != "description";
    // For a scoped field the public fact attests to the quotation. Its clinical polarity is evaluated by the rule.
    const bool scoped = field.rfind("scoped_", 0) == 0;
    const std::string quotedCertainty = scoped ? "reported" : certainty;
    Json result = {{"id", id},
                   {"field", field},
                   {"value", value},
                   {"certainty", quotedCertainty},
                   {"source", image ? "image" : "description"},
                   {"sourceRefs", refs},
                   {"evidence", evidence},
                   {"dimensions", dimensions()},
                   {"finding", finding(*this, quotedCertainty)},
                   {"verification", image ? "image_pending" : "quoted"}};
    if (!event.empty())
        result["eventId"] = event.front() == 'U' ? Json(nullptr) : Json(event);
    if (!injuryEntity.empty())
        result["injuryId"] = injuryEntity;
    if (!parents.empty())
        result["derivedFrom"] = parents;
    if (!sourceFactIds.empty())
        result["sourceFactIds"] = sourceFactIds;
    if (!assertedCertainty.empty())
        result["assertedCertainty"] = assertedCertainty;
    return result;
}

namespace {
using Ordered = nlohmann::ordered_json;
// JSON.stringify emits integers without a decimal point, including measurements parsed as doubles.
Ordered snapshotValue(const Json& value) {
    if (value.is_array()) {
        auto array = Ordered::array();
        for (const auto& item : value)
            array.push_back(snapshotValue(item));
        return array;
    }
    if (value.is_number_float()) {
        auto n = value.get<double>();
        if (std::abs(n) <= 9007199254740991. && n == std::trunc(n))
            return static_cast<int64_t>(n);
    }
    return Ordered(value);
}

Ordered inOrder(const Json& source, std::initializer_list<const char*> keys) {
    auto object = Ordered::object();
    for (auto key : keys)
        if (source.contains(key))
            object[key] = snapshotValue(source[key]);
    return object;
}

} // namespace

OrderedJson extractedFact(const Fact& fact) {
    const auto fields = fact.json();
    auto result = Ordered::object();
    if (fact.origin == FactOrigin::Model && fact.eventFromExtraction)
        result["eventId"] = fact.event;
    result.update(inOrder(fields, {"field", "value", "certainty"}));
    auto refs = Ordered::array();
    for (const auto& quote : fact.unpositionedQuotes)
        refs.push_back({{"source", fields["source"]}, {"sourceId", fact.source}, {"evidence", normalize(quote)}});
    for (const auto& ref : fact.refs) {
        auto entry = inOrder(ref, {"source", "sourceId", "evidence", "normalizedStart", "normalizedEnd"});
        if (ref.contains("positions")) {
            auto positions = Ordered::array();
            for (const auto& pos : ref["positions"])
                positions.push_back(inOrder(pos, {"normalizedStart", "normalizedEnd"}));
            entry["positions"] = std::move(positions);
            if (ref.contains("positionsComplete"))
                entry["positionsComplete"] = ref.at("positionsComplete").get<bool>();
        }
        refs.push_back(std::move(entry));
    }
    // Proposed and parser-generated records are constructed in a different order in the extraction contract.
    if (fact.origin == FactOrigin::Model)
        result["sourceRefs"] = refs;
    result["source"] = fields["source"];
    result["evidence"] = fact.evidence;
    if (fact.field == "fractured_rib_count" && fact.parents.size() > 1)
        result["eventId"] = fact.event;
    if (fact.origin == FactOrigin::Parser)
        result["sourceRefs"] = std::move(refs);
    if (fact.unit == "cross_region")
        result["crossRegionTotal"] = true;
    if (!fact.regionEvidence.is_null())
        result["regionEvidence"] = inOrder(fact.regionEvidence, {"site", "sites", "injuryType"});
    if (!fact.aggregateRegion.empty() && fact.aggregateRegion != "scalp")
        result["aggregateRegion"] = fact.aggregateRegion;
    if (fact.eventFromExtraction)
        result["eventId"] = fact.event;
    result["finding"] = fields["finding"];
    // Merged rib counts acquire their parent-backed verification when the result is published.
    if (fact.field != "fractured_rib_count" || fact.parents.size() <= 1)
        result["verification"] = "quoted";
    if (!fact.event.empty())
        result["eventId"] = fact.event;
    result["id"] = fact.id;
    if (!fact.injuryEntity.empty())
        result["injuryId"] = fact.injuryEntity;
    for (auto key : {"derivedFrom", "assertedCertainty", "sourceFactIds"})
        if (fields.contains(key))
            result[key] = fields[key];
    return result;
}

std::string factsDigest(const Evidence& evidence) {
    auto facts = Ordered::array(), audit = Ordered::array(), conflicts = Ordered::array();
    std::set<std::string> seen;
    for (const auto& f : evidence.facts)
        if (seen.insert(f.id).second)
            facts.push_back(extractedFact(f));
    for (const auto& entry : evidence.audit)
        audit.push_back(inOrder(entry, {"rawFactId", "proposedField", "field", "proposedValue", "certainty", "source",
                                        "evidence", "status", "reasonCode", "normalizedFactIds", "gradeEligible"}));
    for (const auto& conflict : evidence.conflicts)
        conflicts.push_back(inOrder(conflict, {"factIds", "reason"}));
    Strings reasons;
    if (!conflicts.empty())
        reasons.emplace_back("fact_conflict");
    if (evidence.factLimitExceeded)
        reasons.emplace_back("fact_limit_exceeded");
    Ordered record = {{"facts", std::move(facts)},         {"factAudit", std::move(audit)},
                      {"conflicts", std::move(conflicts)}, {"requiresReview", !reasons.empty()},
                      {"reviewReasons", reasons},          {"missingMaterials", evidence.missing}};
    return sha256(record.dump());
}

void finalizeEvidence(Evidence& out) {
    auto& facts = out.facts;
    // Exact duplicates do not consume the safety limit. Keep distinct
    // injuries, readings, sources and proof parents separate.
    std::map<std::string, size_t> unique;
    std::map<std::string, std::string> aliases;
    std::vector<Fact> retained;
    retained.reserve(facts.size());
    for (auto& f : facts) {
        const auto key = Json::array({f.field, f.value, f.evidence, f.source, f.event, f.certainty, f.refs,
            f.eligible, f.number ? Json(*f.number) : Json(nullptr), f.unit, f.side, f.parents,
            f.assertedCertainty, f.measurementAt, f.aggregateRegion, f.regionEvidence, static_cast<int>(f.origin),
            f.eventFromExtraction, f.unpositionedQuotes, f.attributes, f.injuryEntity}).dump();
        auto [entry, inserted] = unique.emplace(key, retained.size());
        if (inserted) retained.push_back(std::move(f));
        else {
            auto& existing = retained[entry->second];
            aliases[f.id] = existing.id;
            for (const auto& id : f.sourceFactIds) appendUnique(existing.sourceFactIds, id);
        }
    }
    facts = std::move(retained);
    if (facts.size() > 200) {
        out.factLimitExceeded = true;
        facts.resize(200);
        appendUnique(out.reviewReasons, "事实数量超过单次安全处理上限，请分段提交并核对。");
    }
    std::map<std::string, std::string> keys, finalIds;
    for (const auto& f : facts) {
        const bool scoped = f.field.rfind("scoped_", 0) == 0;
        keys[f.id] = Json::array({f.field, f.value, scoped ? "reported" : f.certainty, f.source, f.evidence, f.event,
                                  scoped ? "" : f.side, f.refs})
                         .dump();
    }
    UErrorCode status = U_ZERO_ERROR;
    std::unique_ptr<icu::Collator> order(icu::Collator::createInstance(icu::Locale::getEnglish(), status));
    std::stable_sort(facts.begin(), facts.end(), [&](const Fact& a, const Fact& b) {
        if (U_FAILURE(status) || !order)
            return keys.at(a.id) < keys.at(b.id);
        return order->compareUTF8(keys.at(a.id), keys.at(b.id), status) == UCOL_LESS;
    });
    std::map<std::string, std::string> quotedIds;
    std::map<std::string, const Fact*> byId;
    for (auto& f : facts) {
        auto id = "F" + std::to_string(byId.size() + 1);
        // One quoted sentence can contain several side-specific readings for the same condition.
        if (f.field.rfind("scoped_", 0) == 0)
            id = quotedIds.emplace(keys.at(f.id), id).first->second;
        finalIds[f.id] = id;
        f.id = id;
        byId.emplace(id, &f);
    }
    for (const auto& [alias, original] : aliases)
        if (auto found = finalIds.find(original); found != finalIds.end()) finalIds[alias] = found->second;
    auto remap = [&](const Strings& old) {
        Strings ids;
        for (const auto& item : old)
            if (auto it = finalIds.find(item); it != finalIds.end())
                appendUnique(ids, it->second);
        return ids;
    };
    for (auto& f : facts)
        f.parents = remap(f.parents);
    for (auto& entry : out.audit) {
        auto ids = remap(entry["normalizedFactIds"].get<Strings>());
        std::sort(ids.begin(), ids.end(), [](const std::string& a, const std::string& b) {
            return std::stoul(a.substr(1)) < std::stoul(b.substr(1));
        });
        entry["normalizedFactIds"] = ids;
    }
    // Merge overlapping pairs before changing any certainty, so report order cannot affect the result.
    std::vector<std::set<std::string>> groups;
    auto merge = [&](const Strings& ids) {
        std::set<std::string> group(ids.begin(), ids.end());
        for (auto it = groups.begin(); it != groups.end();) {
            if (std::any_of(it->begin(), it->end(), [&](const std::string& id) { return group.count(id); })) {
                group.insert(it->begin(), it->end());
                it = groups.erase(it);
            } else
                ++it;
        }
        if (group.size() >= 2)
            groups.push_back(std::move(group));
    };
    for (const auto& proposed : out.conflicts) {
        auto ids = remap(proposed["factIds"].get<Strings>());
        for (size_t i = 0; i < ids.size(); ++i)
            for (size_t j = i + 1; j < ids.size(); ++j)
                if (contradictory(*byId.at(ids[i]), *byId.at(ids[j])))
                    merge({ids[i], ids[j]});
    }
    for (size_t i = 0; i < facts.size(); ++i)
        for (size_t j = i + 1; j < facts.size(); ++j)
            if (contradictory(facts[i], facts[j]))
                merge({facts[i].id, facts[j].id});
    out.conflicts = Json::array();
    for (const auto& group : groups) {
        Strings fields;
        for (auto& f : facts)
            if (group.count(f.id)) {
                appendUnique(fields, f.field);
                f.assertedCertainty = f.certainty;
                f.certainty = "conflicted";
                f.eligible = false;
            }
        Strings orderedIds(group.begin(), group.end());
        std::sort(orderedIds.begin(), orderedIds.end(), [](const std::string& a, const std::string& b) {
            return std::stoul(a.substr(1)) < std::stoul(b.substr(1));
        });
        out.conflicts.push_back(
            {{"factIds", orderedIds},
             {"reason", "事实字段“" + join(fields, "、") + "”存在相互矛盾的来源记载，需人工复核。"}});
    }
    if (!groups.empty())
        appendUnique(out.warnings, "存在冲突事实，已保留并按其对候选条款的影响范围复核。");
    else if (std::any_of(facts.begin(), facts.end(), [](const Fact& f) {
                 return f.field.rfind("scoped_", 0) != 0 && (f.certainty == "uncertain" || f.certainty == "unknown");
             }))
        appendUnique(out.warnings, "存在疑似或待核实事实，未作为已确认依据；请核对其是否影响评估。");
}
} // namespace appraisal
