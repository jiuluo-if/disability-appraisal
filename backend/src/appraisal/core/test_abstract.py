"""仅测试抽象对象，禁止放入具体案例。"""
import itertools
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import t7b_router_ref as router
import ab_think_ref as ab
import clause_retriever_ref as retriever


def row(kind, flag=False):
    if kind == 'invalid':
        return {'valid_json': False, 'needs_human_review': flag}
    if kind == 'special':
        return {'valid_json': True, 'status': 'insufficient', 'needs_human_review': flag}
    return {'valid_json': True, 'status': 'grade', 'grade': kind, 'needs_human_review': flag}


def run():
    g1, g2, g3 = router.GRADES[:3]
    kinds = [g1, g2, g3, 'special', 'invalid']
    count = 0
    for a, b, t, flag in itertools.product(kinds, kinds, kinds, [False, True, None, 0]):
        ar, br, tr = row(a), row(b, flag), row(t)
        actual = router.route(ar, br, tr)
        ag = a in router.GRADES
        bg = b in router.GRADES and flag is False
        if not ag: expected = ('review', None)
        elif bg and a == b: expected = ('select', 'A')
        elif t in router.GRADES and a == t: expected = ('select', 'A')
        elif bg and t in router.GRADES and b == t: expected = ('select', 'T')
        else: expected = ('review', None)
        assert (actual['action'], actual['source']) == expected
        if ag:
            assert router.route(ar)['source'] == 'B'
            if not (bg and a == b): assert router.route(ar, br)['source'] == 'T'
        count += 1
    assert router.category({'valid_json': 1, 'status': 'grade', 'grade': g1}) is None
    assert router.category({'valid_json': True, 'status': 'grade', 'grade': 'unknown'}) is None
    assert router.category({'valid_json': True, 'status': 'not_minor'}) == '不构成轻微伤'
    cat = {'standard': {'clauses': [{'id': 'C', 'grade': 'G'}]}}
    obj = {'dev_id': 'ignored', 'status': 'grade', 'grade': 'G', 'primary_clause': 'C', 'other_clauses': [], 'evidence_quote': 'alpha', 'condition_check': 'satisfied', 'review_notes': 'ok'}
    assert ab.final_schema(obj, 'object', 'a', 'alpha beta', cat)['grade'] == 'G'
    try:
        ab.final_schema({**obj, 'evidence_quote': 'absent'}, 'object', 'a', 'alpha beta', cat)
    except ValueError as exc:
        assert str(exc) == 'quote_not_in_source'
    else:
        raise AssertionError('invalid quote accepted')
    idx = {'injuries': [], 'missing_items': [], 'chapters': [], 'special_signals': []}
    audit = {}
    assert ab.validate_index(idx, 'alpha', audit) == idx
    assert audit['index_quote_mismatch_count'] == 0
    subs = [{'sub_id': 'C#1', 'clause_id': 'C', 'grade': 'G', 'text': 'rule'}]
    check = {'checks': [{'sub_id': 'C#1', 'clause_id': 'C', 'clause_requirement': 'rule', 'evidence_quote': 'alpha', 'evidence_fact': 'alpha', 'reason': 'ok', 'state': '已满足'}], 'initial_result': {'reasoning_summary': 'ok', 'status': '可以定级', 'initial_primary_clause': 'C', 'summary': 'ok'}}
    checked = ab.validate_check(check, subs, {})
    facts = ab.objective_facts(checked, subs)
    assert facts[0]['grade'] == 'G'
    final = {'dev_id': 'ignored', 'audit_quote_exists': 'ok', 'audit_numbers_and_nature': 'ok', 'audit_missed_heavier_or_missing': 'ok', 'review_notes': 'ok', 'evidence_quote': 'alpha', 'condition_check': '已满足', 'status': '可以定级', 'primary_sub_id': 'C#1', 'other_clauses': [], 'needs_human_review': False, 'human_review_reason': ''}
    assert ab.final_schema(final, 'object', 'b', 'alpha beta', cat, subs, {})['primary_clause'] == 'C'
    assert ab.messages_check('alpha', idx, {'clauses': subs})
    assert ab.messages_final('alpha', idx, {'clauses': subs}, facts)
    assert ab.messages_a('alpha', 'beta')[1]['content'].endswith('alpha')
    import json
    response = {'choices': [{'finish_reason': 'stop', 'message': {'content': json.dumps(obj), 'reasoning': 'abstract'}}]}
    assert ab.validate_think(response, 'object', 'alpha beta', cat)['reasoning_chars'] == 8
    for reason, content in [('length', 'abstract'), ('stop', '')]:
        failed = {'choices': [{'finish_reason': reason, 'message': {'content': json.dumps(obj), 'reasoning': content}}]}
        try:
            ab.validate_think(failed, 'object', 'alpha beta', cat)
        except ValueError:
            pass
        else:
            raise AssertionError('invalid generation accepted')
    assert ab.think_messages('alpha', 'beta')[1]['content'].endswith('alpha')
    root = Path(__file__).resolve().parent
    catalog = retriever.load_catalog(root / 'injury.json', root / 'injury_atomic_v2.json', '63fcf1b792277c169bee7738ca8d382a22fb1f18953ddf54a19f7a11f351798e')
    result = retriever.retrieve(catalog, idx, 'alpha')
    assert result['empty_fallback_5_11'] is True
    assert result['candidate_count'] > 0
    print('PASS abstract_router_combinations=%d; validation, messages, catalog and empty retrieval checked' % count)


if __name__ == '__main__':
    run()
