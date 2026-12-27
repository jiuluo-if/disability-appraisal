#!/usr/bin/env python3
"""Summarize model comparisons with clause-cluster bootstrap intervals."""

import argparse
import hashlib
import json
import random
import statistics
from collections import Counter, defaultdict
from pathlib import Path
from run_eval import strict_match


HERE = Path(__file__).resolve().parent
BOOTSTRAPS = 10000


def configuration(row):
    return tuple(str(row.get(key) or "") for key in
                 ("modelId", "pipeline", "codeSha256", "dataSha256", "partition")) + (
                     json.dumps(row.get("inferenceConfig"), sort_keys=True, ensure_ascii=False),
                     row.get("assessmentType") or "unknown",)


def normalize_scoring(row):
    # Recompute from stored outcomes so historical and current runs share a
    # strict status/grade definition without rewriting the source records.
    if "expectedStatus" in row and "actualStatus" in row:
        row["exactMatch"] = int(strict_match(row.get("expectedStatus"), row.get("expectedGrade"),
                                             row.get("actualStatus"), row.get("actualGrade"),
                                             row.get("gradingMode") == "grade_only"))
        row["statusMatch"] = (int(row.get("actualStatus") == row["expectedStatus"])
                              if row.get("expectedStatus") is not None else None)
    if "expectedGrade" in row and "actualGrade" in row:
        row["gradeMatch"] = (int(row.get("actualGrade") == row["expectedGrade"])
                             if row.get("expectedGrade") is not None else None)
    return row


def configuration_label(key):
    model, pipeline, code, data, partition, inference, assessment = key
    settings = "unknown-settings" if inference == "null" else hashlib.sha256(inference.encode()).hexdigest()[:12]
    return " / ".join((model, pipeline or "legacy", code[:12] or "unknown-code",
                       data[:12] or "unknown-data", partition or "all", settings, assessment))


def percentile(values, probability):
    values = sorted(values)
    position = (len(values) - 1) * probability
    lower = int(position)
    upper = min(lower + 1, len(values) - 1)
    weight = position - lower
    return values[lower] * (1 - weight) + values[upper] * weight


def cluster_groups(rows):
    grouped = defaultdict(list)
    for row in rows:
        grouped[row["clusterId"]].append(row)
    return grouped


def bootstrap_mean(groups, field, seed):
    names = sorted(groups)
    if not names:
        return None
    rng = random.Random(seed)
    samples = []
    for _ in range(BOOTSTRAPS):
        selected = [rng.choice(names) for _ in names]
        sample_rows = [row for name in selected for row in groups[name]]
        samples.append(sum(int(row[field]) for row in sample_rows) / len(sample_rows))
    return percentile(samples, 0.025), percentile(samples, 0.975)


def weighted_accuracy(rows, field="exactMatch"):
    total_weight = sum(float(row["samplingWeight"]) for row in rows)
    if not total_weight:
        return None
    return sum(float(row["samplingWeight"]) * int(row[field]) for row in rows) / total_weight


def bootstrap_weighted_accuracy(rows, seed):
    strata = defaultdict(lambda: defaultdict(list))
    for row in rows:
        strata[row["expectedGrade"]][row["clusterId"]].append(row)
    if not strata:
        return None
    rng = random.Random(seed)
    samples = []
    for _ in range(BOOTSTRAPS):
        selected_rows = []
        for clusters in strata.values():
            names = sorted(clusters)
            selected = [rng.choice(names) for _ in names]
            selected_rows.extend(row for name in selected for row in clusters[name])
        samples.append(weighted_accuracy(selected_rows))
    return percentile(samples, 0.025), percentile(samples, 0.975)


def paired_difference(rows_a, rows_b, seed):
    def index(rows):
        result = {}
        for row in rows:
            key = (row["caseId"], row.get("repeatIndex", 0))
            if key in result:
                raise ValueError(f"重复评测记录 {key}")
            result[key] = row
        return result

    # Pair only the same data and evaluation partition. Repeated runs of a
    # case are averaged before resampling so they do not become extra cases.
    for field in ("dataSha256", "partition"):
        if {r.get(field) for r in rows_a} != {r.get(field) for r in rows_b}:
            return None
    if {r["modelId"] for r in rows_a} == {r["modelId"] for r in rows_b}:
        settings = lambda rows: {json.dumps(r.get("inferenceConfig"), sort_keys=True) for r in rows}
        if settings(rows_a) != settings(rows_b):
            return None
    indexed_a, indexed_b = index(rows_a), index(rows_b)
    paired = defaultdict(list)
    for key in sorted(indexed_a.keys() & indexed_b.keys()):
        left, right = indexed_a[key], indexed_b[key]
        for field in ("assessmentType", "expectedGrade", "expectedStatus", "clusterId", "samplingWeight"):
            if left.get(field) != right.get(field):
                raise ValueError(f"配对病例的 {field} 不一致，无法比较")
        paired[key[0]].append((left, right))
    a, b = {}, {}
    for case_id, pairs in paired.items():
        a[case_id] = dict(pairs[0][0], exactMatch=statistics.mean(p[0]["exactMatch"] for p in pairs))
        b[case_id] = dict(pairs[0][1], exactMatch=statistics.mean(p[1]["exactMatch"] for p in pairs))
    common = sorted(a)
    if not common:
        return None
    if all(a[case_id].get("gradingMode") == "grade_only" and b[case_id].get("gradingMode") == "grade_only" for case_id in common):
        strata = defaultdict(lambda: defaultdict(list))
        for case_id in common:
            left, right = a[case_id], b[case_id]
            key = (left["expectedGrade"], left["clusterId"])
            strata[key[0]][key[1]].append((left, right))
        weight = lambda pair: float(pair[0]["samplingWeight"])
        difference = lambda pair: float(pair[1]["exactMatch"]) - float(pair[0]["exactMatch"])
        denominator = sum(weight((a[case_id], b[case_id])) for case_id in common)
        observed = sum(weight((a[case_id], b[case_id])) * difference((a[case_id], b[case_id])) for case_id in common) / denominator
        rng = random.Random(seed)
        samples = []
        for _ in range(BOOTSTRAPS):
            selected_pairs = []
            for clusters in strata.values():
                names = sorted(clusters)
                selected = [rng.choice(names) for _ in names]
                selected_pairs.extend(pair for name in selected for pair in clusters[name])
            total = sum(weight(pair) for pair in selected_pairs)
            samples.append(sum(weight(pair) * difference(pair) for pair in selected_pairs) / total)
        return observed, percentile(samples, 0.025), percentile(samples, 0.975), len(common), sum(len(clusters) for clusters in strata.values())
    clusters = defaultdict(list)
    for case_id in common:
        clusters[a[case_id]["clusterId"]].append((a[case_id], b[case_id]))
    names = sorted(clusters)
    observed = statistics.mean(b[item]["exactMatch"] - a[item]["exactMatch"] for item in common)
    rng = random.Random(seed)
    samples = []
    for _ in range(BOOTSTRAPS):
        selected = [rng.choice(names) for _ in names]
        pairs = [pair for name in selected for pair in clusters[name]]
        samples.append(statistics.mean(right["exactMatch"] - left["exactMatch"] for left, right in pairs))
    return observed, percentile(samples, 0.025), percentile(samples, 0.975), len(common), len(names)


def accuracy(rows, field="exactMatch"):
    return sum(int(row[field]) for row in rows) / len(rows) if rows else None


def condition_diagnostics(rows):
    """Count cases with observed reasons; absent snapshots remain unclassified."""
    coverage = 0
    conditions, global_reasons, review_reasons = Counter(), Counter(), Counter()
    stage_runs, stage_reasons = Counter(), defaultdict(Counter)
    for row in rows:
        diagnostic = row.get("retrievalDiagnostics")
        if not isinstance(diagnostic, dict):
            continue
        coverage += 1
        reasons = set()
        stages = defaultdict(set)
        def collect_validation(value, stage):
            if isinstance(value, dict):
                reason = value.get("reason")
                if isinstance(reason, str) and reason.isascii() and reason.replace("_", "").isalnum():
                    stages[stage].add(reason)
                stages[stage].update(item["reason"] for item in value.get("conditionValidation") or []
                                     if isinstance(item, dict) and item.get("reason"))
                collect_validation(value.get("validation"), stage)
            elif isinstance(value, list):
                for item in value:
                    collect_validation(item, stage)
        for batch in diagnostic.get("inputBatches") or []:
            stage = "review" if batch.get("reviewProposal") else "initial"
            stages[stage]  # Record observed stages even when no validation was returned.
            collect_validation(batch.get("validation"), stage)
            collect_validation(batch.get("additionalValidation"), "additional")
            if batch.get("reviewProposal") or batch.get("reviewValidation"):
                stages["review"].update(item["reason"] for item in batch.get("reviewValidation") or []
                                        if item.get("reason"))
        comparison = diagnostic.get("globalComparison")
        for item in [*(diagnostic.get("comparisonRounds") or []), comparison]:
            if not isinstance(item, dict):
                continue
            stages["global"]
            collect_validation(item.get("pendingValidation"), "global")
            collect_validation(item.get("pendingExclusions"), "global")
            if item.get("pairwiseComparisons"):
                stages["pairwise"]
        if diagnostic.get("targetedReviewResults"):
            stages["targetedReview"]
        collect_validation(diagnostic.get("exclusionValidation"), "exclusion")
        for stage, observed in stages.items():
            stage_runs[stage] += 1
            stage_reasons[stage].update(observed)
            reasons.update(observed)
        conditions.update(reasons)
        rounds = list(diagnostic.get("comparisonRounds") or [])
        rounds.append(diagnostic.get("globalComparison"))
        global_reasons.update({item["validationReason"] for item in rounds
                               if isinstance(item, dict) and item.get("validationReason")})
        review_reasons.update({item["reason"] for item in diagnostic.get("exclusionValidation") or []
                               if item.get("reason")})
    return {"snapshotRuns": coverage, "unattributedRuns": len(rows) - coverage,
            "conditionReasonRuns": dict(conditions), "globalReasonRuns": dict(global_reasons),
            "exclusionReasonRuns": dict(review_reasons), "stageRuns": dict(stage_runs),
            "stageReasonRuns": {stage: dict(counts) for stage, counts in stage_reasons.items()}}


def paired_pipeline_deltas(rows_a, rows_b):
    """Descriptive changes on common runs only. Call after paired_difference validates the pair."""
    left = {(r["caseId"], r.get("repeatIndex", 0)): r for r in rows_a}
    right = {(r["caseId"], r.get("repeatIndex", 0)): r for r in rows_b}
    groups = defaultdict(list)
    for key in sorted(left.keys() & right.keys()):
        groups[left[key]["assessmentType"]].append((left[key], right[key]))
    for kind, pairs in sorted(groups.items()):
        a, b = zip(*pairs)
        before, after = pipeline_metrics(a), pipeline_metrics(b)
        rates = ("correctGradeCoverage", "wrongGradeRateAmongGradable", "refusalRateAmongGradable", "notMinorMatchRate")
        delta = {key: after[key] - before[key] if before[key] is not None and after[key] is not None else None
                 for key in rates}
        usage = [(x, y) for x, y in pairs if x.get("executionMetrics") and y.get("executionMetrics")]
        cost = None
        if usage:
            def total(row):
                u = row["executionMetrics"]
                return sum(u.get("calls", [])), u.get("promptTokens", 0), u.get("completionTokens", 0)
            cost = tuple(statistics.mean(total(y)[i] - total(x)[i] for x, y in usage) for i in range(3))
        yield kind, len(pairs), delta, after["falseRelease"] - before["falseRelease"], len(usage), cost


def pipeline_metrics(rows):
    grades = (["重伤一级", "重伤二级", "轻伤一级", "轻伤二级", "轻微伤"]
              if rows and rows[0].get("assessmentType") == "injury"
              else [f"{n}级伤残" for n in "一二三四五六七八九十"])
    rank = {grade: i for i, grade in enumerate(grades)}
    cases = defaultdict(list)
    for row in rows:
        cases[row["caseId"]].append(row)
    graded = [r for r in rows if r.get("expectedGrade") in rank]
    comparable = [r for r in graded if r.get("actualGrade") in rank and
                  (r.get("actualStatus") == "preliminary" or r.get("gradingMode") == "grade_only")]
    outputs = [r for r in rows if r.get("actualGrade") in rank]
    output_errors = sum(r.get("actualGrade") != r.get("expectedGrade") for r in outputs)
    negatives = [r for r in rows if r.get("expectedStatus") == "not_minor"]
    joint = [r for r in rows if r.get("statusMatch") is not None]
    wrong_grades = sum(r["actualGrade"] != r["expectedGrade"] for r in comparable)
    refusals = sum(not r.get("actualGrade") and not r.get("errorCode") and
                   r.get("actualStatus") in ("insufficient", "needs_review", "review") for r in graded)
    candidates = [r for r in graded if r.get("candidateHit") is not None]
    retained = [r for r in candidates if r.get("retainedHit") is not None]
    usage = [r["executionMetrics"] for r in rows if r.get("executionMetrics")]
    clause_hits = [r["clauseHit"] for r in rows if r.get("clauseHit") is not None]
    grade_hits = [r["gradeMatch"] for r in rows if r.get("gradeMatch") is not None]
    stage_calls = [sum(u.get("calls", [])[i] if len(u.get("calls", [])) > i else 0 for u in usage)
                   for i in range(4)]
    times = [r["elapsedSeconds"] for r in rows if not r.get("errorCode")]
    complete = [group for group in cases.values() if len(group) == group[0].get("repeatCount", 3)]
    rejected = [r for r in graded if r.get("correctModelRejected") is not None]
    evidence = [r["factEvidenceRecall"] for r in rows if r.get("factEvidenceRecall") is not None]
    input_hits = [r["modelInputHit"] for r in graded if r.get("modelInputHit") is not None]
    conditional = [r["modelGradeWhenInput"] for r in graded if r.get("modelGradeWhenInput") is not None]
    coverage = [r["conditionEvidenceCoverage"] for r in rows if r.get("conditionEvidenceCoverage") is not None]
    dimensions = defaultdict(list)
    precision = [r["dimensionPrecisionCounts"] for r in rows if r.get("dimensionPrecisionCounts") is not None]
    stage_hits = {}
    signals = defaultdict(list)
    for row in rows:
        for name, value in (row.get("errorSignals") or {}).items():
            if value is not None:
                signals[name].append(bool(value))
    for stage, field in (("retrieved", "candidateHit"), ("retained", "retainedHit"),
                         ("batchInput", "batchModelInputHit"), ("globalInput", "globalModelInputHit"),
                         ("programConfirmed", "programConfirmedHit"), ("final", "finalClauseHit")):
        known = [r[field] for r in graded if r.get(field) is not None]
        stage_hits[stage] = [sum(known), len(known)]
    for row in rows:
        for dimension, score in (row.get("dimensionRecall") or {}).items():
            dimensions[dimension].append(score)
    return {
        "runs": len(rows), "cases": len(cases), "correct": sum(r["exactMatch"] for r in rows),
        "errorSignals": {name: [sum(values), len(values)] for name, values in signals.items()},
        "inconsistentGradeStatus": sum(r.get("actualGrade") in rank and r.get("actualStatus") != "preliminary"
                                       and r.get("gradingMode") != "grade_only" for r in rows),
        "candidateHits": [sum(r["candidateHit"] for r in candidates), len(candidates)],
        "retainedHits": [sum(r["retainedHit"] for r in retained), len(retained)],
        "clauseStageHits": stage_hits,
        "gradableCases": len(graded),
        "gradedCases": len(comparable),
        "wrongGradeCases": wrong_grades,
        "gradeCoverage": len(comparable) / len(graded) if graded else None,
        "correctGradeCoverage": (len(comparable) - wrong_grades) / len(graded) if graded else None,
        "wrongGradeRateAmongGraded": wrong_grades / len(comparable) if comparable else None,
        "outputGradeCases": len(outputs),
        "outputGradeErrors": output_errors,
        "outputGradeErrorRate": output_errors / len(outputs) if outputs else None,
        "jointStatusGradeMatchRate": sum(r["exactMatch"] for r in joint) / len(joint) if joint else None,
        "finalClauseMatches": [sum(clause_hits), len(clause_hits)],
        "gradeMatches": [sum(grade_hits), len(grade_hits)],
        "notMinorCases": len(negatives),
        "notMinorMatchRate": (sum(r.get("actualStatus") == "not_minor" and not r.get("actualGrade") for r in negatives)
                              / len(negatives) if negatives else None),
        "wrongGradeRateAmongGradable": wrong_grades / len(graded) if graded else None,
        "refusalRateAmongGradable": refusals / len(graded) if graded else None,
        "gradeOnInsufficientOrNotMinor": sum(r.get("expectedStatus") in ("insufficient", "not_minor")
                                             and r.get("actualGrade") in rank for r in rows),
        "failedRequests": sum(bool(r.get("errorCode")) for r in rows),
        "falseNotMinor": sum(r.get("actualStatus") == "not_minor" and
                             (r.get("expectedGrade") in rank or r.get("expectedStatus") == "insufficient") for r in rows),
        "falseRelease": sum(r.get("actualStatus") == "preliminary" and
                            (r.get("expectedStatus") != "preliminary" or r.get("actualGrade") != r.get("expectedGrade"))
                            for r in rows),
        "overGrade": sum(rank[r["actualGrade"]] < rank[r["expectedGrade"]] for r in comparable),
        "underGrade": sum(rank[r["actualGrade"]] > rank[r["expectedGrade"]] for r in comparable),
        "falseGradeOnNotMinor": sum(r.get("expectedStatus") == "not_minor" and r.get("actualGrade") in rank
                                    for r in rows),
        "falseReject": refusals,
        "failureStages": dict(Counter(r["failureStage"] for r in rows if r.get("failureStage"))),
        "conditionDiagnostics": condition_diagnostics(rows),
        "completedCases": len(complete),
        "repeatConsistent": sum(len({(r.get("actualStatus"), r.get("actualGrade"), r.get("errorCode"))
                                     for r in group}) == 1 for group in complete),
        "correctModelRejected": [sum(r["correctModelRejected"] for r in rejected), len(rejected)],
        "factEvidenceRecall": statistics.mean(evidence) if evidence else None,
        "dimensionRecall": {key: statistics.mean(values) for key, values in dimensions.items()},
        "dimensionPrecision": (sum(p[0] for p in precision) / sum(p[1] for p in precision)
                               if precision and sum(p[1] for p in precision) else None),
        "modelInputHits": [sum(input_hits), len(input_hits)],
        "modelGradeWhenInput": [sum(conditional), len(conditional)],
        "conditionEvidenceCoverage": statistics.mean(coverage) if coverage else None,
        "gradedMaterialInsufficient": sum(r.get("expectedStatus") == "insufficient" and bool(r.get("actualGrade"))
                                          for r in rows),
        "modelCalls": sum(sum(u.get("calls", [])) for u in usage),
        "meanModelCalls": sum(sum(u.get("calls", [])) for u in usage) / len(usage) if usage else None,
        "modelCallsByStage": dict(zip(("transcribe", "extract", "review", "reference"), stage_calls)),
        "medianSeconds": round(statistics.median(times), 2) if times else None,
        "p95Seconds": round(percentile(times, .95), 2) if times else None,
        "promptTokens": sum(u.get("promptTokens", 0) for u in usage),
        "completionTokens": sum(u.get("completionTokens", 0) for u in usage),
        "reviewRuns": sum(len(u.get("calls", [])) > 2 and u["calls"][2] > 0 for u in usage),
        "inferenceSeconds": round(sum(u.get("inferenceMs", 0) for u in usage) / 1000, 2),
        "usageRuns": len(usage),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, default=HERE / "results.jsonl")
    parser.add_argument("--output", type=Path, default=HERE / "summary.md")
    parser.add_argument("--model-id", action="append", dest="model_ids", help="Include a model ID; repeat for multiple models")
    parser.add_argument("--pipeline-metrics", action="store_true", help="Print stage metrics grouped by assessment and pipeline")
    args = parser.parse_args()
    if not args.input.exists():
        parser.error(f"results file not found: {args.input}")
    if args.pipeline_metrics:
        groups = defaultdict(list)
        with args.input.open(encoding="utf-8") as source:
            for line in source:
                if line.strip():
                    row = normalize_scoring(json.loads(line))
                    if not args.model_ids or row["modelId"] in args.model_ids:
                        groups[configuration(row)].append(row)
        for key, rows in sorted(groups.items()):
            print(json.dumps({"group": key, **pipeline_metrics(rows)}, ensure_ascii=False))
        return

    by_model = defaultdict(list)
    model_order = []
    with args.input.open(encoding="utf-8") as source:
        for line in source:
            if not line.strip():
                continue
            row = normalize_scoring(json.loads(line))
            if args.model_ids and row["modelId"] not in args.model_ids:
                continue
            model = configuration(row)
            if model not in by_model:
                model_order.append(model)
            by_model[model].append(row)

    grade_only = bool(by_model) and all(
        row.get("gradingMode") == "grade_only"
        for rows in by_model.values()
        for row in rows
    )
    if grade_only:
        lines = [
            "# Qwen 模型规模评测结果",
            "",
            "真实病例主指标为按可用病例池等级占比加权的损伤等级准确率；原始抽样分层比例偏向覆盖稀有等级，因此同时列出样本内未加权准确率。分类文件夹标签仅作参考金标，请求失败计为错误。95% CI 在各等级内按案件条款簇 clusterId 重采样。",
            "",
            "| 模型 | 样本 | 未加权准确率 | 加权准确率 | 加权95% CI | 错误/超时 | 中位耗时秒 | P95秒 |",
            "|---|---:|---:|---:|---:|---:|---:|---:|",
        ]
    else:
        lines = [
            "# Qwen 模型规模评测结果",
            "",
            "主指标为全部样本中 status 与 grade 同时匹配的比例；请求失败计为错误。95% CI 按参考条款 clusterId 重采样。",
            "",
            "| 模型 | 样本 | 完全一致 | 95% CI | 伤情 | 伤残 | 已确认病例 | 不确定病例 | 错误/超时 | 中位耗时秒 | P95秒 |",
            "|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|",
        ]
    for index, model in enumerate(model_order):
        rows = by_model[model]
        label = configuration_label(model)
        groups = cluster_groups(rows)
        interval = bootstrap_weighted_accuracy(rows, 1200 + index) if grade_only else bootstrap_mean(groups, "exactMatch", 1200 + index)
        ci = f"{interval[0]:.1%}–{interval[1]:.1%}" if interval else "—"
        latency = [float(row["elapsedSeconds"]) for row in rows if not row.get("errorCode")]
        lat_median = f"{statistics.median(latency):.1f}" if latency else "—"
        lat_p95 = f"{percentile(latency, 0.95):.1f}" if latency else "—"
        subtype = lambda predicate: accuracy([row for row in rows if predicate(row)])
        format_accuracy = lambda value: f"{value:.1%}" if value is not None else "—"
        errors = sum(bool(row.get("errorCode")) or row.get("httpStatus") != 200 for row in rows)
        if grade_only:
            grade_counts = defaultdict(lambda: [0, 0])
            for row in rows:
                grade_counts[row["expectedGrade"]][0] += int(row["exactMatch"])
                grade_counts[row["expectedGrade"]][1] += 1
            grade_detail = ", ".join(
                f"{grade} {correct}/{total} ({correct / total:.1%})"
                for grade, (correct, total) in sorted(grade_counts.items())
            )
            lines.append(
                f"| {label} | {len(rows)} | {sum(int(row['exactMatch']) for row in rows)}/{len(rows)} "
                f"({format_accuracy(accuracy(rows))}) | {format_accuracy(weighted_accuracy(rows))} | {ci} | {errors} | {lat_median} | {lat_p95} |"
            )
            lines.append(f"\n{label} 分等级：{grade_detail}。")
        else:
            lines.append(
                f"| {label} | {len(rows)} | {sum(int(row['exactMatch']) for row in rows)}/{len(rows)} "
                f"({format_accuracy(accuracy(rows))}) | {ci} "
                f"| {format_accuracy(subtype(lambda row: row['assessmentType'] == 'injury'))} "
                f"| {format_accuracy(subtype(lambda row: row['assessmentType'] == 'disability'))} "
                f"| {format_accuracy(subtype(lambda row: row['caseKind'] == 'confirmed'))} "
                f"| {format_accuracy(subtype(lambda row: row['caseKind'] == 'uncertain'))} "
                f"| {errors} | {lat_median} | {lat_p95} |"
            )
    lines.extend(["", "## 判级与调用指标", "",
                  "按评估类型分别统计。等级符合率仅反映参考标签，不能证明专业鉴定准确率。"
                  "错级率与拒判率以参考可判级样本为分母。调用与 Token 仅统计记录了用量的运行。", "",
                  "| 配置 / 类型 | 条例命中 | 等级命中 | 正确等级输出率 | 错级率 | 拒判率 | 否定符合率 | 错误放行数 | 错误否定数 | 调用数 / 均值 | 输入 / 输出 Token | 用量记录数 |",
                  "|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|"])
    for model in model_order:
        by_type = defaultdict(list)
        for row in by_model[model]:
            by_type[row.get("assessmentType") or "unknown"].append(row)
        for kind, rows in sorted(by_type.items()):
            metrics = pipeline_metrics(rows)
            rate = lambda key: f"{metrics[key]:.1%}" if metrics[key] is not None else "—"
            usage = metrics["usageRuns"]
            calls = metrics["modelCalls"] if usage else "—"
            mean_calls = f"{metrics['meanModelCalls']:.2f}" if usage else "—"
            matches = lambda key: f"{metrics[key][0]}/{metrics[key][1]}" if metrics[key][1] else "—"
            tokens = f"{metrics['promptTokens']} / {metrics['completionTokens']}" if usage else "—"
            lines.append(f"| {configuration_label(model)} / {kind} | {matches('finalClauseMatches')} "
                         f"| {matches('gradeMatches')} | {rate('correctGradeCoverage')} "
                         f"| {rate('wrongGradeRateAmongGradable')} | {rate('refusalRateAmongGradable')} "
                         f"| {rate('notMinorMatchRate')} | {metrics['falseRelease']} | {metrics['falseNotMinor']} "
                         f"| {calls} / {mean_calls} | {tokens} | {usage} |")
    lines.extend(["", "## 成对模型差异", "", "正值表示后一模型更符合历史标签。按同一病例配对并按簇重采样。",
                  "unknown-settings 表示未记录推理配置，无法据此确认同配置对照。配置记录由运行者提供。", ""])
    lines.append("| 对比 | 加权等级准确率差 | 95% CI | 配对样本/簇 |" if grade_only else "| 对比 | 完全一致率差 | 95% CI | 配对样本/簇 |")
    lines.append("|---|---:|---:|---:|")
    paired_details = []
    for index, left in enumerate(model_order):
        for right in model_order[index + 1 :]:
            if left[-1] != right[-1]:
                continue
            difference = paired_difference(by_model[left], by_model[right], 4200 + index)
            if difference:
                observed, low, high, cases, clusters = difference
                lines.append(f"| {configuration_label(left)} → {configuration_label(right)} | {observed:+.1%} | {low:+.1%}–{high:+.1%} | {cases}/{clusters} |")
                for kind, count, delta, releases, usage, cost in paired_pipeline_deltas(by_model[left], by_model[right]):
                    rate = lambda key: f"{100 * delta[key]:+.1f}" if delta[key] is not None else "—"
                    costs = f"{cost[0]:+.2f} / {cost[1]:+.1f} / {cost[2]:+.1f}" if cost else "—"
                    paired_details.append(f"| {configuration_label(left)} → {configuration_label(right)} / {kind} | {count} "
                        f"| {rate('correctGradeCoverage')} | {rate('wrongGradeRateAmongGradable')} "
                        f"| {rate('refusalRateAmongGradable')} | {rate('notMinorMatchRate')} | {releases:+d} | {usage} | {costs} |")
    if paired_details:
        lines.extend(["", "## 配对判级与成本变化", "",
                      "仅使用双方均有记录的病例与重复序号。比率差以百分点计，方向为后者减前者，错误放行为数量差。"
                      "成本为双方均有用量记录的每次运行平均差，依次为调用、输入 Token、输出 Token。", "",
                      "| 对比 / 类型 | 配对运行 | 正确等级输出率差 | 错级率差 | 拒判率差 | 否定符合率差 | 错误放行数差 | 用量配对数 | 成本差 |",
                      "|---|---:|---:|---:|---:|---:|---:|---:|---:|", *paired_details])
    args.output.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"Wrote {args.output}")


if __name__ == "__main__":
    main()
