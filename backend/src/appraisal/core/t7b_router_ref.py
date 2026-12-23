"""T7b 历史投票规则参考。无模型调用、无病例和网络功能。"""
import json
import sys

GRADES = ('轻微伤', '轻伤二级', '轻伤一级', '重伤二级', '重伤一级')
SPECIAL = {'not_minor': '不构成轻微伤', 'insufficient': '材料不足'}


def category(row):
    if not isinstance(row, dict) or row.get('valid_json') is not True:
        return None
    if row.get('status') == 'grade':
        grade = row.get('grade')
        return grade if grade in GRADES else None
    return SPECIAL.get(row.get('status'))


def route(a, b=None, t=None):
    """未提供结果时返回下一步；提供结果后仅依据历史字段选择来源。"""
    ac = category(a)
    if ac not in GRADES:
        return {'action': 'review', 'source': None, 'reason': 'a_gate'}
    if b is None:
        return {'action': 'request', 'source': 'B', 'reason': 'a_grade'}
    bc = category(b)
    eligible_b = bc in GRADES and isinstance(b, dict) and b.get('needs_human_review') is False
    if eligible_b and ac == bc:
        return {'action': 'select', 'source': 'A', 'alternate': 'A', 'reason': 'ab_agree'}
    if t is None:
        return {'action': 'request', 'source': 'T', 'reason': 'ab_not_agree'}
    tc = category(t)
    if tc in GRADES and ac == tc:
        return {'action': 'select', 'source': 'A', 'alternate': 'T', 'reason': 'at_agree'}
    if eligible_b and tc in GRADES and bc == tc:
        return {'action': 'select', 'source': 'T', 'alternate': 'T', 'reason': 'bt_agree'}
    return {'action': 'review', 'source': None, 'reason': 'no_agreement'}


def main():
    import argparse
    sys.stdin.reconfigure(encoding='utf-8')
    sys.stdout.reconfigure(encoding='utf-8')
    parser = argparse.ArgumentParser(description='从标准输入读取 A、B、T 结果对象；仅输出离线投票决定')
    parser.parse_args()
    obj = json.load(sys.stdin)
    if not isinstance(obj, dict) or 'A' not in obj:
        parser.error('input must be an object containing A')
    print(json.dumps(route(obj['A'], obj.get('B'), obj.get('T')), ensure_ascii=False))


if __name__ == '__main__':
    main()
