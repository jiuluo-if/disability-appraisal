"""脱离模型服务的历史 A/B 规则参考；只构造消息和校验结果。"""
import argparse
import json
import sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from clause_retriever_ref import load_catalog, retrieve, format_clauses

STATUSES = ('grade', 'not_minor', 'insufficient')
STR = {'type': 'string'}
NULLABLE_STR = {'type': ['string', 'null']}
ARR_STR = {'type': 'array', 'items': STR}
STATUS = {'type': 'string', 'enum': list(STATUSES)}
STATUS_MAP = {'可以定级': 'grade', '不构成轻微伤': 'not_minor', '材料不足': 'insufficient'}
STATE_MAP = {'已满足': 'satisfied', '明确排除': 'excluded', '缺证据': 'missing_evidence'}
CONDITION_MAP = {'已满足': 'satisfied', '部分满足': 'partial', '缺少依据': 'missing', '与材料矛盾': 'contradicted', '无依据': 'no_anchor'}
STATUS_CN = {'type': 'string', 'enum': list(STATUS_MAP)}
CERTAINTY = ('confirmed', 'suspected', 'excluded', 'history_old')
CONDITION = ('satisfied', 'partial', 'missing', 'contradicted', 'no_anchor')

def obj_schema(props):
    return {'type': 'object', 'properties': props, 'required': list(props), 'additionalProperties': False}
INJURY_SCHEMA = obj_schema({'quote': STR, 'date': STR, 'side': STR, 'site': STR, 'finding': STR, 'value_unit': STR, 'certainty': {'type': 'string', 'enum': list(CERTAINTY)}})
INDEX_SCHEMA = obj_schema({'injuries': {'type': 'array', 'items': INJURY_SCHEMA}, 'missing_items': ARR_STR, 'chapters': {'type': 'array', 'items': {'type': 'string', 'enum': ['5.%d' % n for n in range(1, 13)]}}, 'special_signals': ARR_STR})
CHECK_ITEM = obj_schema({'sub_id': STR, 'clause_id': STR, 'clause_requirement': STR, 'evidence_quote': STR, 'evidence_fact': STR, 'reason': STR, 'state': {'type': 'string', 'enum': list(STATE_MAP)}})
CHECK_SCHEMA = obj_schema({'checks': {'type': 'array', 'items': CHECK_ITEM, 'minItems': 1, 'maxItems': 6}, 'initial_result': obj_schema({'reasoning_summary': STR, 'status': STATUS_CN, 'initial_primary_clause': NULLABLE_STR, 'summary': STR})})
A_PROPS = {'dev_id': STR, 'status': STATUS, 'grade': NULLABLE_STR, 'primary_clause': NULLABLE_STR, 'other_clauses': ARR_STR, 'evidence_quote': STR, 'condition_check': {'type': 'string', 'enum': list(CONDITION)}, 'review_notes': STR}
FINAL_PROPS = {'dev_id': STR, 'audit_quote_exists': STR, 'audit_numbers_and_nature': STR, 'audit_missed_heavier_or_missing': STR, 'review_notes': STR, 'evidence_quote': STR, 'condition_check': {'type': 'string', 'enum': list(CONDITION_MAP)}, 'status': STATUS_CN, 'primary_sub_id': NULLABLE_STR, 'other_clauses': ARR_STR, 'needs_human_review': {'type': 'boolean'}, 'human_review_reason': STR}
SCHEMAS = {'a': obj_schema(A_PROPS), 'index': INDEX_SCHEMA, 'check': CHECK_SCHEMA, 'final': obj_schema(FINAL_PROPS)}
RULES_A = '仅依据材料和标准。grade：有充分证据满足对应条款，给等级及主要条款；\nnot_minor：有充分证据排除可适用的轻微伤及以上门槛，不能仅因找不到满足条款就判不构成；\ninsufficient：缺关键测量、复查、因果或其他必要材料，无法判断。不得把复查算作另一处伤；未见记载不是排除；初诊怀疑不是确诊。保留部位、侧别、时间和数值单位。evidence_quote 必须只抄写完整材料中支持主结论的最短连续单句或短语（通常 6–25 字，原样逐字照抄），严禁改写或拼合两处文字。'
FINAL_FORMAT_A = '输出 JSON 必须恰有以下字段：dev_id 字符串、status（grade/not_minor/insufficient）、grade（标准等级字符串或null）、primary_clause（合法条款号或null）、other_clauses（合法条款号字符串数组）、evidence_quote（材料中非空逐字原句）、condition_check（satisfied/partial/missing/contradicted/no_anchor）、review_notes（非空字符串）。grade状态须有合法等级和对应条款；其他状态的grade与primary_clause为null。'
BOUNDARY = '三类结论界线：①「不构成轻微伤」：对应部位已做客观查体或检查且明确正常或阴性，或明确测得伤情低于轻微伤门槛且无待确诊疑伤，已构成充分排除，不能仅因未做更高级检查判「材料不足」。②「材料不足」：确实缺少决定最终等级的关键数值、影像确诊、治疗后功能评定/复查、因果/时限信息，或完全无客观查体；特别是当病历已明确记载可能构成更重等级的伤情或症状、却缺少该伤定级必需的复查/功能/测量/确诊证据（核对表中更重等级条款呈「缺证据」）时，严禁用伴随的轻微伤（如一般头痛头晕/头部外伤后神经症状、轻微体表擦挫伤）抢先定低等级，必须判「材料不足」。③「可以定级」：已确诊损伤满足国标条款，且病历中没有明确记载“疑似更重伤待确诊”或“已见更重伤情但缺关键测量/复查/功能评定”时，不得凭空假设未记载的更重伤或无关面积数值，应按已满足的最高确诊条款直接判「可以定级」。'
CORE_RULES = '仅依据完整材料与提供的标准，不得编造。未记载不是排除，初诊怀疑不是确诊，复查同一损伤不重复计算；保留时间、侧别、部位、单位及确定性。部位专用条款与体表通用条款都应核查，符合条件时优先适用部位专用条款；多条均满足时按标准择重。严格区分医学损伤性质，严格比较具体数值与条款门槛大小（“以上”含本数，未达门槛不得套用）。evidence_quote 必须只抄写完整材料中支持主结论的最短连续单句或短语（通常 6–25 字，原样逐字照抄），严禁改写、增删字词或把不同位置的两处文字用逗号自行拼成一句。' + BOUNDARY
INDEX_RULES = '通读完整材料，不参考具体条款。按字段顺序输出 JSON：injuries 每项先 quote 原文（只摘简短关键原句，不必抄长段），再 date、side、site、finding、value_unit、certainty；certainty 为 confirmed、suspected、excluded、history_old。同一伤情的多次复查请合并为一项记录，避免冗长重复。missing_items 写出缺少的材料；正常查体或明确排除无损伤的部位，不要选入 chapters（可按 excluded 记录或略过）；chapters 只选存在实际伤情、体征或待查症状的章节（通常1–3章），禁止勾选无关章节；special_signals 记录需要复核的情况。quote 必须逐字来自材料。章节对照：5.1颅脑脊髓、5.2面部耳廓、5.3听器听力、5.4视器视力、5.5颈部、5.6胸部、5.7腹部、5.8盆部会阴、5.9脊柱四肢、5.10手、5.11体表、5.12其他。'
CHECK_RULES = '只能从下方「候选条款」列表中选最相关的 1 至 6 项核对（严禁核对或编造候选列表之外的编号），包含需要排查的最近更重一级。逐项依次写 sub_id（照抄候选方括号内的小项编号，如 5.2.4.o#1）、clause_id（该小项去掉 #数字 后的正式条款号，如 5.2.4.o）、clause_requirement（忠实摘录该小项原文和门槛，不得编造）、evidence_quote、evidence_fact、reason（比较数值大小与医学性质，区分不满足与缺证据）、state（已满足/明确排除/缺证据）。initial_result 按 reasoning_summary、status、initial_primary_clause、summary 顺序输出，status 为 可以定级/不构成轻微伤/材料不足。' + BOUNDARY
FINAL_RULES = '独立复核完整材料、候选原子小项、活跃伤情与前一步逐项核对事实；不得将前一步的状态当作最终结论。先核查引文、数字、医学性质，并重点核查是否存在“病历已记载较重伤情但缺复查/功能/确诊证据”导致不能用伴随轻微伤抢先定级的情况；同时不能对明确查体正常或仅确诊单一小伤的部位无端假设缺失检查。引用的条款号和条款内容必须与候选原文一致。按字段顺序输出 dev_id、audit_quote_exists、audit_numbers_and_nature、audit_missed_heavier_or_missing、review_notes、evidence_quote、condition_check、status、primary_sub_id、other_clauses、needs_human_review、human_review_reason；status 为 可以定级/不构成轻微伤/材料不足；condition_check 为 已满足/部分满足/缺少依据/与材料矛盾/无依据。可以定级时在 primary_sub_id 中填入所满足的最重原子小项编号（如 5.6.5.a#1），不要写中文条文；非定级时填 null。evidence_quote 必须只抄写完整材料中支持主结论的最短连续单句或短语（通常 6–25 字，原样逐字照抄），严禁改写、增删字词或把不同位置的两处文字用逗号自行拼成一句。转人工与材料不足不同。other_clauses 只填同样已满足的其他正式条款号（不得填主条款，也不得填已排除或缺证据的条款；无其他已满足条款或非定级时一律填 []）。' + BOUNDARY

def dump(obj):
    return json.dumps(obj, ensure_ascii=False, separators=(',', ':'))

def messages_a(statement, compact):
    return [{'role': 'system', 'content': '你是严谨的标准条款核查助手。' + RULES_A + '\n完整国标（31条总则与390条条款）：\n' + compact + '\n' + FINAL_FORMAT_A}, {'role': 'user', 'content': '完整材料：\n' + statement}]

def messages_index(statement):
    return [{'role': 'system', 'content': CORE_RULES + '\n' + INDEX_RULES}, {'role': 'user', 'content': '完整材料：\n' + statement}]

def messages_check(statement, idx, retrieval):
    return [{'role': 'system', 'content': CORE_RULES + '\n' + CHECK_RULES}, {'role': 'user', 'content': '完整材料：\n' + statement + '\n伤情索引：\n' + dump(idx) + '\n候选条款：\n' + format_clauses(retrieval['clauses'])}]

def messages_final(statement, idx, retrieval, facts):
    active = [x for x in idx['injuries'] if x['certainty'] not in ('excluded', 'history_old')]
    return [{'role': 'system', 'content': CORE_RULES + '\n' + FINAL_RULES}, {'role': 'user', 'content': '完整材料：\n' + statement + '\n候选原子小项：\n' + format_clauses(retrieval['clauses']) + '\n活跃伤情清单：\n' + dump(active) + '\n逐项核对事实（须独立复核）：\n' + dump(facts)}]

def _norm_null_str(val):
    if isinstance(val, str) and val.strip().lower() in ('', 'null', 'none'):
        return None
    return val

def final_schema(obj, bid, arm, statement, catalog, sub_catalog=None, audit=None):
    expected = set(A_PROPS if arm == 'a' else FINAL_PROPS)
    if not isinstance(obj, dict) or set(obj) != expected:
        raise ValueError('final_field_mismatch')
    result = dict(obj)
    result['dev_id'] = bid
    legal = {c['id']: c['grade'] for c in catalog['standard']['clauses']}
    if arm == 'a':
        if result['status'] != 'grade':
            if isinstance(result['grade'], str) and _norm_null_str(result['grade']) is None:
                result['grade'] = None
            if isinstance(result['primary_clause'], str) and _norm_null_str(result['primary_clause']) is None:
                result['primary_clause'] = None
    if arm == 'b':
        if result['status'] not in STATUS_MAP:
            raise ValueError('invalid_status')
        if result['condition_check'] not in CONDITION_MAP:
            raise ValueError('invalid_condition')
        result['status'] = STATUS_MAP[result['status']]
        result['condition_check'] = CONDITION_MAP[result['condition_check']]
        sid = result['primary_sub_id']
        if sid is not None and (not isinstance(sid, str)):
            raise ValueError('invalid_sub_id_type')
        by_sub = {s['sub_id']: s for s in sub_catalog}
        if result['status'] == 'grade':
            if sid in by_sub:
                p = by_sub[sid]['clause_id']
                result['grade'] = legal[p]
            elif sid in legal:
                p = sid
                sid = None
                result['grade'] = legal[p]
                if audit is not None:
                    audit['primary_clause_given_instead_of_sub_id'] = True
            else:
                raise ValueError('invalid_primary_sub_id')
        else:
            if isinstance(sid, str) and _norm_null_str(sid) is None:
                sid = None
                if audit is not None:
                    audit['primary_sub_id_null_string_normalized'] = True
            if sid is not None:
                raise ValueError('non_grade_has_clause')
            p = None
            result['grade'] = None
        (result['primary_sub_id'], result['primary_clause']) = (sid, p)
        if type(result['needs_human_review']) is not bool or not isinstance(result['human_review_reason'], str):
            raise ValueError('bad_review')
        if not all((isinstance(result[k], str) and result[k].strip() for k in ('audit_quote_exists', 'audit_numbers_and_nature', 'audit_missed_heavier_or_missing'))):
            raise ValueError('bad_audit')
    if result['status'] not in STATUSES:
        raise ValueError('bad_status')
    if result['grade'] is not None and (not isinstance(result['grade'], str)):
        raise ValueError('bad_grade')
    if result['primary_clause'] is not None and (not isinstance(result['primary_clause'], str)):
        raise ValueError('bad_primary')
    if not isinstance(result['other_clauses'], list) or not all((isinstance(x, str) for x in result['other_clauses'])):
        raise ValueError('bad_other_clauses')
    if not all((isinstance(result[k], str) for k in ('evidence_quote', 'condition_check', 'review_notes'))):
        raise ValueError('bad_field_type')
    (p, other) = (result['primary_clause'], result['other_clauses'])
    if arm == 'b':
        normalized = [by_sub[c]['clause_id'] if c in by_sub else c for c in other]
        if any((c not in legal for c in normalized)):
            raise ValueError('bad_other_clauses')
        dropped_primary = sum((c == p for c in normalized))
        if audit is not None:
            audit['other_clauses_dropped_primary_dup'] = dropped_primary
        other = list(dict.fromkeys((c for c in normalized if c != p)))
        result['other_clauses'] = other
    if result['status'] == 'grade':
        if p not in legal or legal[p] != result['grade']:
            raise ValueError('grade_clause_mismatch')
    elif p is not None or result['grade'] is not None:
        raise ValueError('non_grade_has_clause')
    if len(set(other)) != len(other) or any((c not in legal or c == p for c in other)):
        raise ValueError('bad_other_clauses')
    if not result['evidence_quote'].strip() or result['evidence_quote'] not in statement:
        raise ValueError('quote_not_in_source')
    if result['condition_check'] not in CONDITION or not result['review_notes'].strip():
        raise ValueError('bad_condition_or_notes')
    return result

def validate_index(obj, statement, audit):
    if not isinstance(obj, dict) or set(obj) != set(INDEX_SCHEMA['properties']):
        raise ValueError('bad index')
    if not all((isinstance(obj[k], list) for k in obj)):
        raise ValueError('bad index arrays')
    if not all((isinstance(x, str) for k in ('missing_items', 'chapters', 'special_signals') for x in obj[k])):
        raise ValueError('bad index elements')
    if any((c not in ['5.%d' % n for n in range(1, 13)] for c in obj['chapters'])):
        raise ValueError('bad chapter')
    mismatches = 0
    for item in obj['injuries']:
        if not isinstance(item, dict) or set(item) != set(INJURY_SCHEMA['properties']):
            raise ValueError('bad injury')
        if not all((isinstance(v, str) for v in item.values())) or item['certainty'] not in CERTAINTY:
            raise ValueError('bad injury type')
        if item['quote'] and item['quote'] not in statement:
            mismatches += 1
    audit['index_quote_mismatch_count'] = mismatches
    return obj

def validate_check(obj, subs, audit):
    if not isinstance(obj, dict) or not isinstance(obj.get('checks'), list):
        raise ValueError('bad_checks')
    if not 1 <= len(obj['checks']) <= 6:
        raise ValueError('bad_check_count')
    lookup = {s['sub_id']: s for s in subs}
    by_clause = {}
    for s in subs:
        by_clause.setdefault(s['clause_id'], []).append(s['sub_id'])
    (seen, dup_count, dropped_non_cand, warnings, kept) = (set(), 0, 0, [], [])
    for raw_row in obj['checks']:
        if not isinstance(raw_row, dict) or set(raw_row) != set(CHECK_ITEM['properties']):
            raise ValueError('bad_check_fields')
        if not all((isinstance(v, str) for v in raw_row.values())):
            raise ValueError('bad_check_type')
        if raw_row['state'] not in STATE_MAP:
            raise ValueError('invalid_check_state')
        row = dict(raw_row)
        (sid, cid) = (row['sub_id'].strip(), row['clause_id'].strip())
        if sid in lookup:
            parent = lookup[sid]['clause_id']
            if cid == sid:
                row['clause_id'] = parent
                warnings.append('check_clause_normalized_from_sub_id')
            elif cid in lookup and lookup[cid]['clause_id'] != parent:
                row['sub_id'] = cid
                row['clause_id'] = lookup[cid]['clause_id']
                sid = cid
                warnings.append('check_sub_recovered_from_clause_id')
            elif cid != parent:
                row['clause_id'] = parent
                warnings.append('check_clause_forced_to_sub_parent')
        elif cid in lookup:
            row['sub_id'] = cid
            row['clause_id'] = lookup[cid]['clause_id']
            sid = cid
            warnings.append('check_sub_recovered_from_clause_id')
        elif sid in by_clause and len(by_clause[sid]) == 1:
            resolved = by_clause[sid][0]
            row['sub_id'] = resolved
            row['clause_id'] = sid
            sid = resolved
            warnings.append('check_sub_expanded_from_clause_id')
        else:
            dropped_non_cand += 1
            warnings.append('check_dropped_non_candidate')
            continue
        if sid in seen:
            dup_count += 1
        seen.add(sid)
        kept.append(row)
    if not kept:
        raise ValueError('invalid_check_sub_clause')
    audit['check_duplicate_sub_id_count'] = dup_count
    audit['check_dropped_non_candidate_count'] = dropped_non_cand
    initial = obj.get('initial_result')
    required = set(CHECK_SCHEMA['properties']['initial_result']['properties'])
    if not isinstance(initial, dict) or set(initial) != required:
        warnings.append('initial_fields_invalid')
    else:
        status = initial['status']
        if not isinstance(status, str) or status not in STATUS_MAP:
            warnings.append('initial_status_invalid')
        if not all((isinstance(initial[k], str) for k in ('reasoning_summary', 'summary'))):
            warnings.append('initial_text_invalid')
        p = initial['initial_primary_clause']
        if p is not None and (not isinstance(p, str)):
            warnings.append('initial_clause_type_invalid')
        elif status != '可以定级' and p is not None:
            warnings.append('initial_non_grade_has_clause')
        elif status == '可以定级' and p not in {s['clause_id'] for s in subs} and (p not in lookup):
            warnings.append('initial_clause_not_candidate')
    audit['check_initial_warnings'] = warnings
    return {'checks': kept, 'initial_result': initial}

def objective_facts(checked, subs):
    lookup = {s['sub_id']: s for s in subs}
    return [{'sub_id': x['sub_id'], 'clause_id': x['clause_id'], 'grade': lookup[x['sub_id']]['grade'], 'clause_requirement': x['clause_requirement'], 'evidence_quote': x['evidence_quote'], 'evidence_fact': x['evidence_fact'], 'state': x['state']} for x in checked['checks']]

def field_order(stage, obj):
    if not isinstance(obj, dict):
        return (False, {'top': None})
    keys = {'top': list(obj)}
    if stage == 'index':
        rows = obj.get('injuries')
        keys['injuries'] = [list(x) if isinstance(x, dict) else None for x in rows] if isinstance(rows, list) else None
        exact = keys['top'] == list(INDEX_SCHEMA['properties']) and keys['injuries'] is not None and all((k == list(INJURY_SCHEMA['properties']) for k in keys['injuries']))
    elif stage == 'check':
        (rows, initial) = (obj.get('checks'), obj.get('initial_result'))
        keys['checks'] = [list(x) if isinstance(x, dict) else None for x in rows] if isinstance(rows, list) else None
        keys['initial_result'] = list(initial) if isinstance(initial, dict) else None
        exact = keys['top'] == list(CHECK_SCHEMA['properties']) and keys['checks'] is not None and all((k == list(CHECK_ITEM['properties']) for k in keys['checks'])) and (keys['initial_result'] == list(CHECK_SCHEMA['properties']['initial_result']['properties']))
    else:
        exact = keys['top'] == list(FINAL_PROPS)
    return (exact, keys)

def think_messages(statement, compact, notes=''):
    # 以原思考模式提示语为基础，不负责模型连接或推理。
    boundary = BOUNDARY.replace('（核对表中更重等级条款呈「缺证据」）', '')
    extra = '\n公开国标补充说明（用于查证，不替代正式条款）：\n' + notes if notes else ''
    return [{'role': 'system', 'content': '你是严谨的标准条款核查助手。' + RULES_A + '\n' + boundary + extra + '\n完整国标（31条总则与390条条款）：\n' + compact + '\n' + FINAL_FORMAT_A + '\n思考完成后只输出上述8字段的合法JSON对象，不要输出Markdown代码块或额外文字。'}, {'role': 'user', 'content': '完整材料：\n' + statement}]

def think_extract(data):
    """按历史规则读取结束原因、最终文本及思考内容长度，不调用模型。"""
    choice = data['choices'][0]
    message = choice['message']
    content = message.get('content') or ''
    reasoning = message.get('reasoning') or message.get('reasoning_content') or ''
    if not isinstance(content, str) or not isinstance(reasoning, str):
        raise ValueError('bad_field_type')
    if '</think>' in content and (not reasoning.strip() or content.lstrip().startswith('<think>')):
        prior, content = content.split('</think>', 1)
        if not reasoning.strip():
            reasoning = prior.removeprefix('<think>')
    return choice.get('finish_reason'), content, len(reasoning.strip())


def validate_think(data, record_id, statement, catalog):
    finish, content, reasoning_chars = think_extract(data)
    if finish != 'stop':
        raise ValueError('generation_incomplete')
    if reasoning_chars <= 0:
        raise ValueError('reasoning_empty')
    result = final_schema(json.loads(content.strip()), record_id, 'a', statement, catalog)
    return {'result': result, 'reasoning_chars': reasoning_chars}


def main():
    sys.stdin.reconfigure(encoding='utf-8')
    sys.stdout.reconfigure(encoding='utf-8')
    p=argparse.ArgumentParser(description='仅离线准备或校验单次步骤，输入和输出均为标准输入输出中的 JSON 对象')
    p.add_argument('--operation', required=True, choices=('a_messages','index_messages','retrieve','check_messages','final_messages','validate_a','validate_index','validate_check','validate_final','think_messages','validate_think'))
    p.add_argument('--standard'); p.add_argument('--atomic'); p.add_argument('--atomic-sha256'); p.add_argument('--compact'); p.add_argument('--notes')
    a=p.parse_args(); x=json.load(sys.stdin); op=a.operation
    if op in ('a_messages','think_messages'):
        if not a.compact: p.error('--compact required')
        compact=Path(a.compact).read_text(encoding='utf8')
        result=messages_a(x['statement'],compact) if op=='a_messages' else think_messages(x['statement'],compact,Path(a.notes).read_text(encoding='utf8') if a.notes else '')
    elif op=='index_messages': result=messages_index(x['statement'])
    elif op=='check_messages': result=messages_check(x['statement'],x['index'],x['retrieval'])
    elif op=='final_messages': result=messages_final(x['statement'],x['index'],x['retrieval'],x['facts'])
    elif op=='validate_index':
        audit={}; value=validate_index(x['result'],x['statement'],audit); result={'result':value,'audit':audit}
    elif op=='validate_check':
        audit={}; value=validate_check(x['result'],x['clauses'],audit); result={'result':value,'facts':objective_facts(value,x['clauses']),'audit':audit}
    else:
        if not all((a.standard,a.atomic,a.atomic_sha256)): p.error('--standard, --atomic and --atomic-sha256 required')
        catalog=load_catalog(a.standard,a.atomic,a.atomic_sha256)
        if op=='retrieve': result=retrieve(catalog,x['index'],x['statement'],x.get('budget',45))
        elif op=='validate_think': result=validate_think(x['response'],x['record_id'],x['statement'],catalog)
        else:
            audit={}; arm='a' if op=='validate_a' else 'b'
            value=final_schema(x['result'],x['record_id'],arm,x['statement'],catalog,catalog['atoms'],audit)
            result={'result':value,'audit':audit}
    print(json.dumps(result,ensure_ascii=False))

if __name__=='__main__': main()
