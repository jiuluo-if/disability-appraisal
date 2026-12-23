"""Reference validation and assessment routing."""
import hashlib
import json
import re
import math
from collections import Counter

ATOMIC_HASH = '63fcf1b792277c169bee7738ca8d382a22fb1f18953ddf54a19f7a11f351798e'
STANDARD_FILE_HASH = '4e0381bc20de7e4d94f62428204d1439470d11bf1b902ee708a6a4dea36c0263'
REFERENCE_HASHES = {
    'ab_think_ref.py': 'c4bbf83f251a879259d025e90862307f77c92757da76b271df2341d3fbb34a08',
    'clause_retriever_ref.py': 'f1f292cb1a2cc0112e14fff0c8c56db328ba859f60ac28b8a086269edc93372a',
    't7b_router_ref.py': '52b787c5f76a23cfc4f97dc090bffd693895c2b7bdb000e34cf39f3ab50b5358',
    'injury_compact.txt': 'b1c26efa96393ede19b56adf1d4612aa414465e3df7c7240fc1aca2e0fe0c5d4',
}


def load_reference(directory):
    for name, expected in REFERENCE_HASHES.items():
        if hashlib.sha256((directory / name).read_bytes()).hexdigest() != expected:
            raise ValueError('reference_code_hash_mismatch')
    if hashlib.sha256((directory / 'injury.json').read_bytes()).hexdigest() != STANDARD_FILE_HASH:
        raise ValueError('reference_hash_mismatch')
    from clause_retriever_ref import load_catalog
    return load_catalog(directory / 'injury.json', directory / 'injury_atomic_v2.json', ATOMIC_HASH)


def run(statement, record_id, mode, call, ref, catalog, compact, capture=False, collect_all=False,
        review_context=None, ablation='none', pipeline=None):
    import t7b_router_ref as router

    if mode == 'R9':
        return assess_candidates(statement, record_id, call, ref, catalog, capture, review_context, ablation, pipeline)

    if mode not in ('A', 'T7b', 'R8'):
        raise ValueError('invalid_mode')

    stage_answers = {}

    def content(messages, schema, stage):
        if capture:
            stage_answers[stage] = {'finish_reason': None, 'answer': None}
        response = call(messages, schema, False)
        choice = response['choices'][0]
        if capture:
            stage_answers[stage]['finish_reason'] = choice.get('finish_reason')
        if choice.get('finish_reason') != 'stop':
            raise ValueError('generation_incomplete')
        answer = json.loads(choice['message']['content'])
        if capture:
            stage_answers[stage] = {'finish_reason': 'stop', 'answer': answer}
        return answer

    invalid = {'valid_json': False}
    failures = []
    validation_errors = {}
    def record_error(stage, error):
        message = str(error)
        validation_errors[stage] = (message if len(message) <= 64 and message.replace('_', '').isalnum()
                                    and message.isascii() else type(error).__name__)
    a = b = t = None
    try:
        raw = content(ref.messages_a(statement, compact), ref.SCHEMAS['a'], 'A')
        a = ref.final_schema(raw, record_id, 'a', statement, catalog)
        a['valid_json'] = True
    except (ValueError, KeyError, IndexError, TypeError) as error:
        a = invalid
        failures.append('A')
        record_error('A', error)
    route = router.route(a)
    if mode == 'A':
        if a.get('valid_json') and a.get('status') == 'grade':
            route = {'action': 'select', 'source': 'A', 'reason': 'direct_grade'}
        else:
            route = {'action': 'review', 'source': None, 'reason': 'a_gate'}
    if route['action'] == 'request' or (collect_all and mode == 'T7b'):
        try:
            idx = ref.validate_index(content(ref.messages_index(statement), ref.SCHEMAS['index'], 'B.index'), statement, {})
            from clause_retriever_ref import retrieve
            retrieval = retrieve(catalog, idx, statement, 45)
            checked = ref.validate_check(content(ref.messages_check(statement, idx, retrieval), ref.SCHEMAS['check'], 'B.check'),
                                         retrieval['clauses'], {})
            facts = ref.objective_facts(checked, retrieval['clauses'])
            raw = content(ref.messages_final(statement, idx, retrieval, facts), ref.SCHEMAS['final'], 'B.final')
            b = ref.final_schema(raw, record_id, 'b', statement, catalog, catalog['atoms'], {})
            if b['status'] == 'grade':
                ids = {a['sub_id'] for a in retrieval['clauses']}
                clauses = {a['clause_id'] for a in retrieval['clauses']}
                if (b['primary_clause'] not in clauses or
                        (b['primary_sub_id'] is not None and b['primary_sub_id'] not in ids)):
                    raise ValueError('primary_not_in_candidates')
            b['valid_json'] = True
        except (ValueError, KeyError, IndexError, TypeError, OSError) as error:
            b = invalid
            failures.append('B')
            record_error('B', error)
        route = router.route(a, b)
        if route['action'] == 'request' and mode == 'R8':
            route = {'action': 'review', 'source': None, 'reason': 'r8_no_agreement'}
        elif mode == 'T7b' and (route['action'] == 'request' or collect_all):
            try:
                if capture:
                    stage_answers['T'] = {'finish_reason': None, 'answer': None}
                response = call(ref.think_messages(statement, compact), None, True)
                if capture:
                    finish, final_text, reasoning_chars = ref.think_extract(response)
                    try:
                        final_answer = json.loads(final_text.strip())
                    except (ValueError, TypeError):
                        final_answer = None
                    if isinstance(final_answer, dict):
                        final_answer = {key: value for key, value in final_answer.items() if key in ref.A_PROPS}
                    else:
                        final_answer = None
                    stage_answers['T'] = {'finish_reason': finish, 'answer': final_answer,
                                          'reasoning_chars': reasoning_chars}
                t = ref.validate_think(response, record_id, statement, catalog)['result']
                t['valid_json'] = True
            except (ValueError, KeyError, IndexError, TypeError, OSError) as error:
                t = invalid
                failures.append('T')
                record_error('T', error)
            if route['action'] == 'request':
                route = router.route(a, b, t)
    selected = {'A': a, 'B': b, 'T': t}.get(route['source'])
    # A 的特殊状态触发人工复核，保留其医学含义供产品展示。
    if route['reason'] == 'a_gate' and a.get('valid_json') and a.get('status') != 'grade':
        selected = a
    result = dict(route, selected=selected, invalid_stages=failures, validation_errors=validation_errors)
    if capture:
        result['stage_answers'] = stage_answers
    return result


def evidence_index(statement, clauses):
    """按原文句段建立候选条款的反查位置，保留全部句段供模型核对。"""
    sentences = [m.group(0) for m in re.finditer(r'[^。！？\n]+[。！？]?|[。！？]', statement)
                 if m.group(0).strip()]
    links = {}
    for clause in clauses:
        terms = [word for word in clause.get('keywords', []) if len(word) > 1]
        links[clause['sub_id']] = [i for i, sentence in enumerate(sentences)
                                  if any(word in sentence for word in terms)]
    return sentences, links


R9_SCHEMA = {
    'type': 'object',
    'properties': {
        'status': {'type': 'string', 'enum': ['grade', 'not_minor', 'insufficient', 'review']},
        'primary_sub_id': {'type': ['string', 'null']},
        'evidence_quote': {'type': 'string'},
        'condition_check': {'type': 'string', 'enum': ['satisfied', 'partial', 'missing', 'contradicted', 'no_anchor']},
        'reason': {'type': 'string'},
    },
    'required': ['status', 'primary_sub_id', 'evidence_quote', 'condition_check', 'reason'],
    'additionalProperties': False,
}

# Specific anatomical names used to check whether a quoted finding can
# support the selected clause. Broad terms such as 手 and 骨 are omitted.
SITE_ALIASES = (
    ('拇指', '大拇指', '第一指', '第1指'), ('食指', '第二指', '第2指'),
    ('中指', '第三指', '第3指'), ('无名指', '第四指', '第4指'),
    ('小指', '第五指', '第5指'), ('颅骨', '颅盖骨', '颅底骨'),
    ('额骨',), ('顶骨',), ('颞骨',), ('枕骨',), ('头皮',),
    ('眉弓', '眉部'), ('额部', '前额'), ('面颊', '颊部', '面部', '颜面'),
    ('鼻骨',), ('眼眶', '眶壁'), ('上颌骨', '上颌'), ('下颌骨', '下颌'),
    ('肋骨',), ('锁骨',), ('肩胛骨',), ('肱骨',), ('尺骨',), ('桡骨',),
    ('股骨',), ('胫骨',), ('腓骨',), ('舟骨',), ('掌骨',),
    ('膝关节', '膝部'), ('腕关节', '腕部'), ('肘关节', '肘部'),
    ('肩关节', '肩部'), ('踝关节', '踝部'), ('脊柱', '脊椎'),
    ('肺', '肺部'), ('肝脏', '肝'), ('脾脏', '脾'), ('肾脏', '肾'),
)


def quote_supports_site(clause_text, quote):
    clause_text = re.sub(r'除[^，。；、]{1,15}外', '', clause_text)
    groups = [group for group in SITE_ALIASES if any(term in clause_text for term in group)]
    return not groups or any(term in quote for group in groups for term in group)

def quote_supports_conditions(clause_text, quote):
    """Check explicit clinical predicates and finger counts in the cited text."""
    clause_text = re.sub(r'除[^，。；、]{1,15}外', '', clause_text)
    predicates = (
        ('离断', '缺失', '截指', '断指', '切除', '断离'),
        ('骨折',), ('脱位',), ('穿孔',), ('撕脱',), ('瘢痕', '疤痕'),
        ('创口', '裂伤', '开放伤', '伤口'), ('脑受压', '脑压迫'),
        ('功能丧失', '功能缺失'), ('手术治疗', '手术', '内固定'),
    )
    required = [group for group in predicates if any(term in clause_text for term in group)]
    # Alternatives in the clause need at least one matching predicate.
    if required:
        matches = [any(term in quote for term in group) for group in required]
        if not any(matches):
            return False
        if ('须手术治疗' in clause_text or '出现脑受压' in clause_text) and not all(matches):
            return False
    counts = {'一': 1, '二': 2, '两': 2, '三': 3, '四': 4, '五': 5,
              '六': 6, '七': 7, '八': 8, '九': 9, '十': 10}
    number = r'(?<![第至\d一二三四五六七八九十])([一二两三四五六七八九十1-9])(?:个)?指(节)?'
    def count(match):
        value = match.group(1)
        return counts.get(value, int(value) if value.isdigit() else 0)
    for match in re.finditer(number, clause_text):
        needed = count(match)
        if needed <= 1:
            continue
        explicit = [count(m) for m in re.finditer(number, quote)
                    if bool(m.group(2)) == bool(match.group(2))]
        fingers = sum(any(term in quote for term in group) for group in SITE_ALIASES[:5])
        if max(explicit + [fingers]) < needed:
            return False
    return True


def rank_candidates(catalog, candidates, statement):
    """Rank for presentation while retaining every candidate for cross-checking."""
    from clause_retriever_ref import _positive_text
    def grams(text):
        return {word[i:i+n] for word in re.findall(r'[\u4e00-\u9fffA-Za-z0-9]+', text)
                for n in (2, 3, 4) for i in range(len(word) - n + 1)}
    if '_ranking_index' not in catalog:
        docs = {a['sub_id']: grams(a['text']) for a in catalog['atoms']}
        freq = Counter(t for doc in docs.values() for t in doc)
        weights = {t: math.log(1 + (len(docs) - n + .5) / (n + .5)) * len(t)**2 for t, n in freq.items()}
        catalog['_ranking_index'] = docs, weights
    docs, weights = catalog['_ranking_index']
    positive, _ = _positive_text(statement)
    query = grams(positive)
    def score(a):
        overlap = sum(weights[t] for t in docs[a['sub_id']] & query)
        return (overlap * (1 if quote_supports_site(a['text'], positive) else .2)
                * (1 if quote_supports_conditions(a['text'], positive) else .2))
    ranked = sorted(candidates, key=score, reverse=True)
    priority = ranked[:40]
    grades = Counter(a['grade'] for a in priority)
    chapters = Counter(a['chapter'] for a in priority)
    rest = []
    for atom in ranked[40:]:
        if grades[atom['grade']] < 2 or chapters[atom['chapter']] < 2:
            priority.append(atom)
            grades[atom['grade']] += 1
            chapters[atom['chapter']] += 1
        else:
            rest.append(atom)
    return priority, rest


def assess_candidates(statement, record_id, call, ref, catalog, capture=False, review_context=None, ablation='none',
                      pipeline=None):
    """先提取事实并检索，再由模型判级。仅对无效判级请求一次深度复核。"""
    from clause_retriever_ref import retrieve
    if ablation not in ('none', 'no_full_scan', 'no_links', 'no_review'):
        raise ValueError('invalid_ablation')
    pipeline = pipeline or {}

    stages, failures, errors = {}, [], {}
    cost = {'calls': 0, 'thinking_calls': 0, 'prompt_tokens': 0, 'completion_tokens': 0}

    def content(messages, schema, stage, thinking=False):
        cost['calls'] += 1
        cost['thinking_calls'] += int(thinking)
        response = call(messages, schema, thinking)
        usage = response.get('usage') or {}
        for key in ('prompt_tokens', 'completion_tokens'):
            cost[key] += int(usage.get(key) or 0)
        choice = response['choices'][0]
        if capture:
            stages[stage] = {'finish_reason': choice.get('finish_reason'), 'answer': None}
        if choice.get('finish_reason') != 'stop':
            raise ValueError('generation_incomplete')
        answer = json.loads(choice['message']['content'])
        if capture:
            stages[stage]['answer'] = answer
        return answer

    def failed(stage, error):
        failures.append(stage)
        message = str(error)
        errors[stage] = (message if message.isascii() and message.replace('_', '').isalnum()
                         and len(message) <= 64 else type(error).__name__)

    result = {'action': 'review', 'source': None, 'reason': 'candidate_review',
              'selected': None, 'invalid_stages': failures, 'validation_errors': errors}
    try:
        try:
            raw_index = (review_context['index'] if review_context else pipeline['index'] if 'index' in pipeline else
                         content(ref.messages_index(statement), ref.SCHEMAS['index'], 'index'))
            idx = ref.validate_index(raw_index, statement, {})
        except (ValueError, KeyError, IndexError, TypeError) as error:
            failed('index', error)
            # Full-text retrieval still runs when the model's index is invalid.
            idx = {'injuries': [], 'missing_items': [], 'chapters': [], 'special_signals': []}
        # Unanchored extracted findings cannot supply supporting evidence.
        idx = dict(idx, injuries=[i for i in idx['injuries'] if i['quote'].strip() and i['quote'] in statement])
        # Internal bridge data for the C++ source verifier. Never written to logs.
        result['extracted_index'] = idx
        retrieval = retrieve(catalog, idx, statement, 45, scan_full=ablation != 'no_full_scan')
        result['candidate_clause_ids'] = retrieval.get('candidate_clause_ids', [])
        if pipeline.get('prepare_only'):
            return dict(result, action='prepared', cost=cost,
                        **({'stage_answers': stages} if capture else {}))
        checks = pipeline.get('clause_checks', {})
        if checks:
            retrieval = dict(retrieval, clauses=[a for a in retrieval['clauses']
                                                 if checks.get(a['clause_id']) is not False])
        if not retrieval['clauses']:
            result['reason'] = 'no_candidates'
            return dict(result, cost=cost, **({'stage_answers': stages} if capture else {}))
        priority, remaining = rank_candidates(catalog, retrieval['clauses'], statement)
        retrieval = dict(retrieval, clauses=priority + remaining)
        messages = [{'role': 'system', 'content': (
            '依据伤情鉴定标准和完整原文判断最高适用等级。逐项核对数值、性质、时间、因果及反证。'
            '疑似和既往伤不能作为本次确诊，复查不得重复计数。'
            'status 为 grade、not_minor、insufficient 或 review。'
            '仅在有充分证据时定级，primary_sub_id 必须照抄候选小项编号。'
            '引文须明确支持该小项的必要条件，并包含具体部位和损伤性质。'
            '阴性、疑似及无关症状不能作为肯定证据。'
            '不构成轻微伤须有客观排除证据，缺关键材料用 insufficient，关键冲突用 review。'
            '非 grade 时 primary_sub_id 填 null。evidence_quote 逐字摘录原文连续短句。'
            'condition_check 使用 satisfied、partial、missing、contradicted 或 no_anchor。'
            'reason 简述适用或不适用依据。只输出规定 JSON。')}, {'role': 'user', 'content': ''}]
        sentences, links = evidence_index(statement, priority)
        if ablation == 'no_links':
            links = {}
        messages[1]['content'] = (
            '原文句段，数组位置为句段编号：\n' + ref.dump(sentences)
            + '\n完整证据索引（含阴性、疑似及既往记录）：\n' + ref.dump(idx['injuries'])
            + '\n优先核对的候选条款：\n' + ref.format_clauses(priority)
            + '\n其余候选条款，仍须检查可能适用的更重条款：\n' + ref.format_clauses(remaining)
            + '\n条款对应的可能相关句段编号：\n' + ref.dump(links))
        if checks:
            messages[1]['content'] += ('\n条件树结果，false表示已核实不满足，null表示尚无法判断，true表示规则条件相符，'
                                        '仍须核对医学语义：\n' + ref.dump(checks))
        if pipeline.get('facts'):
            messages[1]['content'] += '\n原文核验事实：\n' + ref.dump(pipeline['facts'])
        messages[0]['content'] += ('\n直接依据候选条款及原文判级。核对所有必要条件、数值、时间、因果与反证。'
                                  '从候选条款反查支持和反对证据，核对同一损伤的复查是否重复。'
                                  '句段编号仅供定位，须检查未链接句段及上下文。'
                                  '不得把疑似或既往损伤当作本次确诊。遇到关键矛盾须复核。')

        def validate(raw):
            by_id = {a['sub_id']: a for a in retrieval['clauses']}
            if not isinstance(raw, dict) or set(raw) != set(R9_SCHEMA['required']):
                raise ValueError('invalid_fields')
            status, sid, quote, condition = (raw[k] for k in
                                             ('status', 'primary_sub_id', 'evidence_quote', 'condition_check'))
            if status not in ('grade', 'not_minor', 'insufficient', 'review') or condition not in ref.CONDITION:
                raise ValueError('invalid_status_or_condition')
            if not isinstance(quote, str) or not isinstance(raw['reason'], str):
                raise ValueError('invalid_text')
            if quote and quote not in statement:
                raise ValueError('quote_not_in_source')
            if status == 'grade':
                if not isinstance(sid, str) or sid not in by_id or condition != 'satisfied' or not quote:
                    raise ValueError('unverified_candidate')
                clause, grade = by_id[sid]['clause_id'], by_id[sid]['grade']
            else:
                if sid is not None or (status == 'not_minor' and not quote):
                    raise ValueError('invalid_non_grade')
                clause = grade = None
            return dict(raw, valid_json=True, dev_id=record_id, primary_clause=clause, grade=grade)

        if review_context:
            review_messages = [dict(m) for m in messages]
            review_messages[0]['content'] += ('\n程序发现上一条款条件矛盾或引文未通过肯定证据核验，请复查原文及全部候选。'
                                             '上一条款编号：' + str(review_context.get('clause_id', '')))
            selected = validate(content(review_messages, R9_SCHEMA, 'review', True))
        else:
            try:
                selected = validate(content(messages, R9_SCHEMA, 'grade'))
            except (ValueError, KeyError, IndexError, TypeError) as error:
                failed('grade', error)
                if ablation == 'no_review':
                    raise
                review_messages = [dict(m) for m in messages]
                review_messages[0]['content'] += ('\n上一答案未通过校验。引文须覆盖具体部位、损伤性质和数量。'
                                                 '请重新核对全部候选，不得推断原文未记载的条件。')
                selected = validate(content(review_messages, R9_SCHEMA, 'review', True))
        result.update(action='select', source='model', reason='candidate_model', selected=selected)
    except (ValueError, KeyError, IndexError, TypeError, OSError) as error:
        failed('pipeline', error)
    if capture:
        result['stage_answers'] = stages
    result['cost'] = cost
    return result
