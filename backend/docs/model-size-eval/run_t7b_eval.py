"""在本机评估 A、R8 或 T7b 流程，不向模型发送标签。"""
import argparse
from collections import Counter
import hashlib
import json
from pathlib import Path
import statistics
import subprocess
import sys
import time
import math


def update_detailed_report(path, rows):
    marker = '## B/T 全步骤诊断复测'
    original = path.read_text(encoding='utf8')
    original = original.split(marker, 1)[0].rstrip()
    original = original.replace('## 复核与限制', '## A 基线复核与限制')
    original = original.replace('本轮直接调用 C++ 所用的 Python 适配层。', 'A 基线直接调用 C++ 所用的 Python 适配层。')
    if '## 复测总览' in original:
        original = original.split('## 复测总览', 1)[0].rstrip() + '\n\n## A 直答基线结论' + original.split('## A 直答基线结论', 1)[1]
    else:
        original = original.replace('## 结论', '## A 直答基线结论', 1)
    title, body = original.split('\n', 1)
    overview = (f'\n## 复测总览\n\n完整 T7b 路由正确 {sum(r["correct"] for r in rows)}/{len(rows)}。'
                '本轮额外运行各路以记录诊断答案，未触发的答案不参与正式分流。\n')
    baseline_path = path.parent / 'qwen3-8b-dev100-a.jsonl'
    if baseline_path.exists():
        baseline = {r['caseId']: r for r in map(json.loads, baseline_path.read_text(encoding='utf8').splitlines())}
        if all(r['caseId'] in baseline and baseline[r['caseId']]['dataSha256'] == r['dataSha256']
               and baseline[r['caseId']]['model'] == r['model'] for r in rows):
            both = sum(r['correct'] and baseline[r['caseId']]['correct'] for r in rows)
            old_only = sum(not r['correct'] and baseline[r['caseId']]['correct'] for r in rows)
            new_only = sum(r['correct'] and not baseline[r['caseId']]['correct'] for r in rows)
            overview += (f'原 A 基线正确 {both + old_only}/{len(rows)}，两轮均正确 {both} 条，'
                         f'仅原 A 正确 {old_only} 条，仅本轮 T7b 正确 {new_only} 条。'
                         '两轮独立运行，A 的输出上限也不同，差异仅作描述性对照。\n')
    original = title + '\n' + overview + body
    atoms = json.loads((ROOT / 'src/appraisal/core/injury_atomic_v2.json').read_text(encoding='utf8'))['atoms']
    grades = {a['sub_id']: a['grade'] for a in atoms}
    grades.update({a['clause_id']: a['grade'] for a in atoms})
    def stage_value(row, stage):
        if stage in (row.get('routing') or {}).get('invalid_stages', []):
            return None
        key = {'A': 'A', 'B': 'B.final', 'T': 'T'}[stage]
        answer = ((row.get('stageAnswers') or {}).get(key) or {}).get('answer')
        if not isinstance(answer, dict):
            return None
        status = answer.get('status')
        if stage == 'B':
            return (grades.get(answer.get('primary_sub_id')) if status == '可以定级'
                    else {'不构成轻微伤': '不构成轻微伤', '材料不足': '材料不足'}.get(status))
        return (answer.get('grade') if status == 'grade'
                else {'not_minor': '不构成轻微伤', 'insufficient': '材料不足'}.get(status))
    counts = Counter(r['error'] or '有效分类' for r in rows)
    routes = Counter((r.get('routing') or {}).get('reason', '无路由结果') for r in rows)
    sources = Counter((r.get('routing') or {}).get('source') or '未放行' for r in rows)
    times = sorted(r['seconds'] for r in rows)
    lines = ['', marker, '',
             '本轮对每条材料额外执行 B 和 T，以保留三路结构化答案。正式 T7b 分流仍遵循原有门控，诊断性答案不改变放行规则。',
             '模型与硬件沿用前述配置。A、B 关闭思考，T 开启思考；本轮各调用的输出上限为 8192 token。',
             'B 的后续步骤依赖前一步通过校验；未执行或未返回的步骤在下方注明。T 只记录最终结构化答案和思考长度，不记录思考文本。',
             '报告含模型引用的材料片段，请按病例资料保护。', '',
             f'正确 {sum(r["correct"] for r in rows)}/{len(rows)}，平均 {statistics.mean(times):.2f} 秒，中位 {statistics.median(times):.2f} 秒，P95 {times[math.ceil(.95*len(times))-1]:.2f} 秒。', '',
             '### 各路独立答案', '',
             '各路单独按通过结构及结果校验的分类计分，失败计错。B 的等级取最终条款对应等级。'
             '该表包含标记需人工复核但结构有效的 B 答案，仅用于诊断，正式结果以 T7b 分流为准。', '',
             '| 路径 | 正确 / 总数 | 有效输出 |', '|---|---:|---:|',
             *[f'| {stage} | {sum(stage_value(r, stage) == r["expected"] for r in rows)} / {len(rows)} | '
               f'{sum(stage_value(r, stage) is not None for r in rows)} |' for stage in ('A', 'B', 'T')],
             '', '### 分类别结果', '', '| 预期类别 | 正确 / 总数 |', '|---|---:|',
             *[f'| {category} | {sum(r["correct"] for r in rows if r["expected"] == category)} / '
               f'{sum(r["expected"] == category for r in rows)} |' for category in sorted({r['expected'] for r in rows})],
             '',
             '| 输出状态 | 数量 |', '|---|---:|']
    lines.extend(f'| {name} | {count} |' for name, count in sorted(counts.items()))
    lines.extend(['', '| 分流原因 | 数量 |', '|---|---:|'])
    lines.extend(f'| {name} | {count} |' for name, count in sorted(routes.items()))
    lines.extend(['', '| 选用来源 | 数量 |', '|---|---:|'])
    lines.extend(f'| {name} | {count} |' for name, count in sorted(sources.items()))
    lines.extend(['', '### 逐条 A/B/T 答案', ''])
    for row in rows:
        route = row.get('routing') or {}
        lines.extend([f'#### {row["caseId"]}', '',
                      f'预期 {row["expected"]}，结果 {row["actual"] or "未放行"}，'
                      f'{"正确" if row["correct"] else "未匹配"}，耗时 {row["seconds"]:.2f} 秒。',
                      f'分流 {route.get("reason", "无结果")}，来源 {route.get("source") or "未放行"}，'
                      f'错误 {row.get("error") or "无"}。', ''])
        if route.get('validation_errors'):
            lines.append('校验问题 ' + json.dumps(route['validation_errors'], ensure_ascii=False) + '。')
        answers = row.get('stageAnswers') or {}
        for name in ('A', 'B.index', 'B.check', 'B.final', 'T'):
            stage = answers.get(name)
            lines.extend(['', f'**{name}**', ''])
            if stage is None:
                lines.append('未执行。')
            elif stage.get('answer') is None:
                lines.append(f'未得到可解析的结构化答案，结束状态为 {stage.get("finish_reason") or "未知"}。')
            else:
                lines.extend('    ' + line for line in json.dumps(stage, ensure_ascii=False, indent=2).splitlines())
        lines.append('')
    path.write_text(original + '\n' + '\n'.join(lines) + '\n', encoding='utf8', newline='\n')

ROOT = Path(__file__).resolve().parents[2]
BRIDGE = ROOT / 'src/appraisal/core/service.py'


def main():
    p = argparse.ArgumentParser()
    p.add_argument('--data', type=Path, required=True)
    p.add_argument('--reference-dir', type=Path, default=ROOT / 'src/appraisal/core')
    p.add_argument('--output', type=Path, required=True)
    p.add_argument('--url', default='http://127.0.0.1:18981')
    p.add_argument('--model', default='Qwen3-8B-Q4_K_M')
    p.add_argument('--mode', choices=('A', 'R8', 'T7b', 'R9'), default='R9')
    p.add_argument('--repeat', type=int, default=3, help='每例独立运行次数')
    p.add_argument('--ablation', choices=('none', 'no_full_scan', 'no_links', 'no_review'), default='none')
    p.add_argument('--partition', choices=('all', 'development', 'holdout'), default='all',
                   help='按条款簇编号哈希分组，留出簇约占五分之一')
    p.add_argument('--details', action='store_true', help='保存各步骤结构化答案，可能包含材料引文')
    p.add_argument('--all-stages', action='store_true', help='额外执行未触发的 B/T，用于诊断并保存全部结构化答案')
    p.add_argument('--report', type=Path, help='完整评测后更新已有总报告的 B/T 部分')
    p.add_argument('--timeout', type=int, default=300)
    p.add_argument('--limit', type=int)
    args = p.parse_args()
    if args.repeat < 1 or (args.limit is not None and args.limit < 1):
        p.error('repeat 和 limit 必须为正数')
    if args.ablation != 'none' and args.mode != 'R9':
        p.error('消融仅支持 R9')
    if args.all_stages:
        if args.mode != 'T7b':
            p.error('--all-stages 需要 T7b 模式')
        args.details = True
    raw = args.data.read_bytes()
    cases = [json.loads(line) for line in raw.decode('utf-8-sig').splitlines() if line.strip()]
    if not cases or len({r['caseId'] for r in cases}) != len(cases) or any(r['assessmentType'] != 'injury' for r in cases):
        p.error('数据须为唯一编号的伤情病例')
    fingerprint = hashlib.sha256(raw).hexdigest()
    def expected_category(case):
        expected = case['expected']
        if isinstance(expected, str):
            return expected
        if expected.get('grade'):
            return expected['grade']
        return {'insufficient': '材料不足', 'not_applicable': '不构成轻微伤'}.get(expected.get('status'))
    core = args.reference_dir
    code_fingerprint = hashlib.sha256(b''.join((core / name).read_bytes() for name in (
        'service.py', 'engine.py', 'ab_think_ref.py', 'clause_retriever_ref.py',
        't7b_router_ref.py', 'injury.json', 'injury_atomic_v2.json', 'injury_compact.txt'))).hexdigest()
    done = {}
    if args.output.exists():
        for line in args.output.read_text(encoding='utf-8').splitlines():
            row = json.loads(line)
            # One results file can hold multiple configurations without mixing scores.
            if (row['dataSha256'], row['model'], row['mode'], row.get('partition', 'all'),
                row.get('ablation', 'none')) != (fingerprint, args.model, args.mode, args.partition, args.ablation):
                continue
            if row.get('codeSha256') != code_fingerprint or row.get('repeatCount') != args.repeat or \
                    row.get('partitionPolicy') != 'clause-cluster-v1':
                continue
            if args.details and 'stageAnswers' not in row:
                p.error('已有结果缺少步骤答案，请使用独立的详细结果文件')
            if row.get('allStages', False) != args.all_stages:
                p.error('已有结果的步骤执行策略不同')
            done[(row['caseId'], row.get('repeatIndex', 0))] = row
    if args.partition != 'all':
        if any(not c.get('clusterId') for c in cases):
            p.error('分组评测需要每例具有 clusterId')
        def held_out(case):
            return int(hashlib.sha256(str(case['clusterId']).encode()).hexdigest(), 16) % 5 == 0
        cases = [c for c in cases if held_out(c) == (args.partition == 'holdout')]
    selected = sorted(cases, key=lambda c: hashlib.sha256(c['caseId'].encode()).digest())
    if args.limit:
        selected = selected[:args.limit]
    with args.output.open('a', encoding='utf-8', newline='\n') as out:
        for case, repeat_index in ((c, i) for c in selected for i in range(args.repeat)):
            if (case['caseId'], repeat_index) in done:
                continue
            # 标签及条款答案仅在本进程评分，不传给推理进程。
            request = dict(reference_dir=str(args.reference_dir.resolve()), statement=case['description'],
                           record_id=case['caseId'], mode=args.mode, model=args.model, upstream=args.url,
                           timeout_seconds=args.timeout, include_stage_answers=args.details or bool(case.get('keyEvidence')),
                           collect_all_stages=args.all_stages, ablation=args.ablation)
            start = time.perf_counter()
            actual, error, routing, stage_answers, cost = None, None, None, {}, {}
            candidate_recall = evidence_recall = None
            try:
                proc = subprocess.run([sys.executable, '-I', '-B', str(BRIDGE)],
                                      input=json.dumps(request, ensure_ascii=False).encode(), capture_output=True,
                                      timeout=args.timeout + 15)
                if proc.returncode:
                    error = 'bridge_or_upstream_error'
                else:
                    result = json.loads(proc.stdout)
                    cost = result.get('cost', {})
                    stage_answers = result.get('stage_answers', {})
                    expected_ids = case.get('expectedClauseIds')
                    if expected_ids:
                        candidate_recall = len(set(expected_ids) & set(result.get('candidate_clause_ids', []))) / len(set(expected_ids))
                    key_evidence = case.get('keyEvidence')
                    if key_evidence:
                        index = (stage_answers.get('index') or {}).get('answer') or {}
                        quotes = [i.get('quote', '') for i in index.get('injuries', [])]
                        evidence_recall = sum(any(e in q for q in quotes) for e in key_evidence) / len(key_evidence)
                    routing = {key: result.get(key) for key in ('action', 'source', 'reason', 'invalid_stages', 'validation_errors')}
                    answer = result.get('selected') or {}
                    if answer.get('valid_json'):
                        actual = answer.get('grade') if answer.get('status') == 'grade' else {
                            'not_minor': '不构成轻微伤', 'insufficient': '材料不足'}.get(answer.get('status'))
                    if actual is None:
                        error = ('review_no_agreement' if result.get('reason') == 'no_agreement'
                                 else 'invalid_result')
            except (OSError, ValueError, subprocess.TimeoutExpired):
                error = 'timeout_or_process_error'
            expected = expected_category(case)
            row = dict(caseId=case['caseId'], repeatIndex=repeat_index, dataSha256=fingerprint, model=args.model, mode=args.mode,
                       expected=expected, actual=actual, correct=expected is not None and actual == expected,
                       error=error, seconds=round(time.perf_counter() - start, 3), cost=cost)
            row.update(codeSha256=code_fingerprint, repeatCount=args.repeat, partition=args.partition,
                       partitionPolicy='clause-cluster-v1', ablation=args.ablation,
                       candidateRecall=candidate_recall, evidenceRecall=evidence_recall)
            if args.mode != 'A':
                row['routing'] = routing
            if args.details:
                row['stageAnswers'] = stage_answers
                row['allStages'] = args.all_stages
            out.write(json.dumps(row, ensure_ascii=False) + '\n')
            out.flush()
            done[(case['caseId'], repeat_index)] = row
            print(f"{len(done)}/{len(cases)} correct={sum(r['correct'] for r in done.values())} error={error or '-'}", flush=True)
            if error == 'bridge_or_upstream_error':
                break
    rows = list(done.values())
    grouped = {}
    for r in rows:
        grouped.setdefault(r['caseId'], []).append(r)
    complete = [group for group in grouped.values() if len(group) == args.repeat]
    consistent = sum(all(r['actual'] is not None for r in group) and
                     len({r['actual'] for r in group}) == 1 for group in complete)
    def mean_metric(name):
        values = [r[name] for r in rows if r.get(name) is not None]
        return statistics.mean(values) if values else None
    print('summary', json.dumps(dict(count=len(rows), correct=sum(r['correct'] for r in rows),
          coverage=sum(r['actual'] is not None for r in rows) / len(rows) if rows else None,
          gradeCoverage=sum(r['actual'] in ('轻微伤', '轻伤二级', '轻伤一级', '重伤二级', '重伤一级')
                            for r in rows) / len(rows) if rows else None,
          completeCases=len(complete), consistentCases=consistent,
          consistency=consistent / len(complete) if complete else None,
          calls=sum(r.get('cost', {}).get('calls', 0) for r in rows),
          promptTokens=sum(r.get('cost', {}).get('prompt_tokens', 0) for r in rows),
          completionTokens=sum(r.get('cost', {}).get('completion_tokens', 0) for r in rows),
          candidateRecall=mean_metric('candidateRecall'), evidenceRecall=mean_metric('evidenceRecall'),
          meanSeconds=mean_metric('seconds'),
          errors=dict(Counter(r['error'] for r in rows if r['error'])),
          medianSeconds=statistics.median(r['seconds'] for r in rows) if rows else None), ensure_ascii=False))
    if args.report and args.all_stages and len(rows) == len(cases):
        update_detailed_report(args.report, rows)


if __name__ == '__main__':
    main()
