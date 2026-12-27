#include "appraisal.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <iterator>
#include <unicode/unistr.h>

namespace appraisal {
Strings coordinatedFractureFindings(const std::string& text) {
    // A shared suffix applies only to an explicit list of anatomical sites.
    if (!contains(text, "骨折") || !hasAny(text, {"及", "和", "与", "、"})) return {};
    const std::string site = R"((?:左侧?|右侧?|双侧)?(?:上颌骨额突|鼻中隔|肱骨|桡骨|尺骨|股骨|胫骨|腓骨|锁骨|肩胛骨|鼻骨|颧骨|上颌骨|下颌骨|肋骨|掌骨|指骨|跖骨|趾骨))";
    const auto lists = matches(text, "(" + site + "(?:[、及和与]" + site + "){1,4})骨折");
    if (lists.size() != 1) return {};
    Strings findings;
    for (const auto& item : matches(lists.front().group[1], site))
        findings.push_back(item.group[0] + "骨折");
    return findings.size() >= 2 ? findings : Strings{};
}
namespace {
bool historic(const std::string& s) {
    return hasAny(s, {"既往",   "陈旧",     "旧伤",     "此前",   "上次",   "家族史", "其父",   "其母",
                      "曾患",   "标准原文", "条款原文", "假设",   "若发生", "如出现", "伤前已", "拟行",
                      "拟实施", "计划行",   "受伤前",   "伤前患", "示例",   "如果"});
}
bool uncertain(const std::string& s) {
    return hasAny(s, {"?",        "疑似",   "疑有",     "可疑",   "可能",   "考虑",     "待排",
                      "待查",     "待核",   "尚未明确", "待确认", "不排除", "不能排除", "无法排除",
                      "难以排除", "不除外", "不能除外", "未证实", "未记载", "未提及", "未注明",
                      "未提供",   "拟诊",   "是否",     "建议行"});
}
bool negative(const std::string& s) {
    return hasAny(s, {"未见", "未发现", "未显示", "未提示", "无明显", "排除", "否认", "未发生", "没有", "已否定"}) ||
           !matches(s, R"((?:^|[,:]|提示|显示|诊断|复查|查体)无(?!既往|名))", 1).empty();
}
bool reliable(const std::string& certainty) {
    return certainty == "observed" || certainty == "reported" || certainty == "derived";
}

bool otherSubject(const std::string& text) {
    for (const auto& subject :
         matches(text, "患者的?父亲|患者的?母亲|其父|其母|家属|父亲|母亲|丈夫|妻子|他人|其他人|另一个人|同事")) {
        auto after = slice16(text, subject.end, length16(text));
        auto finding = matches(
            after, "骨折|受伤|损伤|休克|诊断|影像|症状|疼痛|腰痛|头痛|胸痛|腹痛|麻木|肿胀|障碍|咳嗽|呼吸困难|瘫痪",
            1);
        if (!finding.empty() &&
            !hasAny(firstChars(after, finding[0].start), {"患者", "受检者", "伤者", "被鉴定人", "本人"}))
            return true;
    }
    return false;
}

bool restrictedScope(const std::string& text) {
    return !matches(
                text,
                R"((?:本次|此次|本项)(?:鉴定|评估)?\s*(?:(?:仅|只)(?:对|评|鉴定|评估|纳入)|不(?:予|做|作|对)?(?:评定|鉴定|评估|纳入|列入))|(?:不纳入|不列入|不用于|不作为|排除在)\s*(?:本次|此次|本项).{0,12}(?:鉴定|评估))",
                1)
                .empty();
}

std::string contextAt(const std::string& s, size_t start, size_t end) {
    auto left = start == 0 ? std::string::npos : s.rfind(',', start - 1);
    auto right = s.find(',', end);
    left = left == std::string::npos ? 0 : left + 1;
    return s.substr(left, right == std::string::npos ? right : right - left);
}

// A quoted diagnosis may be embedded in a statement about future risk.
// Check the words immediately following the finding so an unrelated risk
// elsewhere in the same sentence does not erase an established diagnosis.
bool riskQualified(const std::string& context, const std::string& finding) {
    if (contains(finding, "风险") || contains(finding, "可能性"))
        return true;
    const auto at = context.find(finding);
    if (at == std::string::npos)
        return false;
    const auto after = context.substr(at + finding.size());
    return !matches(after, R"(^(?:的|发生|形成|出现|发生的|形成的|增加的|较高的|较大的){0,3}(?:风险|可能性|倾向))", 1).empty();
}

Match sourceClause(const Passage& p, const Match& observation) { return quotedClause(p.text, observation); }

std::string canonicalField(const std::string& original) {
    std::string field;
    char previous = 0;
    for (unsigned char c : normalize(original)) {
        if (c >= 'A' && c <= 'Z') {
            if ((previous >= 'a' && previous <= 'z') || (previous >= '0' && previous <= '9'))
                field += '_';
            field += char(c + 'a' - 'A');
        } else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
            field += char(c);
        else if (!field.empty() && field.back() != '_')
            field += '_';
        previous = char(c);
    }
    if (!field.empty() && field.back() == '_')
        field.pop_back();
    if (!matches(field, R"(^(?:.*_(?:pain|symptom)|subjective_complaint|complaint|pain|symptom)$)", 1).empty())
        return "symptom";
    if (field == "injury_site")
        return "anatomical_site";
    if (field == "injury_time")
        return "injury_date";
    if (field == "affected_side" || field == "body_side")
        return "laterality";
    return field.empty() || field.front() < 'a' || field.front() > 'z' ? "other" : field;
}

std::string missingMaterial(const std::string& item) {
    static const std::pair<const char*, const char*> aliases[] = {
        {"^(?:applicable_assessment_standard_entries|assessment_standard|鉴定标准条款|可适用的伤情鉴定标准条款)",
         "可适用的鉴定标准条款"},
        {"^(?:definitive_diagnosis|diagnosis_certificate|diagnosis_proof|diagnosis_materials|diagnosis_report|明确诊断|医学诊断结果|诊断证明|诊断资料|诊断报告|诊断意见|胸部损伤诊断|临床诊断(?:报告|资料))",
         "明确诊断或复查结论"},
        {"^(?:fracture_site_count|骨折处数)(?:未在(?:原文|材料)中?明确(?:记载|说明|提供)|未明确)",
         "骨折处数未在原文中明确记载，需核实"},
        {"^(?:imaging_examination|imaging_report|影像学?检查(?:报告|资料)?|影像资料|影像学资料|影像学图像|胸部影像学?检查(?:报告|资料)?|胸部影像资料)",
         "影像检查报告"},
        {"^(?:sixth_rib_laterality|laterality|肋骨侧别|侧别)", "肋骨侧别"}};
    auto value = normalize(item);
    for (const auto& [pattern, label] : aliases)
        if (!matches(value, std::string("(?i)") + pattern, 1).empty())
            return label;
    return value;
}

std::string injuryDate(const Strings& g) {
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", std::stoi(g[1]), std::stoi(g[2]), std::stoi(g[3]));
    return buf;
}

// A report date and a dated injury are different anchors in the original assessment.
std::vector<Match> injuryAnchors(const std::string& text) {
    std::vector<Match> anchors;
    for (auto date : matches(text, R"(((?:19|20)[0-9]{2})[-/.年]([0-9]{1,2})[-/.月]([0-9]{1,2})日?)")) {
        int month = std::stoi(date.group[2]), day = std::stoi(date.group[3]);
        if (month < 1 || month > 12 || day < 1 || day > 31)
            continue;
        auto prefix = slice16(text, std::max(0, date.start - 40), date.start);
        bool explicitDate =
            !matches(
                 prefix,
                 R"((?:(?:受伤|致伤|事故(?:发生)?|外伤)(?:日期|时间)\s*(?:记载|记录)?\s*(?:为|是|:)?|(?:受伤及(?:诊疗|治疗)记录|受伤经过(?:及诊疗)?记录|损伤经过记录|受伤情况记录)\s*:)\s*$)",
                 1)
                 .empty();
        if (!explicitDate &&
            !matches(
                 prefix,
                 R"((?:住院|入院|出院|急诊|就诊|CT|MRI|X线|影像|检查|复查|手术|病历|记录|报告|诊断|治疗).{0,24}(?:日期|时间)\s*(?:记载|记录)?\s*(?:为|是|:)?\s*$)",
                 1)
                 .empty())
            continue;
        auto after = slice16(text, date.end, length16(text));
        if (!explicitDate &&
            !matches(
                 after,
                 R"(^\s*(?:(?:急诊)?(?:行|接受|实施|施行|进行|作|做|采取)(?!走|驶|车|进).{0,48}(?:术|取出|切除|清除|修补|探查|缝合|固定|复位)|(?:手术记录|手术日期|术中|术后|(?:头颅|颅脑|胸部|腹部|颈椎|胸椎|腰椎|脊柱)?(?:CT|MRI|X线|X片|DR|超声)|影像|检查|复查|入院|出院|诊断|病历|报告)))",
                 1)
                 .empty())
            continue;
        auto cues = matches(
            after,
            R"(.{0,18}?(?:因(?:车祸|交通事故|机动车事故|车辆事故)(?:后)?(?:导致|造成)?(?:受伤|致伤|外伤|摔伤|撞伤)|交通事故|事故|车祸|(?:机动车|汽车|车辆)(?:相撞|碰撞)|(?:头(?:面|颈)?部|身体)(?:受击|遭受?打击|被击打|被击中)|被(?:汽车|车辆|机动车|摩托车)?撞(?:击)?(?:后|倒地|伤)|外伤|受伤|骨折|损伤|刀伤|砍伤|刺伤|击打|击伤|打伤|摔伤|坠落伤|撞伤|压伤|烧伤|烫伤))",
            1);
        if (cues.empty() && !explicitDate)
            continue;
        if (!cues.empty()) {
            auto& cue = cues.front();
            if (hasAny(cue.group[0], {"CT", "MRI", "X线", "影像", "报告", "检查", "复查", "入院", "出院", "诊断",
                                      "病历", "手术", "法医"}) ||
                historic(contextAt(text, firstChars(text, date.start).size(),
                                   firstChars(text, date.end + cue.end).size())))
                continue;
            date.end += cue.end;
            date.group[0] = slice16(text, date.start, date.end);
        }
        anchors.push_back(std::move(date));
    }
    return anchors;
}

Json ref(const Passage& p, const std::string& evidence, int at) {
    return {{"source", p.source == "description" ? "description" : "image"},
            {"sourceId", p.source},
            {"passageId", p.id()},
            {"evidence", evidence},
            {"normalizedStart", p.start + at},
            {"normalizedEnd", p.start + at + length16(evidence)}};
}

Fact& add(Evidence& e, const Passage& p, const std::string& field, const Json& value, const std::string& quote,
          const std::string& certainty, int at, std::optional<double> number = {}, const std::string& unit = "",
          const std::string& side = "", int measurementAt = -1, FactOrigin origin = FactOrigin::Parser,
          const std::string& anatomy = "") {
    auto citation = ref(p, quote, at);
    for (auto& fact : e.facts) {
        if (fact.field != field ||
            fact.value != value || fact.evidence != quote || fact.event != p.event ||
            (fact.source == "description") != (p.source == "description") || fact.certainty != certainty ||
            fact.side != side || fact.number != number || fact.measurementAt != measurementAt)
            continue;
        if (!anatomy.empty() && (!fact.attributes.contains("anatomy") || fact.attributes.at("anatomy") != anatomy))
            continue;
        auto reference = std::find_if(fact.refs.begin(), fact.refs.end(),
                                      [&](const Json& r) { return r["sourceId"] == p.source; });
        if (reference == fact.refs.end()) {
            fact.refs.push_back(citation);
            return fact;
        }
        auto& r = *reference;
        Json pos = {{"normalizedStart", citation["normalizedStart"]}, {"normalizedEnd", citation["normalizedEnd"]}};
        if (!r.contains("positions") && r["normalizedStart"] == pos["normalizedStart"])
            return fact;
        if (!r.contains("positions")) {
            r["positions"] =
                Json::array({{{"normalizedStart", r["normalizedStart"]}, {"normalizedEnd", r["normalizedEnd"]}}});
            r.erase("normalizedStart");
            r.erase("normalizedEnd");
        }
        auto& positions = r["positions"];
        if (positions.size() >= 200) {
            r["positionsComplete"] = false;
            fact.eligible = false;
        } else if (std::find(positions.begin(), positions.end(), pos) == positions.end())
            positions.push_back(pos);
        return fact;
    }
    e.facts.push_back({"F" + std::to_string(e.facts.size() + 1),
                       field,
                       quote,
                       p.source,
                       p.event,
                       certainty,
                       value,
                       Json::array({citation}),
                       p.source == "description" && reliable(certainty),
                       number,
                       unit,
                       side,
                       {},
                       {},
                       {},
                       measurementAt,
                       {},
                       nullptr,
                       origin,
                       false,
                       {}});
    return e.facts.back();
}

// Keep the smallest clause containing the measurement. A long report can describe several body regions.
struct Observation {
    const Passage& p;
    Evidence& evidence;
    const Source& source;
    void emit(const std::string& field, const Match& m, double n, const std::string& unit,
              std::string side = "") const {
        auto pos = firstChars(p.text, m.start).size();
        auto context = contextAt(p.text, pos, pos + m.group[0].size());
        if (historic(context))
            return;
        bool corrected = hasAny(p.text, {"仍待核实", "均待核", "数值有误", "计数有误", "结果有误"});
        auto certainty = (uncertain(context) || riskQualified(context, m.group[0]) || corrected) ? "uncertain"
                         : negative(context)               ? "excluded"
                                                           : "reported";
        const bool scoped = field.rfind("scoped_", 0) == 0;
        const auto& quote = scoped ? p.text : m.group[0];
        add(evidence, p, field, scoped ? Json(quote) : Json(n), quote, certainty, scoped ? 0 : m.start, n, unit,
            side);
        if (field == "orbital_enophthalmos_cm" && n >= 0.2)
            add(evidence, p, "orbital_wall_enophthalmos", true, m.group[0], certainty, m.start);
    }
    void teeth() const;
    void fractures(bool includeLimb) const;
    void ribs() const;
    void diagnoses() const;
    void orbitalWalls() const;
    void chestAndAbdomen() const;
    void measurements(bool compact) const;
};

void Observation::teeth() const {
    if (hasAny(p.text, {"牙", "折断", "折裂", "脱落"})) {
        for (
            const auto& m : matches(
                p.text,
                R"((牙位)?\s*((?<![0-9])[1-4][1-8](?:\s*[、及和]\s*[1-4][1-8])*)\s*(号牙|牙齿|牙)?\s*(?:均|分别)?(脱落|折断|折裂|折)(?![0-9]))")) {
            if (m.group[1].empty() && m.group[3].empty())
                continue;
            std::set<std::string> teeth;
            for (const auto& tooth : matches(m.group[2], "[0-9]{2}"))
                teeth.insert(tooth.group[0]);
            emit(m.group[4] == "脱落" ? "scoped_tooth_loss_count" : "scoped_tooth_fracture_count", m, teeth.size(),
                 "枚");
        }
        for (const auto& m :
             matches(p.text, R"((牙齿脱落|牙齿脱失|牙齿折断|牙折)\s*(?:共|合计)?([0-9]{1,2})\s*(?:枚|颗)(?!以下))"))
            if (matches(firstChars(p.text, m.start),
                        R"((?:^|,|、)(?:\s|(?:查体|检查|诊断|提示|报告|明确|证实|未见|排除|考虑|疑似|CT示)[:]?)*$)",
                        1)
                    .size())
                emit(hasAny(m.group[1], {"脱落", "脱失"}) ? "scoped_tooth_loss_count" : "scoped_tooth_fracture_count",
                     m, std::stoi(m.group[2]), "枚", "total");
    }
}

void Observation::fractures(bool includeLimb) const {
    // Follow-up observations can qualify a previous diagnosis without naming a long bone again.
    if (includeLimb && length16(p.text) <= 420) {
        const std::string exam =
            R"((?:(?:左侧?|右侧?|双侧)?(?:肩|上臂|肘|前臂|腕|髋|大腿|膝|小腿|踝|足)(?:关节|部)?(?:CT|MRI|X线|X片|DR)|复查|检查|急诊|影像学?|CT|MRI|X线|X片|DR|报告|提示|显示|示)*)";
        const std::string finding =
            R"((?:(?:上述|该处|该部位|此处)?骨折(?:线|处|性质|部位|诊断)?|该处|该部位|上述诊断|此处|但|并|伴|且|有|为|尚|仍)*(?:粉碎性?骨折|撕脱性?骨折|(?:累及|波及|延伸至|涉及).{0,8}关节面|关节面(?:受累|是否受累|塌陷)|骺板(?:断裂|分离|损伤)|骨骺分离|假关节|不愈合|畸形愈合|慢性骨髓炎|(?:尚|仍|已)?(?:未证实|排除|否定|不明确)|与本次无关))";
        for (const auto& part : matches(p.text, "[^,]+")) {
            const auto& q = part.group[0];
            if ((!matches(q, R"((?:肱骨|桡骨|尺骨|股骨|胫骨|腓骨)[^,]{0,16}(?:未及|未见|未发现)(?:明显)?骨折)", 1)
                      .empty()) ||
                (!historic(q) &&
                 !matches(q, R"((?:全髋|半髋|髋关节|股骨头|人工关节)(?:关节)?(?:假体)?(?:置换|更换)|假体置换)", 1)
                      .empty()) ||
                !matches(q, "^(?:(?:后续?|复查)?报告称)?" + exam + finding, 1).empty() ||
                !matches(q, "^" + exam + "(?:未见|未发现|否认|排除|疑似|考虑)(?:明显|明确|新鲜)?骨折(?:征象|表现)?$", 1)
                     .empty()) {
                add(evidence, p, "scoped_limb_bone_fracture", p.text, p.text, "reported", 0);
                break;
            }
        }
    }
    if (includeLimb && length16(p.text) <= 420 &&
        !matches(
             p.text,
             R"((?:肱骨|桡骨|尺骨|股骨|胫骨|腓骨|胫腓骨|尺桡骨|桡尺骨|四肢长骨)[^,、]{0,16}(?:骨皮质[^,、]{0,8}(?:砍|刺)痕|(?:平台|髁上|关节内|撕脱性?|粉碎性?|开放性)骨折))",
             1)
             .empty() &&
        !historic(p.text)) {
        // The statement is reviewable even when it cannot establish an uncomplicated fracture.
        add(evidence, p, "scoped_limb_bone_fracture", p.text, p.text, "reported", 0);
    }
    if (contains(p.text, "骨折")) {
        if (includeLimb)
            for (
                const auto& m : matches(
                    p.text,
                    R"((左侧?|右侧?)?(肱骨|桡骨|尺骨|股骨|胫骨|腓骨|四肢长骨)(近端|远端|上端|下端|上段|中段|下段|外科颈|颈|粗隆间|大粗隆|粗隆|骨干|茎突|平台|髁上|关节内)?(?:新鲜|单纯性|闭合性|线性)?骨折)"))
                emit("scoped_limb_bone_fracture", m, 1, "", m.group[1].substr(0, 3) + m.group[2] + m.group[3]);
        using Locations = std::map<std::string, std::set<std::string>>;
        std::map<std::string, Locations> spine;
        for (
            const auto& m : matches(
                p.text,
                R"((颈椎|胸椎|腰椎|[CTL])\s*(?:第)?([0-9]{1,2}(?:\s*(?:[-–—~至到、及和])\s*[CTL]?[0-9]{1,2})*)\s*(左侧?|右侧?|双侧)?(椎体|横突|棘突|椎弓根|椎弓)(?:均|分别)?(?:压缩性?)?骨折)")) {
            const auto before = firstChars(p.text, m.start);
            if (matches(
                    before,
                    R"((?:^|[,、及和]|另见|同时见)\s*(?:(?:腰椎|脊柱)?(?:CT|MRI|X线|影像|复查|检查|查体)(?:检查)?(?:显示|提示|示|见)?|诊断为?|明确|证实|未见|排除|考虑|疑似|左侧?|右侧?|双侧|:|\s)*$)",
                    1)
                    .empty())
                continue;
            const std::map<std::string, char> regions = {{"颈椎", 'C'}, {"胸椎", 'T'}, {"腰椎", 'L'}};
            char region = regions.count(m.group[1]) ? regions.at(m.group[1]) : m.group[1][0];
            int hi = region == 'C' ? 7 : region == 'T' ? 12 : 5;
            std::set<int> levels;
            bool valid = true;
            int last = 0;
            for (const auto& part : matches(m.group[2], R"(([-–—~至到、及和]?)\s*([CTL]?)([0-9]+))")) {
                int n = std::stoi(part.group[3]);
                if ((!part.group[2].empty() && part.group[2][0] != region) || n < 1 || n > hi) {
                    valid = false;
                    break;
                }
                bool range = !part.group[1].empty() && !hasAny(part.group[1], {"、", "及", "和"});
                if (range && (last == 0 || n < last)) {
                    valid = false;
                    break;
                }
                for (int i = range ? last : n; i <= n; ++i)
                    levels.insert(i);
                last = n;
            }
            if (!valid)
                continue;
            auto& sites = spine[m.group[4] == "椎体" ? "scoped_vertebral_body_fracture_count"
                                                     : "scoped_vertebral_process_fracture_count"];
            for (int n : levels) {
                auto& sides = sites[region + std::to_string(n) + m.group[4]];
                if (m.group[4] == "横突" || m.group[4] == "椎弓" || m.group[4] == "椎弓根") {
                    if (hasAny(m.group[3], {"左", "双"}))
                        sides.insert("左");
                    if (hasAny(m.group[3], {"右", "双"}))
                        sides.insert("右");
                }
            }
        }
        for (const auto& [field, sites] : spine) {
            int count = 0;
            for (const auto& site : sites)
                count += std::max<size_t>(1, site.second.size());
            emit(field, {{p.text}, 0, length16(p.text)}, count,
                 field == "scoped_vertebral_body_fracture_count" ? "节" : "处");
        }
        for (const auto& m : matches(p.text, R"(骨盆(?:共|合计|见|有)?([0-9]{1,2})处(?:以上)?骨折)"))
            emit("scoped_pelvic_fracture_count", m, std::stoi(m.group[1]), "处");
        std::set<std::string> pelvis;
        for (const auto& m :
             matches(p.text, R"((左侧?|右侧?|双侧)(耻骨上支|耻骨下支|髂骨翼)(?:均)?(?:粉碎性)?骨折)")) {
            if (m.group[1] != "右" && m.group[1] != "右侧")
                pelvis.insert("左" + m.group[2]);
            if (m.group[1] != "左" && m.group[1] != "左侧")
                pelvis.insert("右" + m.group[2]);
        }
        if (!pelvis.empty())
            emit("scoped_pelvic_fracture_count", {{p.text}, 0, length16(p.text)}, pelvis.size(), "处");
    }
}

int countToken(const std::string& text) {
    if (text.empty())
        return 0;
    if (text.front() >= '0' && text.front() <= '9')
        return text.size() < 9 ? std::stoi(text) : 0;
    static const Strings digits = {"零", "一", "二", "三", "四", "五", "六", "七", "八", "九"};
    int total = 0, digit = 0;
    for (const auto& c : matches(text, ".")) {
        auto it = std::find(digits.begin(), digits.end(), c.group[0]);
        if (it != digits.end())
            digit = static_cast<int>(it - digits.begin());
        else if (c.group[0] == "两")
            digit = 2;
        else if (c.group[0] == "十" || c.group[0] == "百") {
            total += std::max(digit, 1) * (c.group[0] == "十" ? 10 : 100);
            digit = 0;
        }
    }
    return total + digit;
}

std::string ribCertainty(const std::string& context) {
    if (otherSubject(context) ||
        !matches(context, R"(若(?!干)|如果|假如|倘若|一旦|假设|如有|如出现|如发生|必要时)", 1).empty() ||
        (!matches(context, R"((?:建议|推荐|需要|拟|计划|应当|应).{0,24}(?:复查|检查|重建|排除))", 1).empty() &&
         !hasAny(context, {"已排除", "排除后", "复查结果", "检查结果"})))
        return "unknown";
    if (!matches(
             context,
             R"(不排除|不能排除|未排除|尚未排除|未能排除|不除外|不能除外|未能除外|可疑|疑似|怀疑|考虑|可能|待排|待查)",
             1)
             .empty())
        return "uncertain";
    if (!matches(
             context,
             R"(排除|未见|未发现|不存在|没有|阴性|否认|无(?=(?:第\s*[0-9零〇一二两三四五六七八九十百]+\s*)?肋骨|骨折))",
             1)
             .empty())
        return "excluded";
    return "reported";
}

bool supportsDiagnosisInStatement(const std::string& value, const std::string& quote) {
    static const std::vector<Strings> sites = {{"左眼", "右眼", "双眼", "两眼", "眼球"},
                                               {"眼眶", "眶壁", "眶"},
                                               {"左鼻骨", "右鼻骨", "鼻骨", "鼻部"},
                                               {"左额骨", "右额骨", "额骨", "额部"},
                                               {"眉弓"},
                                               {"肋骨"},
                                               {"上颌骨", "下颌骨", "颌骨", "颞颌"},
                                               {"骨盆", "耻骨", "髋臼"},
                                               {"颈部"},
                                               {"胸部"},
                                               {"腹部"},
                                               {"脊柱", "椎体"},
                                               {"股骨"},
                                               {"胫骨"},
                                               {"腓骨"},
                                               {"髌骨"},
                                               {"肱骨"},
                                               {"尺骨"},
                                               {"桡骨"},
                                               {"锁骨"},
                                               {"肩胛骨"},
                                               {"肺"},
                                               {"脾"},
                                               {"肾"},
                                               {"肝"},
                                               {"心脏"},
                                               {"手指", "掌骨"},
                                               {"足", "跖骨", "趾骨"}};
    auto side = [](const std::string& text, const std::string& site) {
        auto pos = text.find(site);
        auto offset = length16(text.substr(0, pos));
        const auto local = slice16(text, std::max(0, offset - 4), offset + length16(site));
        return hasAny(local, {"双侧", "两侧", "左右"}) ? 3 : contains(local, "左") ? 1 : contains(local, "右") ? 2 : 0;
    };
    bool hasSite = false;
    for (const auto& group : sites) {
        auto mentioned = [&](const std::string& text) {
            return std::find_if(group.begin(), group.end(),
                                [&](const std::string& site) { return contains(text, site); });
        };
        auto claimed = mentioned(value);
        if (claimed == group.end())
            continue;
        hasSite = true;
        auto observed = mentioned(quote);
        if (observed == group.end())
            return false;
        int a = side(value, *claimed), b = side(quote, *observed);
        if (a && b != 3 && a != b)
            return false;
    }
    if (!hasSite) return false;
    bool finding = false;
    for (const auto& group : injuryTypeGroups()) {
        auto has = [&](const std::string& text) {
            return std::any_of(group.begin(), group.end(), [&](const auto& term) { return contains(text, term); });
        };
        if (!has(value)) continue;
        if (!has(quote)) return false;
        finding = true;
    }
    for (const auto* marker : {"挫裂伤", "撕裂", "裂伤", "裂创", "弱视", "屈光不正", "玻璃体积血",
                               "积血", "血肿", "出血", "青光眼", "穿通伤", "缺损", "损害"})
        if (contains(value, marker)) {
            if (!contains(quote, marker)) return false;
            finding = true;
        }
    if (hasAny(value, {"外伤性", "创伤性"}) && !hasAny(quote, {"外伤性", "创伤性", "外伤所致", "创伤所致"}))
        return false;
    return finding || (contains(value, "损伤") && contains(quote, "损伤"));
}

bool supportsDiagnosis(const std::string& value, const std::string& quote) {
    // A site and an injury in separate coordinated statements cannot support
    // one normalized diagnosis.
    for (const auto& statement : matches(quote, R"((?:(?!伴有|合并|另见|另有|伴)[^,，、。;；\n])+)"))
        if (supportsDiagnosisInStatement(value, statement.group[0]))
            return true;
    return false;
}

bool quotedDentalCount(const std::string& quote, const Json& value) {
    const auto counts = matches(quote, R"(([0-9零〇一二两三四五六七八九十百]+)\s*(?:枚|颗|个))", 2);
    if (!value.is_number() || counts.size() != 1 || !hasAny(quote, {"齿", "牙"}) ||
        !hasAny(quote, {"缺失", "缺齿", "脱落", "折断", "折裂", "断裂"}) ||
        !matches(
             quote,
             R"(约|左右|接近|估计|可疑|疑似|考虑|可能|待排|待查|不排除|未达|低于|小于|不足|不超过|少于|未见|未发现|未记载|否认|排除|既往|既有|曾经|曾有|陈旧|旧伤|此前|术前|义齿|假牙|牙冠|牙桥|种植体)",
             1)
             .empty())
        return false;
    const auto prefix = slice16(quote, std::max(0, counts[0].start - 20), counts[0].start);
    int n = countToken(counts[0].group[1]);
    return n > 0 && value == n && matches(prefix, R"((?:第|编号|序号|\d+\s*[~〜–—至到-])\s*$)", 1).empty();
}

void Observation::ribs() const {
    if (!contains(p.text, "肋") || !contains(p.text, "骨折"))
        return;
    const std::string number = "[0-9零〇一二两三四五六七八九十百]+";
    const auto otherBone =
        "颅骨|鼻骨|锁骨|肩胛骨|胸骨|椎体|椎骨|颈椎|胸椎|腰椎|骶椎|骶骨|尾椎|尾骨|骨盆|髋骨|髂骨|耻骨|坐骨|股骨|髌骨|"
        "胫骨|腓骨|肱骨|尺骨|桡骨|腕骨|掌骨|指骨|跗骨|距骨|跟骨|舟骨|跖骨|趾骨|颧骨|颌骨";
    const auto ordinals = "第\\s*" + number + "(?:(?:\\s*[根条])?\\s*(?:、|和|及|与|至|到|[-–—~])\\s*(?:第\\s*)?" +
                          number + ")*\\s*[根条]?$";
    const auto ribs = "肋骨|肋(?=\\s*[及和与、,]\\s*(?:(?:左|右|两侧|双侧)侧?\\s*)?第\\s*" + number +
                      "\\s*肋)|肋(?=\\s*(?:" + number + ")[根条处])|肋(?=\\s*(?:骨折|共|累计))";
    for (const auto& part : matches(p.text, "[^,]+")) {
        const auto& text = part.group[0];
        const auto fractures = matches(text, "骨折");
        if (fractures.empty())
            continue;
        bool ribFracture = false;
        for (const auto& fracture : fractures) {
            const auto before = firstChars(text, fracture.start + 1);
            const auto sites = matches(before, std::string(otherBone) + "|" + ribs);
            if (!sites.empty() && (sites.back().group[0] == "肋骨" || sites.back().group[0] == "肋")) {
                ribFracture = true;
                break;
            }
        }
        if (!ribFracture)
            continue;
        for (const auto& rib : matches(text, ribs)) {
            const auto prefix = firstChars(text, rib.start);
            const auto side =
                matches(prefix, "左右两侧|左右侧|双侧|两侧|左侧|左边|右侧|右边|[左右](?=(?:第\\s*)?" + number + ")");
            const auto ordinal = matches(prefix, ordinals, 1);
            const auto count = matches(prefix, "(?:共|累计)?\\s*(" + number + ")[根条]$", 1);
            const auto qualifier = matches(
                prefix, "不能排除|不排除|可疑|疑似|怀疑|考虑|可能|待排|待查|如果|假设|排除|未见|未发现|不存在|没有");
            int start = rib.start;
            if (!side.empty())
                start = side.back().start;
            if (!ordinal.empty())
                start = std::min(start, ordinal[0].start);
            if (!count.empty())
                start = std::min(start, count[0].start);
            if (!qualifier.empty())
                start = std::min(start, qualifier.back().start);
            const int end = length16(text) - rib.end <= 36 ? length16(text) : rib.end + 20;
            // The same finding can occur in a prior injury and the current
            // examination. Keep the position of this occurrence.
            auto cite = quotedClause(source.text, {{slice16(text, start, end)},
                p.start + part.start + start, p.start + part.start + end});
            auto fracture =
                std::find_if(fractures.begin(), fractures.end(), [&](const Match& m) { return m.start >= rib.start; });
            auto assertionEnd = fracture == fractures.end() ? length16(text) : fracture->end;
            const auto following = slice16(text, assertionEnd, length16(text));
            auto qualifierAfter = matches(
                following,
                R"(^\s*[（(【\[]?\s*(?:为|系|属)?(?:可疑|疑似|怀疑|考虑|可能|待排|待查|存疑|待确认|既往(?:史)?|曾经|曾有|陈旧性?|旧伤))",
                1);
            if (!qualifierAfter.empty())
                assertionEnd += qualifierAfter[0].end;
            const auto cues =
                matches(firstChars(text, assertionEnd),
                        R"(既往(?:史)?|曾经|曾有|陈旧性?|旧伤|本次(?:事故后)?|此次(?:事故后)?|当前|目前)");
            bool currentCue = !cues.empty() && hasAny(cues.back().group[0], {"本次", "此次", "当前", "目前"});
            auto context = slice16(text, currentCue ? cues.back().end : 0, assertionEnd);
            const auto trailing = matches(
                slice16(source.text, p.start + part.start + assertionEnd, p.start + part.start + assertionEnd + 32),
                R"(^\s*[,:]?\s*(?:诊断|性质|结果|考虑)?(?:可疑|疑似|怀疑|考虑|可能|待排|待查|待核实|待确认|不排除|不能排除|未排除|尚未排除|未能排除|不除外|不能除外|未能除外|存疑|未明确|不明确|尚不明确|尚未明确))",
                1);
            if (!trailing.empty())
                context += trailing.front().group[0];
            auto state = ribCertainty(context);
            auto put = [&](const std::string& field, const Json& value, std::optional<double> amount = {},
                           const std::string& unit = "") -> Fact& {
                return add(evidence, p, field, value, cite.group[0], state, cite.start - p.start, amount, unit);
            };
            if (p.priorHistoryStart >= 0 || (!cues.empty() && !currentCue)) {
                if (p.priorHistoryStart >= 0) {
                    auto quote = trimInput(slice16(source.text, p.priorHistoryStart, p.start + part.start + end));
                    if (length16(quote) <= 1000)
                        cite = quotedClause(source.text, {{quote}, p.priorHistoryStart, p.start + part.start + end});
                    else
                        state = "unknown";
                }
                put("prior_injury", "rib_fracture");
                continue;
            }
            put("injury_type", "rib_fracture");
            put("anatomical_site", "肋骨");
            bool bilateral = !side.empty() && hasAny(side.back().group[0], {"双", "两", "左右"});
            if (!side.empty())
                put("laterality", bilateral ? "bilateral" : contains(side.back().group[0], "左") ? "left" : "right");
            if (!ordinal.empty()) {
                std::set<int> nums;
                const auto tokens = matches(ordinal[0].group[0], number);
                for (const auto& token : tokens)
                    if (int value = countToken(token.group[0]); value > 0)
                        nums.insert(value);
                if (hasAny(ordinal[0].group[0], {"至", "到", "-", "–", "—", "~"})) {
                    const int a = countToken(tokens.front().group[0]), b = countToken(tokens.back().group[0]);
                    nums.clear();
                    if (a >= 1 && b <= 12 && b >= a)
                        for (int i = a; i <= b; ++i)
                            nums.insert(i);
                }
                if (!nums.empty()) {
                    auto parent = put("fractured_rib_numbers", nums).id;
                    const int n = nums.size() * (bilateral ? 2 : 1);
                    auto& derived = add(evidence, p, "fractured_rib_count", n, cite.group[0],
                                        state == "reported" ? "derived" : state, cite.start - p.start, n, "根");
                    if (derived.parents.empty())
                        derived.parents.push_back(parent);
                }
            } else if (!count.empty()) {
                int n = countToken(count[0].group[1]);
                put("fractured_rib_count", n, n, "根");
            }
            const auto tail = slice16(text, rib.end, length16(text));
            auto total = matches(tail, "^\\s*(?:骨折\\s*)?(?:共|累计)?\\s*(" + number + ")\\s*处", 1);
            int totalBase = p.start + part.start + rib.end;
            if (total.empty()) {
                total = matches(text, "(?:共|累计)?\\s*(" + number + ")\\s*处(?=\\s*(?:肋骨\\s*)?(?:新鲜)?骨折)", 1);
                totalBase = p.start + part.start;
            }
            if (total.empty() && matches(p.text, otherBone, 1).empty()) {
                total = matches(slice16(p.text, part.start + rib.end, length16(p.text)),
                                "(?:^|[,、])\\s*(?:共|累计)\\s*(" + number + ")\\s*处(?=骨折)", 2);
                totalBase = p.start + part.start + rib.end;
            }
            if (total.size() == 1) {
                int n = countToken(total[0].group[1]);
                const auto phrase = total[0].group[1] + "处";
                const auto within = total[0].group[0].find(phrase);
                if (within == std::string::npos)
                    continue;
                const int at = totalBase + total[0].start + length16(total[0].group[0].substr(0, within));
                auto site = quotedClause(source.text, {{phrase}, at, at + length16(phrase)});
                add(evidence, p, "fracture_site_count", n, site.group[0], state, site.start - p.start, n, "处");
            }
        }
    }
}

void Observation::diagnoses() const {
    // The scope of a qualifier ends at the next independently stated finding.
    auto finding = [&](const Match& m, const std::string& field, const std::string& value) {
        auto pos = firstChars(p.text, m.start).size();
        auto local = contextAt(p.text, pos, pos + m.group[0].size());
        if (historic(local) || negative(local) || uncertain(local) || riskQualified(local, m.group[0]) ||
            (value == "昏迷" && contains(local, "无昏迷")))
            return;
        if (field == "diagnosis" || field == "imaging_finding" || field == "symptom") {
            const auto cite = quotedClause(source.text, {{m.group[0]}, p.start + m.start, p.start + m.end});
            add(evidence, p, field, value, cite.group[0], "reported", cite.start - p.start);
        } else
            add(evidence, p, field, value, m.group[0], "reported", m.start);
    };
    for (const auto& part : matches(p.text, "[^,]+")) {
        const auto& quote = part.group[0];
        if (contains(quote, "骨折") && !contains(quote, "肋") && negative(quote) && !uncertain(quote) &&
            !historic(quote)) {
            const int start = p.start + part.start;
            const auto cite = quotedClause(source.text, {{quote}, start, start + length16(quote)});
            add(evidence, p, "injury_type", "fracture", cite.group[0], "excluded", cite.start - p.start);
        }
    }
    if (contains(p.text, "骨折")) {
        // Preserve the original quotation while expanding an explicitly
        // shared fracture suffix into separate, independently scoped facts.
        for (const auto& statement : matches(p.text, R"([^,。;\n]+)")) {
            const auto& quote = statement.group[0];
            const auto findings = coordinatedFractureFindings(quote);
            if (findings.empty() || historic(p.text) || negative(quote) || uncertain(p.text) ||
                otherSubject(p.text) || hasAny(p.text, {"如果", "假设", "分别排除"})) continue;
            for (const auto& value : findings)
                add(evidence, p, "diagnosis", value, quote, "derived", statement.start);
        }
        const std::string spine =
            R"((?i)(?:(?:第\s*[0-9零〇一二两三四五六七八九十百]+\s*(?:颈|胸|腰)?椎)|(?:腰\s*[0-9零〇一二两三四五六七八九十百]+\s*椎(?:体)?)|(?:[CTLS]\s*\d+))[^,。;\n]{0,16}(?:左|右|双侧)?(?:横突|棘突|椎弓根|椎弓)(?:部)?骨折)";
        for (const auto& m : matches(p.text, spine))
            finding(m, "diagnosis", m.group[0]);

        const std::string skull =
            R"((?:左|右|双侧)?(?:颞顶|顶枕|额顶|额颞|额枕|颞枕|额颞顶|颞枕顶|额顶枕|顶颞枕|额颞枕|顶颞|额|顶|颞|枕|蝶|筛|鼻|颧|颌|颅)骨(?:外板|粉碎性(?:凹陷性?)?|凹陷性?(?:粉碎性)?|开放性)?骨折(?:线)?|(?:多发)?(?:粉碎(?:性|凹陷性)?|凹陷性|开放性|线性|线状)颅骨骨折(?:线)?|颅底(?:外板|粉碎性|凹陷性|开放性)?骨折(?:线)?)";
        auto markers = matches(
            p.text,
            R"((?:初步|入院|出院|临床)?诊断(?:为|是|:)?|可触及|触及|(?:查体|检查|阅片|术中|片)(?:可见|见|示)|(?:CT|影像(?:学)?|X线(?:片)?)(?:检查)?(?:显示|提示|示|见))");
        for (const auto& m : matches(p.text, skull)) {
            auto marker = std::find_if(markers.rbegin(), markers.rend(),
                                       [&](const Match& item) { return item.end <= m.start; });
            if (marker == markers.rend())
                continue;
            auto prefix = slice16(p.text, 0, m.start);
            if (!matches(prefix, R"((?:未见|未发现|未提示|未查见|没有|否认|排除)[^。;]{0,24}$)", 1).empty())
                continue;
            const auto cite = quotedClause(source.text, {{m.group[0]}, p.start + marker->start, p.start + m.end});
            add(evidence, p, "diagnosis", m.group[0], cite.group[0], "reported", cite.start - p.start);
        }
        for (const auto& m :
             matches(p.text, R"(鼻骨骨折[^。;\n]{0,24}(?:合并|伴|及|和|与|、|,)[^。;\n]{0,12}鼻中隔骨折)"))
            finding(m, "diagnosis", "鼻骨骨折合并鼻中隔骨折");
        for (
            const auto& m : matches(
                p.text,
                R"(鼻骨骨折[^。;\n]{0,24}(?:合并|伴|及|和|与|、|,)[^。;\n]{0,12}(上颌骨额突(?:部)?骨折)|(上颌骨额突(?:部)?骨折)[^。;\n]{0,24}(?:合并|伴|及|和|与|、|,)[^。;\n]{0,12}鼻骨骨折)"))
            finding(m, "diagnosis", m.group[1].empty() ? m.group[2] : m.group[1]);
    }
    if (!otherSubject(p.text) && matches(p.text, "排除|未见|未发现|不存在|没有|阴性|否认", 1).empty() &&
        !uncertain(p.text) && !hasAny(p.text, {"不存在", "阴性", "如果", "假设", "假如", "必要时"})) {
        auto symptoms = matches(
            p.text,
            R"(听力下降|听力减退|听力丧失|耳鸣|耳聋|耳痛|头晕|眩晕|头痛|视物模糊|视力下降|溢泪|流泪|肿胀|麻木|活动受限|恶心|呕吐|咳嗽|胸闷|气促|呼吸困难|疼痛)");
        std::set<std::string> affirmed;
        for (const auto& symptom : symptoms) {
            auto prefix = slice16(p.text, std::max(0, symptom.start - 80), symptom.start);
            auto cues = matches(prefix, "无(?!名)|没有|未见|否认|未诉|不伴(?:有)?|未出现");
            if (cues.empty() ||
                hasAny(slice16(prefix, cues.back().end, length16(prefix)),
                       {"但", "然而", "不过", "而有", "而伴", "伴有", "出现", "另诉", "主诉", "同时有"}))
                affirmed.insert(symptom.group[0]);
        }
        for (const auto& symptom : symptoms)
            if (affirmed.count(symptom.group[0]))
                finding(symptom, "symptom", symptom.group[0]);
    }
    for (
        const auto& m : matches(
            p.text,
            R"((?:外伤性|创伤性)蛛网膜下腔出血|(?:外伤性|创伤性)迟发性癫痫|(?:广泛性|多发性)?脑挫(?:裂)?伤|(?:神志|意识)(?:浅|深)?昏迷|(?:神志|意识)(?:不清|模糊|障碍)|昏迷|嗜睡|瞳孔不等大|(?:左|右|双侧)?(?:侧)?(?:瞳孔)?(?:对光反射|光反射)(?:迟钝|消失)|(?:不能|无法)按(?:吩咐|指令|命令)动作|病理反射阳性|病理征阳性|Babinski征阳性|眼球萎缩(?:塌陷)?|玻璃体(?:混浊/积血|积血|出血)|视网膜前出血|视网膜出血|(?:头部|头颅|颅脑)(?:外伤|损伤|受伤))"))
        finding(m, "clinical_finding", m.group[0]);
    for (const auto& m : matches(p.text, R"((?:左|右|双)(?:侧)?眼球(?:钝性?|闭合性)?挫伤)"))
        finding(m, "clinical_finding", "眼部挫伤");
    for (
        const auto& m : matches(
            p.text,
            R"((十二指肠|乙状结肠|小肠|大肠|结肠|直肠|胃壁|胃|胆囊|胆总管|胆管|胆道|肠).{0,24}?(?:全层.{0,8}?(?:破裂|裂口|裂伤|破口|撕裂)|(?:破裂|裂口|裂伤|破口|撕裂).{0,8}?全层))")) {
        if (hasAny(m.group[0], {"非全层", "未见全层"}) || !matches(m.group[0], "仅见.{0,8}(?:浆膜|肌层)", 1).empty())
            continue;
        const auto& site = m.group[1];
        finding(m, "clinical_finding",
                contains(site, "胃")   ? "胃全层破裂"
                : site == "胆囊"       ? "胆囊全层破裂"
                : contains(site, "胆") ? "胆道全层破裂"
                                       : "肠全层破裂");
    }
    static const char* brainPatterns[] = {
        R"(((?:(?:左侧|右侧|双侧|左|右)?基底节(?:区)?(?:脑)?|(?:(?:左侧|右侧|双侧|左|右)?(?:丘脑|脑干|小脑)(?:区)?|(?:左|右|双侧)?(?:额|顶|颞|枕)叶)(?:内)?)(?:出血|血肿)))",
        R"((?:(?:左|右|双侧)?(?:额|顶|颞|枕)叶|脑)[^,。;\n]{0,6}?(局部挫伤出血|挫伤出血|(?:脑挫|挫)(?:裂)?伤(?:伴(?:脑内)?(?:出血|血肿))?))",
        R"((?:(?:左|右|双侧)?(?:额|顶|颞|枕)(?:叶|部)|脑)[^,。;\n]{0,6}?(硬膜下血肿|硬膜外血肿|蛛网膜下腔出血|脑内(?:出血|血肿)))",
        R"((蛛网膜下腔出血|脑内(?:出血|血肿)))"};
    for (auto pattern : brainPatterns)
        for (const auto& m : matches(p.text, pattern)) {
            auto prior = std::find_if(evidence.facts.begin(), evidence.facts.end(), [&](const Fact& f) {
                return f.field == "clinical_finding" && f.source == p.source && f.value == m.group[1] &&
                       contains(f.evidence, m.group[0]);
            });
            if (prior == evidence.facts.end() && !historic(m.group[0]) && !negative(m.group[0]) &&
                !uncertain(m.group[0]))
                add(evidence, p, "clinical_finding", m.group[1], m.group[0], "reported", m.start);
        }
    for (const auto& m :
         matches(p.text, R"((?i)(?:GCS|格拉斯哥昏迷评分)\s*(?:评分|分数)?\s*[:=]?\s*(1[0-5]|[3-9])\s*分?)")) {
        auto prefix = firstChars(p.text, m.start);
        auto confounded = matches(
            prefix,
            R"((?:全身麻醉|全麻|麻醉|镇静(?:药物|剂)?|肌松(?:药物|剂)?|气管插管|插管|机械通气|呼吸机)(?:后|中|期间|状态下|情况下|过程中|时|下))");
        if (!confounded.empty() && matches(slice16(prefix, confounded.back().end, m.start),
                                           R"((?:苏醒|清醒|脱离镇静|停用镇静|拔管)后[^,]{0,24}$)", 1)
                                       .empty())
            continue;
        int score = std::stoi(m.group[1]);
        add(evidence, p, "gcs_score", score, p.text, "reported", 0, score, "分");
    }
    for (const auto& m : matches(p.text, R"((?:左侧|右侧|左|右|单侧|一侧)?肾(?:脏)?(切除|修补)术)")) {
        const auto prefix = firstChars(p.text, m.start);
        if (hasAny(prefix, {"手术记录", "手术中", "行", "施行", "实施", "接受", "进行", "已做", "完成"}) &&
            !hasAny(prefix, {"未行", "未实施", "尚未", "拒绝", "计划", "拟行", "建议", "部分肾"}) &&
            !historic(prefix) && !uncertain(p.text) && !negative(p.text)) {
            const int start = std::max(0, length16(p.text) - 1000);
            if (m.start >= start) {
                auto& f = add(evidence, p, "clinical_finding", m.group[1] == "切除" ? "一侧肾切除术后" : "肾修补术后",
                              slice16(p.text, start, length16(p.text)), "reported", start);
                if (m.end != length16(p.text)) {
                    const auto cite = ref(p, slice16(p.text, start, m.end), start);
                    if (std::find(f.refs.begin(), f.refs.end(), cite) == f.refs.end())
                        f.refs.push_back(cite);
                }
            }
        }
    }
    for (const auto& m : matches(p.text, R"(脑疝(?:形成)?|中线(?:结构)?(?:偏移|移位))"))
        finding(m, contains(m.group[0], "脑疝") ? "diagnosis" : "imaging_finding",
                contains(m.group[0], "脑疝") ? "脑疝" : "中线偏移");
    for (const auto& m :
         matches(p.text,
                 R"((?:成年人|成人|年满\s*18\s*周岁|18\s*岁以上)[^。;\n]{0,96}?脾(?:脏)?(?:全部|完全|全)?切除术)"))
        if (!contains(p.text, "部分切除"))
            finding(m, "clinical_finding", "成年人脾切除术后");
}

void Observation::orbitalWalls() const {
    if (!contains(p.text, "眶") || !contains(p.text, "骨折"))
        return;
    const std::string wall = "(?:内侧壁|外侧壁|内壁|外壁|下壁|上壁|底壁|内|外|底)";
    for (const auto& list :
         matches(p.text, "(?:[左右]侧?)?眼?眶\\s*" + wall + "(?:\\s*[、,及和与]\\s*(?:眼?眶)?\\s*" + wall +
                             ")+\\s*(?:均|各)?有?骨折")) {
        std::set<std::string> walls;
        for (const auto& item : matches(list.group[0], wall)) {
            const auto& name = item.group[0];
            if (contains(name, "内"))
                walls.insert("内壁");
            else if (contains(name, "外"))
                walls.insert("外壁");
            else
                walls.insert(contains(name, "上") ? "上壁" : "下壁");
        }
        if (walls.size() >= 2 && !uncertain(firstChars(p.text, list.end)) && !negative(firstChars(p.text, list.end)) &&
            !historic(firstChars(p.text, list.start)) && !otherSubject(firstChars(p.text, list.end))) {
            auto pos = list.group[0].find("眶");
            auto quote = list.group[0].substr(pos);
            add(evidence, p, "distinct_orbital_wall_fracture_count", walls.size(), quote, "derived",
                list.start + length16(list.group[0].substr(0, pos)), walls.size(), "处");
        }
    }

    // A depth alone cannot establish that the fracture caused it in the same eye.
    const std::string fracture = "([左右双两]?)侧?眼?眶(?:内侧壁|外侧壁|内壁|外壁|下壁|上壁|底壁|底|壁)?骨折";
    const std::string depth =
        R"(([左右双两]?)侧?(?:眼球|眼)?内陷(?:为|达|测得)?\s*([0-9]+(?:\.[0-9]+)?)\s*(mm|cm|毫米|厘米)(?![a-z0-9]|左右|以下|以内|以上|余))";
    auto record = [&](const Match& m, const std::string& boneSide, const std::string& eyeSide,
                      const std::string& number, const std::string& unit) {
        if (hasAny(boneSide + eyeSide, {"双", "两"}) ||
            (!boneSide.empty() && !eyeSide.empty() && boneSide != eyeSide))
            return;
        double cm = std::strtod(number.c_str(), nullptr);
        if (unit == "mm" || unit == "毫米")
            cm /= 10;
        if (std::isfinite(cm))
            emit("orbital_enophthalmos_cm", m, cm, "cm");
    };
    for (const auto& m : matches(p.text, fracture + "\\s*,?\\s*(?:导致|致|造成|引起|后遗)" + depth))
        record(m, m.group[1], m.group[2], m.group[3], m.group[4]);
    for (const auto& m : matches(p.text, depth + "\\s*,?\\s*(?:由|因|系)" + fracture + "(?:所致|引起)?"))
        record(m, m.group[4], m.group[1], m.group[2], m.group[3]);
}

void Observation::chestAndAbdomen() const {
    for (const auto& m : matches(
             p.text,
             R"((?:因|由于)?(腹腔积血|腹膜后血肿),?(?:必须|需要|须|需|已行|已接受)(?:行|进行|接受)?手术(?:治疗)?)"))
        emit("scoped_abdominal_bleeding_surgery", m, 1, "", m.group[1]);
    for (const auto& m :
         matches(p.text, R"((?:未见(腹腔积血|腹膜后血肿)|(腹腔积血|腹膜后血肿),?(?:无需|无须|不需要)(?:行)?手术))"))
        add(evidence, p, "scoped_abdominal_bleeding_surgery", p.text, p.text, "excluded", 0, 1, "",
            m.group[1] + m.group[2]);

    // A bilateral threshold needs two measurements linked to the same pleural injury.
    const std::string lung =
        R"((左侧?|右侧?|双侧)\s*肺(?:萎陷|压缩)\s*(均)?\s*(?:在|达|是|为)?\s*(约|大约|估计)?\s*([0-9]{1,3}(?:\.[0-9]{1,2})?)\s*%\s*(左右|以上|以下|以内)?)";
    for (const auto& link :
         matches(p.text, "(左侧?|右侧?|双侧)?(?:外伤性|创伤性)?(?:气胸|血胸|血气胸),?(?:伴有?|合并|并见)(" + lung +
                             "(?:[,、及]" + lung + ")?)")) {
        std::map<std::string, double> readings;
        for (const auto& m : matches(link.group[2], lung)) {
            auto side = m.group[1].substr(0, 3);
            auto chest = link.group[1].substr(0, 3);
            if (!chest.empty() && chest != "双" && chest != side)
                continue;
            if ((side == "双") != !m.group[2].empty())
                continue;
            double n = std::stod(m.group[4]);
            if (n > 100)
                continue;
            if (!m.group[3].empty() || (!m.group[5].empty() && m.group[5] != "以上")) {
                add(evidence, p, "scoped_pleural_lung_collapse_percent", p.text, p.text, "reported", 0);
                continue;
            }
            if (side != "右")
                readings["左"] = n;
            if (side != "左")
                readings["右"] = n;
        }
        for (const auto& [side, n] : readings)
            emit("scoped_pleural_lung_collapse_percent", link, n, "%", side);
        if (readings.size() == 2)
            emit("scoped_pleural_lung_collapse_percent", link, std::min(readings["左"], readings["右"]), "%", "双");
    }
}

void recordWoundLengths(const Passage& p, Evidence& evidence) {
    for (const auto& m : woundReadings(p.text)) {
        const auto at = p.start + m.position;
        const auto local = sourceClause(p, {{""}, m.position, m.position + 1}).group[0];
        if (historic(local) || hasAny(local, {"供皮", "植皮", "手术切口", "术后切口"}))
            continue;
        const auto certainty = uncertain(local) ? "uncertain" : negative(local) ? "excluded" : "reported";
        auto& f = add(evidence, p, "wound_length_cm", m.value, m.evidence, certainty, m.start, m.value, "cm", "", at);
        auto id = f.id;
        if (hasAny(p.text, {"横跨", "跨过发际", "发际处", "跨越", "交界", "并非全部"}) &&
            !hasAny(p.text, {"未跨", "未越过"}) &&
            !hasAny(slice16(p.text, m.position + 1, length16(p.text)), {"另见", "另有"}) &&
            !hasAny(firstChars(p.text, m.position), {"其中"})) {
            f.refs.push_back(ref(p, p.text, 0));
            f.unit = "cross_region";
        }
        const auto sites =
            matches(slice16(p.text, std::max(0, m.position - 36), m.position),
                    "(?:双侧|两侧|左侧|右侧|左|右)?(上下唇|上唇|下唇|口唇|唇部|耳廓内|耳廓外|耳廓|耳背|耳屏|耳垂|耳前|"
                    "耳后|鼻背|鼻梁|鼻翼|鼻部|鼻|面部|脸部|额部|颧部|眼睑|眼眶|眼|颈部|颈|外阴|阴茎|阴囊|头皮|会阴|"
                    "胸部正中|前胸正中|胸骨正中|腹部正中|上腹正中|下腹正中|腹部|胸部|背部)");
        if (f.eligible && f.unit == "cm" && !sites.empty() && contains(sites.back().group[1], "唇") &&
            contains(m.evidence, "唇") && !hasAny(m.evidence, {"粘膜", "黏膜"})) {
            auto& lip = add(evidence, p, "lip_wound_length_cm", m.value, m.evidence, "derived", m.start, m.value, "cm");
            appendUnique(lip.parents, id);
        }
    }
}

void recordAreas(const Passage& p, Evidence& evidence, const Match& part) {
    const auto& text = part.group[0];
    if (!contains(text, "面积") || historic(text) || negative(text) || uncertain(text) ||
        hasAny(text, {"约",   "左右", "接近", "估计", "未达", "低于", "小于",   "不足", "不超过", "少于",
                      "超过", "大于", "至少", "无",   "术前", "术后", "供皮区", "植皮", "移植",   "切除"}))
        return;
    const auto values =
        matches(text, R"(([0-9]+(?:\.[0-9]+)?|[零〇一二两三四五六七八九十百]+)\s*(?:cm\s*2|平方厘米))");
    if (values.size() != 1)
        return;
    const auto& token = values.front().group[1];
    double value =
        token.front() >= '0' && token.front() <= '9' ? std::strtod(token.c_str(), nullptr) : countToken(token);
    const std::pair<const char*, const char*> descriptors[] = {{"撕脱", "skin_avulsion_area_cm2"},
                                                               {"(?:皮肤(?:组织)?|头皮)缺损", "skin_defect_area_cm2"},
                                                               {"擦伤", "skin_abrasion_area_cm2"},
                                                               {"挫伤", "skin_contusion_area_cm2"}};
    Strings fields;
    for (const auto& [pattern, field] : descriptors)
        if (!matches(text, pattern, 1).empty())
            fields.push_back(field);
    if (fields.size() == 1) {
        add(evidence, p, fields.front(), value, text, "reported", part.start, value, "cm2");
        if (fields.front() == "skin_abrasion_area_cm2" &&
            hasAny(text, {"头皮", "头顶部", "额顶部", "颞顶部", "颞枕部", "顶枕部", "枕顶部", "枕部"}))
            add(evidence, p, "scalp_abrasion_area_cm2", value, text, "reported", part.start, value, "cm2");
    }
}

void surfaceScarArea(const Passage& p, Evidence& evidence) {
    if (!hasAny(p.text, {"瘢痕", "疤痕"}) || !contains(p.text, "面积"))
        return;
    auto sites = matches(p.text, "颈前三角区|颈前部|颈前|颈部|面部|脸部|面颊|颊部|颧部|鼻部|耳廓");
    auto scars = matches(p.text, "增生瘢痕|瘢痕|疤痕");
    auto areas = matches(
        p.text,
        R"((单块面积|单个面积|面积累计|累计面积|总面积|面积合计|面积)(?:约|为|达)?\s*(\d+(?:\.\d+)?|[零〇一二两三四五六七八九十百]+)\s*(?:cm2|平方厘米))");
    if (sites.empty() || areas.size() != 1 ||
        std::any_of(sites.begin(), sites.end(),
                    [&](const Match& site) { return site.group[0] != sites.front().group[0]; }) ||
        std::none_of(scars.begin(), scars.end(),
                     [&](const Match& scar) { return std::abs(scar.start - sites.front().start) <= 80; }))
        return;
    auto& area = areas[0];
    const int start = sites.front().start;
    auto prefix = slice16(p.text, std::max(0, area.start - 20), area.start);
    if (area.start < start ||
        !matches(prefix, R"((?:\d+(?:\.\d+)?|[零〇一二两三四五六七八九十百]+)\s*(?:-|–|—|至|到)\s*$)", 1).empty())
        return;
    bool aggregate = hasAny(area.group[1], {"累计", "总面积", "合计"});
    if (!aggregate &&
        !matches(slice16(p.text, start, area.start), R"(多块|多处|多个|[两二三四五六七八九十百0-9]+\s*块)", 1)
             .empty())
        return;
    int end = area.end;
    auto qualifier = matches(slice16(p.text, end, length16(p.text)), "^(以上|以下|以内|左右)", 1);
    if (!qualifier.empty())
        end += qualifier[0].end;
    auto quote = slice16(p.text, start, end);
    if (historic(quote))
        return;
    const auto& token = area.group[2];
    double value = token[0] >= '0' && token[0] <= '9' ? std::strtod(token.c_str(), nullptr) : countToken(token);
    if (std::isfinite(value)) {
        auto& fact =
            add(evidence, p, aggregate ? "aggregate_surface_scar_area_cm2" : "surface_scar_area_cm2", value, quote,
                uncertain(quote)  ? "uncertain"
                : negative(quote) ? "excluded"
                                  : "reported",
                start, value, "cm2");
        fact.regionEvidence = {{"site", sites.front().group[0]}};
    }
}

void aggregateWoundLength(const Passage& p, Evidence& evidence) {
    if (!hasAny(p.text, {"总长", "累计长", "长度合计", "长度累计"}))
        return;
    const std::string site =
        "(?:左侧|右侧|左|右|双侧|两侧)?(?:面部|脸部|额部|前额|额头|眉弓|眉部|面颊|颧部|鼻部|鼻背|鼻梁|鼻翼|鼻唇沟|口唇|上唇|下唇|下颌|头部|头皮|额顶部|头顶部|颞顶部|顶枕部|后枕部|颞枕部|枕部|颞部|耳廓|耳部|颈前部|颈前|颈部|颈|外阴|阴茎|阴囊|肢体|上肢|下肢|上臂|前臂|肘部|腕部|肩部|手部|手掌|手背|手指|掌部|髋部|大腿|股部|膝部|小腿|踝部|足部|足背|趾部|胸部|腹部|背部|腰部)";
    for (
        const auto& m : matches(
            p.text,
            "(?:全身)?(?:" + site +
                R"(.{0,24})?(?:多处|多个|多条|[零〇一二两三四五六七八九十百0-9]+\s*(?:处|道|条)).{0,24}(?:皮肤)?(?:创口|裂伤|伤口|瘢痕|疤痕).{0,24}(?:总长(?:度)?|累计长(?:度)?|长度合计|长度累计)(?:约为|为|约|达)?\s*(\d+(?:\.\d+)?|[零〇一二两三四五六七八九十百]+)\s*(?:cm|厘米))")) {
        const auto& quote = m.group[0];
        if (historic(quote) || uncertain(quote) || negative(quote))
            continue;
        const auto& token = m.group[1];
        double value = token[0] >= '0' && token[0] <= '9' ? std::strtod(token.c_str(), nullptr) : countToken(token);
        if (std::isfinite(value)) {
            auto& f = add(evidence, p, "aggregate_wound_length_cm", value, quote, "reported", m.start, value, "cm");
            const auto origin = matches(quote, site, 1);
            if (!origin.empty() && origin[0].start == 0 && hasAny(origin[0].group[0], {"面部", "脸部"}))
                f.aggregateRegion = "face";
            Strings limbs;
            for (auto& limb : matches(quote, "(?:左侧|右侧|左|右|双侧|两侧)?(?:肢体|上肢|下肢|上臂|前臂|肘部|腕部|肩部|"
                                             "手部|手掌|手背|手指|掌部|髋部|大腿|股部|膝部|小腿|踝部|足部|足背|趾部)"))
                limbs.push_back(limb.group[0]);
            if (!limbs.empty())
                f.regionEvidence = {{"site", limbs.front()}, {"sites", limbs}};
        }
    }
}

void facialSkinAreas(const Passage& p, Evidence& evidence) {
    auto face = matches(p.text, "面部|脸部|面颊|颊部|颊", 1);
    auto findings = matches(p.text, "色素显著异常|色素异常|色素沉着|片状细小瘢痕|细小瘢痕");
    if (face.empty() || findings.empty() || std::abs(face.front().start - findings.front().start) > 80)
        return;
    const std::string amount = "([0-9]+(?:\\.[0-9]+)?|[零〇一二两三四五六七八九十百]+)";
    auto record = [&](const Match& measure, const std::string& token, bool percent) {
        const auto& finding = findings.front();
        if (measure.start < finding.start || measure.start - finding.start > 100 ||
            hasAny(slice16(p.text, finding.end, measure.start),
                   {"胸部", "背部", "肩部", "上臂", "前臂", "腕部", "手部", "大腿", "小腿", "臀部", "髂部", "枕部"}))
            return;
        double value = token[0] >= '0' && token[0] <= '9' ? std::strtod(token.c_str(), nullptr) : countToken(token);
        int start = std::max(0, face.front().start - 8);
        auto quote = slice16(p.text, start, measure.end);
        if (std::isfinite(value) && (!percent || value <= 100) && !negative(quote) && !uncertain(quote))
            add(evidence, p, percent ? "facial_skin_abnormality_area_percent" : "facial_skin_abnormality_area_cm2",
                value, quote, "reported", start, value, percent ? "%" : "cm2");
    };
    auto area = matches(p.text, "(?:面积|累计面积).{0,12}?" + amount + "\\s*(?:cm2|平方厘米)", 1);
    if (!area.empty())
        record(area[0], area[0].group[1], false);
    auto proportions =
        matches(p.text, "(?:累计)?(?:达|达到|占)(?:面部|脸部)面积的?(?:" + amount + "\\s*%|百分之" + amount + ")");
    if (proportions.size() == 1 && findings.size() == 1) {
        const auto& m = proportions.front();
        record(m, m.group[1].empty() ? m.group[2] : m.group[1], true);
    }
}

void Observation::measurements(bool compact) const {
    recordWoundLengths(p, evidence);
    surfaceScarArea(p, evidence);
    aggregateWoundLength(p, evidence);
    facialSkinAreas(p, evidence);
    for (const auto& part : matches(p.text, "[^,]+")) {
        auto& s = part.group[0];
        bool crossRegion = hasAny(p.text, {"跨过发际", "发际处", "横跨", "跨越", "并非全部", "交界", "跨区"}) &&
                           !hasAny(p.text, {"未跨", "未越过"}) && !hasAny(s, {"其中面部", "其中头皮", "其中颈部"});
        recordAreas(p, evidence, part);
        if (!compact || crossRegion || historic(s) || uncertain(s) || negative(s) ||
            hasAny(s, {"左右",   "大约", "少于", "小于", "不足", "不到", "不及", "未达", "低于",
                       "不超过", "以下", "以内", "以上", "至少", "超过", "大于", "拟",   "约",
                       "余",     "~",    "–",    "—",    "<",    ">",    "至多"}))
            continue;
        if (!matches(s, R"([0-9](?:\.[0-9]+)?\s*(?:[-至到×x*]|乘)\s*[0-9])", 1).empty())
            continue;
        auto values = matches(
            s,
            R"((?<![-+~–～.0-9])([0-9]+(?:\.[0-9]+)?)\s*(平方厘米|平方毫米|厘米|毫米|cm2|mm2|cm|mm|%|分|°)(?![A-Za-z0-9]))");
        if (values.size() == 1) {
            const auto& m = values[0];
            double number = std::strtod(m.group[1].c_str(), nullptr);
            std::string unit = m.group[2];
            if (unit == "毫米" || unit == "mm") {
                number /= 10;
                unit = "cm";
            }
            if (unit == "厘米")
                unit = "cm";
            if (unit == "平方毫米" || unit == "mm2") {
                number /= 100;
                unit = "cm2";
            }
            if (unit == "平方厘米")
                unit = "cm2";
            if (std::isfinite(number))
                emit("measurement", part, number, unit);
        }
    }
}

void recordWoundTotals(Evidence& out, const Source& source) {
    if (source.id != "description")
        return;
    for (const auto& total : woundTotals(source, out.facts)) {
        Passage passage{source.id, total.evidence, total.event, total.start, true};
        auto& fact = add(out, passage, "aggregate_wound_length_cm", total.value, total.evidence, "derived", 0,
                         total.value, "cm");
        fact.parents = total.parents;
        fact.aggregateRegion = total.region;
    }
}

void recordLongBoneFractureCounts(Evidence& out, const Material& material) {
    // Distinct named long bones in one current statement provide a lower
    // bound on fracture sites. Repeated descriptions of one bone count once.
    const Strings bones = {"肱骨", "桡骨", "尺骨", "股骨", "胫骨", "腓骨"};
    using Group = std::tuple<std::string, std::string, std::string>;
    std::map<Group, std::map<std::string, std::string>> groups;
    for (const auto& fact : out.facts) {
        if (!fact.eligible || fact.field != "scoped_limb_bone_fracture" || !fact.number || *fact.number != 1)
            continue;
        for (const auto& bone : bones)
            if (contains(fact.side, bone))
                groups[{fact.source, fact.event, fact.evidence}].emplace(bone, fact.id);
    }
    for (const auto& [key, sites] : groups) {
        if (sites.size() < 2) continue;
        const auto& [source, event, quote] = key;
        const auto passage = std::find_if(material.passages.begin(), material.passages.end(), [&](const Passage& p) {
            return p.source == source && p.event == event && p.text == quote && material.inScope(p);
        });
        if (passage == material.passages.end()) continue;
        auto& count = add(out, *passage, "fracture_site_count", sites.size(), quote, "derived", 0, sites.size(), "处");
        count.aggregateRegion = "limb_long_bone";
        for (const auto& [bone, id] : sites) count.parents.push_back(id);
    }
    for (const auto& p : material.passages) {
        if (!material.inScope(p) || p.source != "description" || !p.current || p.priorHistoryStart >= 0 ||
            historic(p.text) || negative(p.text) || uncertain(p.text) || otherSubject(p.text)) continue;
        const auto counts = matches(p.text,
            R"((?:四肢长骨|肢体长骨|肱骨|桡骨|尺骨|股骨|胫骨|腓骨)\s*(?:共|累计)?\s*([0-9]+|[一二两三四五六七八九十]+)\s*处(?:以上)?骨折)", 1);
        for (const auto& match : counts) {
            const int n = countToken(match.group[1]);
            if (n < 1) continue;
            auto& count = add(out, p, "fracture_site_count", n, match.group[0], "reported", match.start, n, "处");
            count.aggregateRegion = "limb_long_bone";
        }
    }
}

struct DatedObservation {
    int start;
    std::time_t timestamp;
};

void recordTympanicFollowup(Evidence& evidence, const Material& material, const Source& source) {
    const auto& text = source.text;
    if (source.id != "description" || !contains(text, "外伤性鼓膜穿孔") ||
        hasAny(text, {"既往", "陈旧", "旧伤", "原有", "此前", "曾经"}) ||
        !matches(text, R"((?:已|完全|已经)(?:自行)?愈合)", 1).empty())
        return;
    auto side = [&](const std::string& name) {
        return !matches(text, name + "(?:侧)?(?:耳|鼓膜)[^。;\n]{0,24}穿孔|" + name + "耳[^。;\n]{0,24}鼓膜", 1)
                    .empty();
    };
    if (side("左") && side("右"))
        return;
    std::vector<DatedObservation> dates;
    int lastYear = 0, lastYearAt = -1000;
    for (const auto& m : matches(text, R"((?:((?:19|20)\d{2})年)?(\d{1,2})月(\d{1,2})日)")) {
        if (!m.group[1].empty()) {
            lastYear = std::stoi(m.group[1]);
            lastYearAt = m.start;
        }
        if (!lastYear || m.start - lastYearAt > 180)
            continue;
        const int month = std::stoi(m.group[2]), day = std::stoi(m.group[3]);
        std::tm date{};
        date.tm_year = lastYear - 1900;
        date.tm_mon = month - 1;
        date.tm_mday = day;
        auto instant = utc_mktime(&date);
        if (date.tm_year == lastYear - 1900 && date.tm_mon == month - 1 && date.tm_mday == day)
            dates.push_back({m.start, instant});
    }
    std::optional<DatedObservation> initial;
    for (size_t i = 0; i < dates.size(); ++i) {
        const auto& date = dates[i];
        const int end = i + 1 < dates.size() ? dates[i + 1].start : std::min(date.start + 140, length16(text));
        const auto exam = slice16(text, date.start, end);
        if (!initial) {
            if (!matches(exam, R"((?:耳镜|检查|查体|诊断|见|示)[^。;\n]{0,48}(?:鼓膜[^。;\n]{0,24})?穿孔)", 1)
                     .empty() &&
                matches(exam, R"((?:未见|未发现|排除|否认|无)鼓膜[^。;\n]{0,16}穿孔)", 1).empty())
                initial = date;
            continue;
        }
        if (date.timestamp - initial->timestamp < 42 * 86400 || date.start - initial->start > 1000)
            continue;
        if (matches(
                exam,
                R"((?:鼓膜)?穿孔[^。;\n]{0,16}(?:尚未|仍未|未)(?:自行)?(?:愈合|闭合)|(?:尚未|仍未|未)(?:自行)?(?:愈合|闭合)[^。;\n]{0,16}(?:鼓膜)?穿孔|(?:复查|复诊|复测|图像|影像|耳镜|内镜|检查|报告)[^。;\n]{0,48}(?:仍见|仍有|仍存在|显示|记载|提示|见)[^。;\n]{0,32}(?:左|右|双侧)?(?:鼓膜[^。;\n]{0,16})?穿孔)",
                1)
                .empty())
            continue;
        const Passage* anchor = nullptr;
        for (const auto& p : material.passages) {
            if (p.source != source.id || p.start >= end || p.start + length16(p.text) <= initial->start)
                continue;
            if (!material.inScope(p) || (anchor && anchor->event != p.event))
                return;
            if (!anchor)
                anchor = &p;
        }
        if (anchor) {
            auto quote = slice16(text, initial->start, end);
            if (length16(quote) <= 1000)
                add(evidence, *anchor, "clinical_finding", "外伤性鼓膜穿孔6周不能自行愈合", quote, "derived",
                    initial->start - anchor->start);
        }
        return;
    }
}
} // namespace

Material::Material(const std::vector<Source>& sources, const std::string& date) {
    for (const auto& source : sources) {
        std::string event;
        std::set<std::string> partialDates;
        bool historySection = false;
        bool recentAcuteEvent = false;
        const auto headings = matches(
            source.text,
            R"((?:^|\n)[ \t]*(既往史|既往病史|既往疾病史|既往损伤史|既往外伤史|现病史|主诉|病程记录|诊断|检查结果|影像学检查|体格检查|查体|治疗经过|手术史|出院记录|入院记录)[ \t]*:?[ \t]*(?=\n|$))");
        size_t headingIndex = 0;
        int priorHistoryStart = -1;
        for (const auto& m : matches(source.text, R"([^。！？!;\n?]+[?]?)")) {
            auto sentence = normalize(m.group[0]);
            if (sentence.empty())
                continue;
            if (!matches(
                     sentence,
                     R"(^(?:\([一二三四五六七八九十0-9]+\)\s*|[一二三四五六七八九十]+、)?【?(?:原鉴定意见|鉴定意见|鉴定结论|鉴定分析|分析说明|鉴定结果|鉴定标准|标准原文|条款原文|历史答案|既往病史|既往损伤史|既往史|家族史)(?:[:】]|$))",
                     1)
                     .empty())
                historySection = true;
            if (!matches(
                     sentence,
                     R"(^(?:\([一二三四五六七八九十0-9]+\)\s*|[一二三四五六七八九十]+、)?【?(?:现病史|主诉|病程记录|手术记录|入院记录|出院记录|诊断记录|检查结果|查体|影像报告|病历及相关材料摘要|法医临床检查|体格检查|诊断)(?:[:】]|$))",
                     1)
                     .empty())
                historySection = false;
            bool current = !historySection &&
                           !hasAny(sentence, {"《人体损伤程度鉴定标准》", "《人体损伤致残程度分级》", "条款规定",
                                              "条款要求", "标准规定", "鉴定意见称", "鉴定意见认为", "既往鉴定结论"});
            // A separately dated injury preceding an already described acute
            // episode belongs to history, even without the word 既往.
            const bool relativeHistory = recentAcuteEvent && !matches(sentence,
                    R"((?:[0-9]+|[一二两三四五六七八九十]+)年前(?:因|曾|患|发生|受|外伤|摔|跌|车祸))", 1).empty() &&
                !hasAny(sentence, {"本次", "此次", "当前"});
            if (relativeHistory)
                current = false;
            if (current && !historic(sentence) && !matches(sentence,
                    R"((?:外伤|受伤|事故|损伤)后[^。;\n]{0,60}(?:[0-9]+|[一二两三四五六七八九十]+)(?:小时|天|日))", 1).empty())
                recentAcuteEvent = true;
            const auto byte = m.group[0].find(sentence);
            const int offset = m.start + (byte == std::string::npos ? 0 : length16(m.group[0].substr(0, byte)));
            while (headingIndex < headings.size() && headings[headingIndex].end <= offset) {
                const auto& heading = headings[headingIndex++];
                priorHistoryStart =
                    contains(heading.group[1], "既往")
                        ? heading.start + length16(heading.group[0].substr(0, heading.group[0].find(heading.group[1])))
                        : -1;
            }
            int segment = 0;
            if (current && source.id == "description") {
                auto anchors = injuryAnchors(sentence);
                if (anchors.empty()) {
                    for (
                        const auto& a : matches(
                            sentence,
                            R"(([0-9]{1,2}月[0-9]{1,2}日)(?:又|再次|因|发生|不慎){0,3}(?:车祸|事故|受伤|摔伤|跌伤|撞伤|打伤))"))
                        partialDates.insert(a.group[1]);
                }
                if (partialDates.size() > 1 || (!partialDates.empty() && !datedEvents.empty()))
                    unresolvedLimbSources.insert(source.id);
                for (const auto& a : anchors) {
                    if (historic(contextAt(sentence, sentence.find(a.group[0]),
                                           sentence.find(a.group[0]) + a.group[0].size())))
                        continue;
                    auto key = injuryDate(a.group);
                    auto [it, inserted] = datedEvents.emplace(key, "E" + std::to_string(datedEvents.size() + 1));
                    if (!inserted)
                        continue;
                    eventStarts.emplace(offset + a.start, it->second);
                    if (!event.empty() && event != it->second && a.start > segment) {
                        passages.push_back({source.id, slice16(sentence, segment, a.start), event, offset + segment,
                                            current, priorHistoryStart});
                        segment = a.start;
                    }
                    event = it->second;
                }
                if (anchors.empty() && hasAny(sentence, {"另一次", "第二次事故", "再次受伤", "不同次外伤"}) &&
                    !historic(sentence)) {
                    unresolvedLimbSources.insert(source.id);
                    if (hasAny(sentence, {"另一次事故", "另一次外伤", "第二次事故", "再次受伤", "不同次外伤"}) &&
                        !hasAny(sentence, {"未再次受伤", "没有再次受伤", "否认再次受伤"}))
                        reviewReason = "材料提示另一次受伤事件且缺少可核对日期，需先确认本次评估范围。";
                }
                if (restrictedScope(sentence))
                    unresolvedLimbSources.insert(source.id);
            }
            passages.push_back({source.id, slice16(sentence, segment, length16(sentence)), event, offset + segment,
                                current, relativeHistory ? offset : priorHistoryStart});
        }
    }
    if (!date.empty()) {
        auto it = datedEvents.find(date);
        if (it != datedEvents.end())
            selectedEvent = it->second;
        else
            reviewReason = "所选受伤日期未能与原文中的受伤事件对应，需核实事件归属。";
    }
    if (reviewReason.empty() && selectedEvent.empty() && datedEvents.size() > 1)
        reviewReason = "材料涉及多个日期不同的受伤事件，当前事实未能可靠确定本次评估对象，需先核实事件归属。";
}
bool Material::inScope(const Passage& p) const {
    return p.current && (selectedEvent.empty() || p.event.empty() || p.event == selectedEvent);
}

static std::string recordedFactId(const Fact& fact) {
    // Trial evidence copies can append facts in different orders. Source
    // identity keeps a newly recorded witness stable across those copies.
    const auto key = Json::array({fact.field, fact.value, fact.evidence, fact.source, fact.event,
                                  fact.certainty, fact.side, fact.unit, fact.measurementAt, fact.injuryEntity,
                                  fact.aggregateRegion}).dump();
    return "W" + sha256(key).substr(0, 22);
}

std::string recordSemanticQuote(Evidence& evidence, const Material& material, const std::string& rawQuote,
                                const std::string& passageId, std::string* failureReason, bool functionalAbsence,
                                bool verifiedExclusion) {
    auto fail = [&](const char* reason) {
        if (failureReason) *failureReason = reason;
        return std::string{};
    };
    const auto quote = normalize(rawQuote);
    const bool explicitAbsence = functionalAbsence &&
        !matches(quote, R"((?:未见|未发现|未提示|无明显|无)(?:关节)?(?:功能障碍|功能受损|活动受限|活动障碍))", 1).empty();
    if (functionalAbsence && !explicitAbsence)
        return fail("functional_absence_unconfirmed");
    if (verifiedExclusion && (functionalAbsence || !negative(quote) || uncertain(quote)))
        return fail("exclusion_unconfirmed");
    if (length16(quote) < 2 || length16(quote) > 240)
        return fail("quote_length_invalid");
    if (!material.reviewReason.empty())
        return fail("event_scope_unresolved");
    if (failureReason) *failureReason = "quote_not_found";
    for (const auto& p : material.passages) {
        if ((verifiedExclusion && p.source != "description") || (!passageId.empty() && p.id() != passageId))
            continue;
        if (!material.inScope(p) || p.priorHistoryStart >= 0 ||
            (!material.selectedEvent.empty() && p.event != material.selectedEvent)) {
            if (failureReason) *failureReason = "quote_out_of_scope";
            continue;
        }
        const auto pos = p.text.find(quote);
        if (pos == std::string::npos)
            continue;
        bool disputed = false;
        for (const auto& f : evidence.facts) {
            if (f.certainty != "conflicted" || !(contains(f.evidence, quote) || contains(quote, f.evidence)) ||
                !std::any_of(f.refs.begin(), f.refs.end(), [&](const Json& r) {
                    return r.value("passageId", std::string{}) == p.id();
                }))
                continue;
            const bool linkedConflict = std::any_of(evidence.conflicts.begin(), evidence.conflicts.end(), [&](const Json& c) {
                return c.contains("factIds") && std::find(c.at("factIds").begin(), c.at("factIds").end(), Json(f.id)) != c.at("factIds").end();
            });
            // An unlinked model conflict on a whole passage does not identify
            // which assertion is disputed. Recheck a strictly narrower quote
            // against every in-scope occurrence before accepting it separately.
            if (!linkedConflict && f.evidence != quote && contains(f.evidence, quote)) {
                bool opposing = false;
                for (const auto& other : material.passages) {
                    if (!material.inScope(other)) continue;
                    // Without a linked conflict the disputed concept is unknown.
                    // Any explicit uncertainty or negation can be a paraphrased
                    // counterstatement, so retain review in that case.
                    opposing |= negative(other.text) || uncertain(other.text);
                    for (auto at = other.text.find(quote); at != std::string::npos; at = other.text.find(quote, at + quote.size())) {
                        const auto local = contextAt(other.text, at, at + quote.size());
                        opposing |= negative(local) || uncertain(local) || historic(local) || otherSubject(local) || restrictedScope(local);
                    }
                }
                if (!opposing) continue;
            }
            disputed = true;
        }
        if (disputed) {
            if (failureReason) *failureReason = "quote_conflicted";
            continue;
        }
        const auto context = contextAt(p.text, pos, pos + quote.size());
        if (historic(context) || (negative(context) && !explicitAbsence && !verifiedExclusion) ||
            (verifiedExclusion && (!negative(context) || uncertain(context))) ||
            (explicitAbsence && hasAny(context, {"并非", "不能说", "不能排除", "不排除", "无法排除",
                                                 "未见无", "未发现无", "未提示无", "不能认为无"})) ||
            uncertain(context) || riskQualified(context, quote) ||
            otherSubject(context) || restrictedScope(context)) {
            if (failureReason)
                *failureReason = historic(context) ? "quote_historical" : negative(context) ? "quote_negative" :
                    (uncertain(context) || riskQualified(context, quote)) ? "quote_uncertain" :
                    otherSubject(context) ? "quote_other_subject" : "quote_out_of_scope";
            continue;
        }
        const Fact* existing = nullptr;
        std::set<std::string> entities;
        std::set<std::string> containedEntities;
        Strings parents;
        // An explicit causal statement can identify its cause even when the
        // extractor did not assign an injury ID. Keep only a unique maximal
        // clinical quotation before the causal connector.
        std::set<std::string> causes;
        Strings causeIds;
        const auto links = matches(quote, R"(导致|引起|造成|(?<=损伤)致|(?<=骨折)致|遗留|继发)");
        const auto causePrefix = links.size() == 1 &&
            !hasAny(quote, {",", "，", "。", ";", "；", "另见", "另有", "分别"})
            ? slice16(quote, 0, links.front().start) : std::string{};
        for (const auto& fact : evidence.facts) {
            if (!fact.eligible || fact.evidence.empty() ||
                !std::any_of(fact.refs.begin(), fact.refs.end(), [&](const Json& ref) {
                    return ref.value("passageId", std::string{}) == p.id();
                }))
                continue;
            if (!causePrefix.empty() && fact.source == p.source && fact.event == p.event &&
                (fact.field == "diagnosis" || fact.field == "clinical_finding" || fact.field == "imaging_finding" ||
                 fact.field == "injury_type") && fact.evidence.size() < quote.size() && contains(causePrefix, fact.evidence)) {
                causes.insert(fact.evidence);
                appendUnique(causeIds, fact.id);
            }
            bool grounded = contains(quote, fact.evidence);
            if (!grounded && !fact.injuryEntity.empty() && contains(fact.evidence, quote) &&
                fact.attributes.contains("anatomy") && fact.attributes.at("anatomy").is_string() &&
                fact.attributes.contains("injury") && fact.attributes.at("injury").is_string()) {
                const auto site = fact.attributes.at("anatomy").get<std::string>();
                const auto injury = fact.attributes.at("injury").get<std::string>();
                grounded = !site.empty() && !injury.empty() && contains(quote, site) && contains(quote, injury);
            }
            if (grounded && !fact.injuryEntity.empty()) {
                containedEntities.insert(fact.injuryEntity);
                appendUnique(parents, fact.id);
            }
            if (!verifiedExclusion && fact.evidence == quote && (!explicitAbsence || fact.field == "functional_absence")) {
                if (!fact.injuryEntity.empty())
                    entities.insert(fact.injuryEntity);
                if (!existing || (!fact.injuryEntity.empty() && existing->injuryEntity.empty()))
                    existing = &fact;
            }
        }
        entities.insert(containedEntities.begin(), containedEntities.end());
        if (entities.size() > 1)
            return fail("quote_multiple_injuries");
        std::set<std::string> maximal = causes;
        for (const auto& a : causes)
            for (const auto& b : causes)
                if (a != b && contains(b, a)) maximal.erase(a);
        if (maximal.size() == 1)
            for (const auto& id : causeIds)
                for (const auto& f : evidence.facts)
                    if (f.id == id && f.evidence == *maximal.begin()) {
                        appendUnique(parents, id);
                        break;
                    }
        if (existing) {
            auto& fact = evidence.facts[size_t(existing - evidence.facts.data())];
            if (maximal.size() == 1)
                for (const auto& id : causeIds)
                    if (id != fact.id)
                        for (const auto& f : evidence.facts)
                            if (f.id == id && f.evidence == *maximal.begin()) appendUnique(fact.parents, id);
            return existing->id;
        }
        if (containedEntities.size() != 1 && maximal.size() != 1)
            parents.clear();
        const auto before = evidence.facts.size();
        auto& fact = add(evidence, p, explicitAbsence ? "functional_absence" : "clinical_finding", quote, quote,
                         verifiedExclusion ? "excluded" : "reported",
                         length16(p.text.substr(0, pos)), {}, {}, {}, -1, FactOrigin::Model);
        fact.parents = std::move(parents);
        // A longer quote may contain an already identified injury. Preserve
        // that link only within one statement and when the entity is unique.
        if (containedEntities.size() == 1 && !hasAny(quote, {"。", "；", ";", "另见", "另有", "分别"}))
            fact.injuryEntity = *containedEntities.begin();
        if (evidence.facts.size() != before) fact.id = recordedFactId(fact);
        if (!fact.eligible && !verifiedExclusion)
            return fail("quote_not_grade_eligible");
        return fact.id;
    }
    return {};
}

std::string recordVerifiedMeasurement(Evidence& evidence, const Passage& passage, const Json& predicate,
                                      const std::string& quote, double value, const std::string& parent) {
    const auto pos = passage.text.find(quote);
    if (pos == std::string::npos || parent.empty())
        return {};
    std::string entity;
    for (const auto& fact : evidence.facts)
        if (fact.id == parent && fact.eligible) {
            entity = fact.injuryEntity;
            break;
        }
    const auto before = evidence.facts.size();
    auto& fact = add(evidence, passage, predicate.at("field").get<std::string>(), value, quote, "derived",
                     length16(passage.text.substr(0, pos)), value, predicate.at("unit").get<std::string>(),
                     {}, -1, FactOrigin::Model);
    if (predicate.contains("scope") && predicate.at("scope").is_string())
        fact.aggregateRegion = predicate.at("scope").get<std::string>();
    if (!entity.empty() && fact.injuryEntity.empty())
        fact.injuryEntity = entity;
    if (fact.id != parent)
        appendUnique(fact.parents, parent);
    if (evidence.facts.size() != before) fact.id = recordedFactId(fact);
    return fact.eligible ? fact.id : std::string{};
}

Evidence verify(const Material& material, const std::vector<Source>& sources, const Json& extractions, bool compact,
                const Catalog* literalCatalog) {
    Evidence out;
    appendUnique(out.reviewReasons, material.reviewReason);
    std::map<std::string, const Source*> bySource;
    for (const auto& source : sources)
        bySource.emplace(source.id, &source);
    // The catalog indexes complete literal findings once at load time.
    const std::set<std::string> noLiterals;
    const auto& literalFindings = literalCatalog ? literalCatalog->literalFindings : noLiterals;
    for (const auto& p : material.passages) {
        const auto& source = *bySource.at(p.source);
        Observation observation{p, out, source};
        if (!p.current) {
            observation.ribs();
            continue;
        }
        if (!literalFindings.empty() && p.priorHistoryStart < 0 && !restrictedScope(p.text)) {
            // Probe only terms beginning at a character in this passage.
            // Preserve catalog order when recording the matches.
            std::set<std::string> present;
            for (size_t pos = 0; pos < p.text.size();) {
                size_t end = pos + 1;
                while (end < p.text.size() && (static_cast<unsigned char>(p.text[end]) & 0xc0) == 0x80)
                    ++end;
                const auto prefix = p.text.substr(pos, end - pos);
                for (auto it = literalFindings.lower_bound(prefix);
                     it != literalFindings.end() && it->compare(0, prefix.size(), prefix) == 0; ++it)
                    if (p.text.compare(pos, it->size(), *it) == 0)
                        present.insert(*it);
                pos = end;
            }
            for (const auto& term : present) {
                for (auto pos = p.text.find(term); pos != std::string::npos; pos = p.text.find(term, pos + term.size())) {
                    const auto context = contextAt(p.text, pos, pos + term.size());
                    if (historic(context) || negative(context) || uncertain(context) || otherSubject(context))
                        continue;
                    const auto start = p.text.rfind(context, pos);
                    if (start != std::string::npos &&
                        matches(p.text.substr(start, pos - start),
                                R"((?:无(?!名)|非|未见|未发现|否认|排除|不伴|不支持)(?:明显|明确|相关|任何|确切|证据|提示|发现|见|有){0,3}$)", 1).empty())
                        add(out, p, "clinical_finding", term, context, "reported", length16(p.text.substr(0, start)));
                }
            }
        }
        if (length16(p.text) <= 1000 && !restrictedScope(p.text) &&
            !hasAny(p.text, {"另一次", "另一起", "不同次", "再次受伤"}) &&
            matches(p.text,
                    R"([0-9]{1,2}月[0-9]{1,2}日(?:又|再次|因|发生|不慎){0,4}(?:车祸|事故|受伤|摔伤|跌伤|撞伤))", 2)
                    .size() < 2) {
            observation.teeth();
            if (p.source == "description") {
                Passage scoped = p;
                const auto anchors = injuryAnchors(p.text);
                bool allowed = !material.unresolvedLimbSources.count(p.source);
                if (!anchors.empty() && contains(firstChars(p.text, anchors[0].start), ",")) {
                    auto before = firstChars(p.text, anchors[0].start);
                    allowed &= matches(before, R"((?:肱骨|桡骨|尺骨|股骨|胫骨|腓骨).{0,16}骨折)", 1).empty();
                    scoped.start += anchors[0].start;
                    scoped.text = slice16(p.text, anchors[0].start, length16(p.text));
                }
                Observation{scoped, out, source}.fractures(allowed);
            }
            observation.chestAndAbdomen();
        }
        observation.ribs();
        observation.diagnoses();
        observation.orbitalWalls();
        observation.measurements(compact);
    }
    // A joint examination can place the measured loss after the range of
    // motion, in the same sentence or the immediately following one.
    for (size_t i = 0; i < material.passages.size(); ++i) {
        const auto& p = material.passages[i];
        if (p.source != "description" || !material.inScope(p)) continue;
        const auto loss = matches(p.text, R"((?:该)?关节功能丧失\s*([0-9]+(?:\.[0-9]+)?)\s*%$)", 1);
        if (loss.size() != 1) continue;
        const auto& reading = loss.front();
        const Passage* scope = &p;
        std::string context = slice16(p.text, 0, reading.start);
        const auto directJoints = matches(p.text, R"((?:[左右]侧?)?(?:肩|肘|腕|髋|膝|踝)关节)");
        const bool direct = directJoints.size() == 1 && directJoints.front().start <= reading.start &&
            directJoints.front().end == reading.start + length16("关节");
        if (direct) context = p.text;
        if (context.empty() && i > 0) {
            const auto& previous = material.passages[i - 1];
            if (previous.source != p.source || previous.event != p.event || !material.inScope(previous) ||
                previous.start + length16(previous.text) + 1 != p.start) continue;
            scope = &previous;
            context = previous.text;
        }
        if (historic(context) || uncertain(context) || negative(context) || otherSubject(context) ||
            (!direct && !hasAny(context, {"关节活动度", "关节活动范围", "关节功能检查"}))) continue;
        const auto joints = matches(context, R"((?:[左右]侧?)?(?:肩|肘|腕|髋|膝|踝)关节)");
        if (joints.size() != 1) continue;
        const double value = std::strtod(loss[0].group[1].c_str(), nullptr);
        if (value < 0 || value > 100) continue;
        auto& fact = add(out, p, "joint_function_loss_percent", value, reading.group[0], "derived", reading.start, value, "%",
                         {}, -1, FactOrigin::Parser, joints[0].group[0]);
        fact.attributes["anatomy"] = joints[0].group[0];
        fact.refs.push_back(ref(*scope, context, 0));
    }
    for (const auto& source : sources) {
        recordWoundTotals(out, source);
        recordTympanicFollowup(out, material, source);
    }
    for (const auto& p : material.passages) {
        if (!p.current || p.source != "description")
            continue;
        for (const auto& anchor : injuryAnchors(p.text)) {
            auto date = injuryDate(anchor.group);
            auto event = material.datedEvents.find(date);
            if (event != material.datedEvents.end() && material.eventStarts.count(p.start + anchor.start)) {
                auto dated = p;
                dated.event = event->second;
                const auto cite = quotedClause(bySource.at(p.source)->text,
                    {{anchor.group[0]}, p.start + anchor.start, p.start + anchor.end});
                add(out, dated, "injury_date", date, cite.group[0], "reported", cite.start - p.start);
            }
        }
    }
    int proposed = 0;
    size_t batchIndex = 0;
    for (const auto& batch : extractions) {
        const auto batchId = std::to_string(batchIndex++);
        const auto& data = batch.at("output");
        std::map<std::string, Strings> localIds;
        for (const auto& raw : data.at("facts")) {
            const auto proposedQuote = raw.at("evidence").get<std::string>();
            const auto fullQuote = normalize(proposedQuote);
            std::string field = canonicalField(raw.at("field")), quote = fullQuote, certainty = raw.at("certainty");
            auto source = batch.at("sourceId").get<std::string>();
            const auto sourceKind = source == "all"           ? raw.at("source").get<std::string>()
                                    : source == "description" ? "description"
                                                              : "image";
            bool ownedField = field.rfind("scoped_", 0) == 0 || field == "measurement";
            Strings ids;
            std::string reason = "evidence_not_found";
            bool invalidEvidence = false;
            // Passages omit the final full stop. Keep the submitted quotation in the audit and the source link.
            while (quote.size() >= 3 && quote.compare(quote.size() - 3, 3, "。") == 0)
                quote.resize(quote.size() - 3);
            if (raw["source"] != sourceKind)
                reason = "source_reference_invalid";
            else if (ownedField || field.empty() || quote.empty())
                reason = "canonicalization_rejected";
            else
                for (const auto& p : material.passages) {
                    if (source == "all" ? (p.source == "description") != (sourceKind == "description")
                                        : p.source != source)
                        continue;
                    const auto& sourceText = bySource.at(p.source)->text;
                    for (size_t pos = p.text.find(quote); pos != std::string::npos;
                         pos = p.text.find(quote, pos + quote.size())) {
                        const auto quoteAt = p.start + length16(p.text.substr(0, pos));
                        if (quote != fullQuote &&
                            slice16(sourceText, quoteAt, quoteAt + length16(fullQuote)) != fullQuote)
                            continue;
                        auto context = contextAt(p.text, pos, pos + quote.size());
                        if (!p.current || historic(context) || otherSubject(context) || restrictedScope(context)) {
                            reason = "out_of_scope";
                            continue;
                        }
                        std::string state = certainty;
                        if (uncertain(context))
                            state = "uncertain";
                        else if (negative(context))
                            state = "excluded";
                        else if (certainty == "excluded")
                            state = "uncertain";
                        else if (certainty == "unknown" && raw["value"].is_string() &&
                                 !normalize(raw["value"].get<std::string>()).empty() &&
                                 contains(quote, normalize(raw["value"].get<std::string>())) &&
                                 !otherSubject(context) && !restrictedScope(context) &&
                                 matches(context, R"((?:若|假如|如有|拟|计划|建议|待|非))", 1).empty()) {
                            // The source explicitly reports the literal value.
                            // Preserve the model's uncertainty separately.
                            state = "reported";
                        }
                        static const std::set<std::string> clinicalFields = {"clinical_finding",
                                                                             "diagnosis",
                                                                             "treatment",
                                                                             "symptom",
                                                                             "imaging_finding",
                                                                             "injury_type",
                                                                             "functional_impairment",
                                                                             "injury_date"};
                        auto name = clinicalFields.count(field) ? field : std::string("clinical_finding");
                        auto cite = quotedClause(sourceText, {{quote}, quoteAt, quoteAt + length16(quote)});
                        if (field == "dental_loss_count") {
                            if (quotedDentalCount(cite.group[0], raw["value"])) {
                                auto before = out.facts.size();
                                auto& f = add(out, p, field, raw["value"], cite.group[0], state, cite.start - p.start,
                                              raw["value"].get<double>(), "枚");
                                if (before != out.facts.size())
                                    f.origin = FactOrigin::Model;
                                appendUnique(ids, f.id);
                            } else {
                                invalidEvidence = true;
                                reason = "canonicalization_rejected";
                            }
                            continue;
                        }
                        if ((field == "age_at_injury_years" || field == "age_at_assessment_years") &&
                            raw["value"].is_number() && !otherSubject(context)) {
                            auto linked = p;
                            auto at = length16(p.text.substr(0, p.text.rfind(context, pos)));
                            auto& f = add(out, linked, field, raw["value"], context, state, at);
                            f.origin = FactOrigin::Model;
                            f.eventFromExtraction = !p.event.empty() && p.event.front() != 'U';
                            appendUnique(ids, f.id);
                            continue;
                        }
                        if (!raw["value"].is_string()) {
                            for (const auto& parsed : out.facts) {
                                if (parsed.source == p.source && parsed.event == p.event && parsed.field == field &&
                                    parsed.value == raw["value"] &&
                                    (contains(quote, parsed.evidence) || contains(parsed.evidence, quote)))
                                    appendUnique(ids, parsed.id);
                            }
                            if (ids.empty())
                                reason = "canonicalization_rejected";
                            continue;
                        }
                        auto value = raw["value"].get<std::string>();
                        if ((field == "diagnosis" || field == "imaging_finding") &&
                            !contains(cite.group[0], normalize(value))) {
                            if (!supportsDiagnosis(normalize(value), cite.group[0])) {
                                invalidEvidence = true;
                                reason = "canonicalization_rejected";
                                continue;
                            }
                        } else if (!contains(quote, normalize(value)) && field != "diagnosis" &&
                                   field != "imaging_finding") {
                            if (field == "treatment" && contains(quote, "脾部分切除术"))
                                value = "partial_splenectomy";
                            else
                                value = quote;
                        }
                        auto linked = p;
                        auto excerpt = quote;
                        auto at = length16(p.text.substr(0, pos));
                        if (field != "fracture_site_count" && !context.empty() && length16(context) <= 1000) {
                            excerpt = context;
                            at = length16(p.text.substr(0, p.text.rfind(context, pos)));
                        }
                        if (quote != fullQuote || field == "diagnosis" || field == "imaging_finding") {
                            excerpt = cite.group[0];
                            at = cite.start - p.start;
                        }
                        const auto before = out.facts.size();
                        auto& fact = add(out, linked, name, value, excerpt, state, at);
                        if (certainty == "unknown" && state == "reported")
                            fact.assertedCertainty = certainty;
                        if (raw.contains("dimensions") && raw["dimensions"].is_object()) {
                            static const std::set<std::string> dimensions = {
                                "anatomy", "injury", "magnitude", "function", "temporal", "causality"};
                            for (const auto& item : raw["dimensions"].items())
                                if (dimensions.count(item.key()) && item.value().is_string()) {
                                    auto text = normalize(item.value().get<std::string>());
                                    if (!text.empty() && contains(fact.evidence, text))
                                        fact.attributes[item.key()] = text;
                                }
                        }
                        if (out.facts.size() > before) {
                            fact.origin = FactOrigin::Model;
                            fact.eventFromExtraction = !p.event.empty() && p.event.front() != 'U';
                        }
                        appendUnique(ids, fact.id);
                        if (hasAny(quote, {"肋骨", "肋骨折"}) && contains(quote, "骨折"))
                            for (const auto& item : out.facts)
                                if (item.source == p.source && item.event == linked.event && item.certainty == state &&
                                    item.evidence == excerpt &&
                                    (item.field == "injury_type" || item.field == "laterality" ||
                                     item.field == "anatomical_site" || item.field == "fractured_rib_numbers" ||
                                     item.field == "fracture_site_count" || item.field == "fractured_rib_count"))
                                    appendUnique(ids, item.id);
                    }
                }
            bool eligible = std::any_of(out.facts.begin(), out.facts.end(), [&](const Fact& f) {
                return f.eligible && std::find(ids.begin(), ids.end(), f.id) != ids.end();
            });
            ++proposed;
            std::string rawId = raw.value("id", "raw-" + std::to_string(proposed));
            for (const auto& id : ids) {
                appendUnique(localIds[rawId], id);
                auto& record = out.facts[std::stoul(id.substr(1)) - 1];
                appendUnique(record.sourceFactIds, rawId);
                if (raw.contains("injuryId") && raw["injuryId"].is_string()) {
                    const auto injury = raw["injuryId"].get<std::string>();
                    if (!matches(injury, R"(^I[1-9][0-9]{0,3}$)", 1).empty() && record.injuryEntity.empty())
                        record.injuryEntity = source + ":" + batchId + ":" + injury;
                }
            }
            if (out.audit.size() < 400)
                out.audit.push_back({{"rawFactId", rawId},
                                     {"proposedField", raw.at("field")},
                                     {"field", field},
                                     {"proposedValue", raw["value"]},
                                     {"certainty", certainty},
                                     {"source", sourceKind},
                                     {"evidence", proposedQuote},
                                     {"status", ids.empty() ? "excluded" : "normalized"},
                                     {"reasonCode", ids.empty() ? Json(reason) : Json(nullptr)},
                                     {"normalizedFactIds", ids},
                                     {"gradeEligible", eligible}});
            if (invalidEvidence || (ids.empty() && (reason == "evidence_not_found" || quote.empty())))
                appendUnique(out.warnings, "事实提取中有内容缺少可回查原文，已忽略，未作为评估依据。");
        }
        for (const auto& missing : data["missingMaterials"])
            if (out.missing.size() < 20)
                appendUnique(out.missing, missingMaterial(missing));
        for (const auto& conflict : data["conflicts"]) {
            Strings ids;
            for (const auto& refId : conflict["factIds"]) {
                auto it = localIds.find(refId.get<std::string>());
                if (it != localIds.end())
                    for (const auto& id : it->second)
                        appendUnique(ids, id);
            }
            if (ids.size() >= 2) {
                out.conflicts.push_back({{"factIds", ids}, {"reason", conflict["reason"]}});
            }
        }
        if (data["requiresReview"] == true && out.conflicts.empty())
            appendUnique(out.warnings, "模型提示复核，未提供可关联的矛盾事实。");
    }
    resolveSourceReferences(out, sources);
    for (const auto& source : sources)
        linkSourceEvents(out, material, source);
    if (!material.selectedEvent.empty()) {
        std::set<std::string> outside;
        for (auto& fact : out.facts) {
            if (fact.event == material.selectedEvent || !fact.eligible)
                continue;
            // Undated observations can remain in the source for review, but
            // cannot establish a condition for a specifically selected event.
            fact.eligible = false;
            fact.certainty = fact.event.empty() || fact.event.front() == 'U' ? "unknown" : "out_of_scope";
            outside.insert(fact.id);
        }
        for (auto& audit : out.audit)
            if (audit.value("gradeEligible", false) && audit.contains("normalizedFactIds")) {
                const auto& ids = audit.at("normalizedFactIds");
                if (!ids.empty() && std::all_of(ids.begin(), ids.end(), [&](const Json& id) {
                        return id.is_string() && outside.count(id.get<std::string>());
                    })) {
                    audit["gradeEligible"] = false;
                    audit["reasonCode"] = "event_out_of_scope";
                }
            }
    }
    recordLongBoneFractureCounts(out, material);
    mergeClinicalFindings(out);
    finalizeEvidence(out);
    return out;
}
} // namespace appraisal
