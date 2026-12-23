#!/usr/bin/env python3
"""Run a 300-case dataset against the local appraisal API and append compact scores."""

import argparse
import http.client
import hashlib
import json
import math
import time
from collections import defaultdict
from pathlib import Path


HERE = Path(__file__).resolve().parent


def request_case(base_url, case, timeout):
    from urllib.parse import urlsplit

    target = urlsplit(base_url)
    if target.scheme != "http" or not target.hostname:
        raise ValueError("base URL must be an http URL")
    path = (target.path.rstrip("/") + "/api/analyze") if target.path else "/api/analyze"
    if target.port and target.port != 80:
        connection = http.client.HTTPConnection(target.hostname, target.port, timeout=timeout)
    else:
        connection = http.client.HTTPConnection(target.hostname, timeout=timeout)
    body = json.dumps(
        {
            "assessmentType": case["assessmentType"],
            "description": case["description"],
            "treatmentStatus": case["treatmentStatus"],
            "forceReanalysis": True,
        },
        ensure_ascii=False,
    ).encode("utf-8")
    try:
        connection.request("POST", path, body, {"Content-Type": "application/json; charset=utf-8"})
        response = connection.getresponse()
        payload = json.loads(response.read().decode("utf-8"))
        if response.status != 200:
            error = payload.get("error", {})
            return None, response.status, error.get("code", "HTTP_ERROR"), error.get("requestId", "")
        result = payload.get("result", {})
        return result, response.status, "", result.get("requestId", "")
    finally:
        connection.close()


def existing_keys(path, model_id, pipeline, code_hash, data_hash, partition, repeat):
    if not path.exists():
        return set()
    keys = set()
    with path.open(encoding="utf-8") as source:
        for line in source:
            if not line.strip():
                continue
            row = json.loads(line)
            if (row.get("modelId"), row.get("pipeline"), row.get("dataSha256"), row.get("partition")) == (
                    model_id, pipeline, data_hash, partition):
                if row.get("codeSha256") != code_hash:
                    continue
                if row.get("repeatCount") != repeat:
                    raise ValueError("已有结果的重复次数不同")
                keys.add((row["caseId"], row.get("repeatIndex", 0)))
    return keys


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--model-id", required=True, help="Name plus parameter count and GGUF SHA prefix")
    parser.add_argument("--base-url", default="http://127.0.0.1:5300")
    parser.add_argument("--data", type=Path, default=HERE / "cases.jsonl")
    parser.add_argument("--output", type=Path, default=HERE / "results.jsonl")
    parser.add_argument("--timeout", type=int, default=360, help="Per-case HTTP timeout in seconds")
    parser.add_argument("--limit", type=int, help="Optional first-N pilot; omit for the full 300 cases")
    parser.add_argument("--repeat", type=int, default=3, help="Independent runs per case")
    parser.add_argument("--pipeline", default="current", help="服务端实际启用的流程标识")
    parser.add_argument("--expected-model", help="要求 API 返回的模型标识与此值一致")
    parser.add_argument("--partition", choices=("all", "development", "holdout"), default="all")
    parser.add_argument("--no-resume", action="store_true")
    args = parser.parse_args()
    if args.timeout < 1 or args.repeat < 1 or args.limit is not None and args.limit < 1:
        parser.error("timeout and limit must be positive")

    with args.data.open(encoding="utf-8") as source:
        cases = [json.loads(line) for line in source if line.strip()]
    if len(cases) != 300 or len({case["caseId"] for case in cases}) != len(cases):
        parser.error("dataset must contain 300 unique cases")
    data_hash = hashlib.sha256(args.data.read_bytes()).hexdigest()
    source = HERE.parents[1]
    files = sorted(p for directory in (source / "src" / "appraisal", source / "data")
                   for p in directory.rglob("*") if p.is_file() and p.suffix in (".cpp", ".hpp", ".py", ".json", ".txt"))
    digest = hashlib.sha256()
    for path in files:
        digest.update(path.relative_to(source).as_posix().encode())
        digest.update(path.read_bytes())
    code_hash = digest.hexdigest()
    done = set() if args.no_resume else existing_keys(args.output, args.model_id, args.pipeline, code_hash,
                                                     data_hash, args.partition, args.repeat)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if args.partition != "all":
        if any(not c.get("clusterId") for c in cases):
            parser.error("分组评测需要 clusterId")
        cases = [c for c in cases if (int(hashlib.sha256(str(c["clusterId"]).encode()).hexdigest(), 16) % 5 == 0)
                 == (args.partition == "holdout")]
    selected = sorted(cases, key=lambda c: hashlib.sha256(c["caseId"].encode()).digest())
    if args.limit:
        selected = selected[:args.limit]
    pending = [(case, i) for case in selected for i in range(args.repeat) if (case["caseId"], i) not in done]
    print(f"model={args.model_id}; total={len(cases)}; completed={len(done)}; pending={len(pending)}", flush=True)

    with args.output.open("a", encoding="utf-8", newline="\n") as output:
        for index, (case, repeat_index) in enumerate(pending, 1):
            started = time.perf_counter()
            error_code = ""
            try:
                result, http_status, error_code, request_id = request_case(args.base_url, case, args.timeout)
                if result and args.expected_model and result.get("model") != args.expected_model:
                    raise RuntimeError("API model does not match --expected-model")
                elapsed = time.perf_counter() - started
                actual_status = result.get("status") if result else None
                actual_grade = result.get("grade") if result else None
                actual_clauses = sorted(
                    reference.get("id", "")
                    for reference in (result or {}).get("references", [])
                    if reference.get("relation") == "supports"
                )
                expected = case["expected"]
                grade_only = case.get("gradingMode") == "grade_only"
                exact_match = actual_grade == expected["grade"] if grade_only else (
                    actual_status == expected["status"] and actual_grade == expected["grade"]
                )
                row = {
                    "modelId": args.model_id,
                    "caseId": case["caseId"],
                    "clusterId": case["clusterId"],
                    "assessmentType": case["assessmentType"],
                    "caseKind": case["caseKind"],
                    "gradingMode": case.get("gradingMode", "status_and_grade"),
                    "samplingWeight": case.get("samplingWeight"),
                    "expectedStatus": expected["status"],
                    "expectedGrade": expected["grade"],
                    "actualStatus": actual_status,
                    "actualGrade": actual_grade,
                    "exactMatch": int(exact_match),
                    "statusMatch": None if grade_only else int(actual_status == expected["status"]),
                    "gradeMatch": int(actual_grade == expected["grade"]),
                    "clauseHit": int(case["referenceClause"] in actual_clauses) if case.get("referenceClause") else None,
                    "httpStatus": http_status,
                    "errorCode": error_code,
                    "requestId": request_id,
                    "actualModel": (result or {}).get("model"),
                    "routing": (result or {}).get("routing"),
                    "selectedClauses": actual_clauses,
                    "elapsedSeconds": round(elapsed, 3),
                }
            except (OSError, TimeoutError, http.client.HTTPException, ValueError, KeyError, TypeError) as error:
                elapsed = time.perf_counter() - started
                row = {
                    "modelId": args.model_id,
                    "caseId": case["caseId"],
                    "clusterId": case["clusterId"],
                    "assessmentType": case["assessmentType"],
                    "caseKind": case["caseKind"],
                    "gradingMode": case.get("gradingMode", "status_and_grade"),
                    "samplingWeight": case.get("samplingWeight"),
                    "expectedStatus": case["expected"]["status"],
                    "expectedGrade": case["expected"]["grade"],
                    "actualStatus": None,
                    "actualGrade": None,
                    "exactMatch": 0,
                    "statusMatch": 0,
                    "gradeMatch": 0,
                    "clauseHit": 0,
                    "httpStatus": None,
                    "errorCode": type(error).__name__,
                    "requestId": "",
                    "elapsedSeconds": round(elapsed, 3),
                }
            row["repeatIndex"] = repeat_index
            row.update(pipeline=args.pipeline, codeSha256=code_hash, dataSha256=data_hash, partition=args.partition,
                       repeatCount=args.repeat)
            output.write(json.dumps(row, ensure_ascii=False, sort_keys=True) + "\n")
            output.flush()
            if index % 5 == 0 or index == len(pending):
                print(f"{index}/{len(pending)} last={case['caseId']} {row['elapsedSeconds']:.1f}s {row['errorCode']}", flush=True)


if __name__ == "__main__":
    main()
