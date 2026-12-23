#!/usr/bin/env python3
"""Summarize model comparisons with clause-cluster bootstrap intervals."""

import argparse
import json
import random
import statistics
from collections import defaultdict
from pathlib import Path


HERE = Path(__file__).resolve().parent
BOOTSTRAPS = 10000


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
    a = {row["caseId"]: row for row in rows_a}
    b = {row["caseId"]: row for row in rows_b}
    common = sorted(set(a) & set(b))
    if not common:
        return None
    if all(a[case_id].get("gradingMode") == "grade_only" and b[case_id].get("gradingMode") == "grade_only" for case_id in common):
        strata = defaultdict(lambda: defaultdict(list))
        for case_id in common:
            left, right = a[case_id], b[case_id]
            key = (left["expectedGrade"], left["clusterId"])
            strata[key[0]][key[1]].append((left, right))
        weight = lambda pair: float(pair[0]["samplingWeight"])
        difference = lambda pair: int(pair[1]["exactMatch"]) - int(pair[0]["exactMatch"])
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--input", type=Path, default=HERE / "results.jsonl")
    parser.add_argument("--output", type=Path, default=HERE / "summary.md")
    parser.add_argument("--model-id", action="append", dest="model_ids", help="Include a model ID; repeat for multiple models")
    args = parser.parse_args()
    if not args.input.exists():
        parser.error(f"results file not found: {args.input}")

    by_model = defaultdict(list)
    model_order = []
    with args.input.open(encoding="utf-8") as source:
        for line in source:
            if not line.strip():
                continue
            row = json.loads(line)
            model = row["modelId"]
            if args.model_ids and model not in args.model_ids:
                continue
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
                f"| {model} | {len(rows)} | {sum(int(row['exactMatch']) for row in rows)}/{len(rows)} "
                f"({format_accuracy(accuracy(rows))}) | {format_accuracy(weighted_accuracy(rows))} | {ci} | {errors} | {lat_median} | {lat_p95} |"
            )
            lines.append(f"\n{model} 分等级：{grade_detail}。")
        else:
            lines.append(
                f"| {model} | {len(rows)} | {sum(int(row['exactMatch']) for row in rows)}/{len(rows)} "
                f"({format_accuracy(accuracy(rows))}) | {ci} "
                f"| {format_accuracy(subtype(lambda row: row['assessmentType'] == 'injury'))} "
                f"| {format_accuracy(subtype(lambda row: row['assessmentType'] == 'disability'))} "
                f"| {format_accuracy(subtype(lambda row: row['caseKind'] == 'confirmed'))} "
                f"| {format_accuracy(subtype(lambda row: row['caseKind'] == 'uncertain'))} "
                f"| {errors} | {lat_median} | {lat_p95} |"
            )
    lines.extend(["", "## 成对模型差异", "", "正值表示后一模型更准确；差值按同一批 caseId 配对，并按 cluster bootstrap。", ""])
    lines.append("| 对比 | 加权等级准确率差 | 95% CI | 配对样本/簇 |" if grade_only else "| 对比 | 完全一致率差 | 95% CI | 配对样本/簇 |")
    lines.append("|---|---:|---:|---:|")
    for index, left in enumerate(model_order):
        for right in model_order[index + 1 :]:
            difference = paired_difference(by_model[left], by_model[right], 4200 + index)
            if difference:
                observed, low, high, cases, clusters = difference
                lines.append(f"| {left} → {right} | {observed:+.1%} | {low:+.1%}–{high:+.1%} | {cases}/{clusters} |")
    args.output.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"Wrote {args.output}")


if __name__ == "__main__":
    main()
