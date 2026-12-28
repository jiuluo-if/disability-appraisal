#!/usr/bin/env python3
"""Run local appraisal cases against the API and append compact scores."""

import argparse
import http.client
import hashlib
import json
import math
import re
import subprocess
import time
from collections import Counter, defaultdict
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
            "treatmentStatus": case.get("treatmentStatus", "unknown"),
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


def existing_keys(path, model_id, pipeline, code_hash, data_hash, partition, repeat, inference_config=None):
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
                if row.get("inferenceConfig") != inference_config:
                    continue
                if row.get("repeatCount") != repeat and not (repeat == 1 and row.get("repeatCount", 0) >= 1):
                    raise ValueError("已有结果的重复次数不同")
                if row.get("repeatIndex", 0) < repeat:
                    keys.add((row["caseId"], row.get("repeatIndex", 0)))
    return keys


def normalize_cases(raw):
    """Accept the development file's label format without changing its contents."""
    cases = []
    for source in raw:
        case = dict(source)
        # Apply the same boundary to both label formats before any request.
        section = re.search(
            r"(?m)^[ \t]*(?:[一二三四五六七八九十0-9]+[、.．]|\([一二三四五六七八九十0-9]+\))[ \t]*"
            r"【?(?:论证|分析说明|分析意见|鉴定意见|鉴定结论|鉴定结果)(?:[:：】]|[ \t]*$)"
            r"|(?:原|既往|此前|上次|前次|伤情|伤残)?鉴定(?:结论|意见|结果)(?:[:：]|认为|认定|为)"
            r"|(?:参考答案|参考等级|参考结论|标准答案)[:：]"
            r"|标准原文|标准条文|条文原文|条款原文|(?:引用|摘录|照录)了?(?:标准|条文|条款)"
            r"|结论[ \t\r\n:：]*(?:[一二三四五六七八九十0-9]+级伤残|[轻重]伤[一二]级|轻微伤)"
            r"|(?:评定为|鉴定为|评为|构成)(?:[一二三四五六七八九十0-9]+级伤残|[轻重]伤[一二]级|轻微伤)",
            case["description"])
        if section:
            case["description"] = case["description"][:section.start()].rstrip()
            case["inputPolicy"] = "facts-before-analysis-heading"
        if isinstance(case["expected"], str):
            label = case["expected"]
            case.setdefault("inputPolicy", "facts-before-analysis-heading")
            status = {"材料不足": "insufficient", "不构成轻微伤": "not_minor"}.get(label, "preliminary")
            case["expected"] = {"status": status, "grade": label if status == "preliminary" else None}
            case["referenceClauses"] = case.get("referenceClauses") or {"allowed": [], "primary": None}
            case["caseKind"] = status
            case["referenceClause"] = case["referenceClauses"].get("primary")
        case.setdefault("referenceClauses", {"allowed": [case["referenceClause"]] if case.get("referenceClause") else [],
                                             "primary": case.get("referenceClause")})
        cases.append(case)
    return cases


def predicted_status(result):
    return result.get("status")


def strict_match(expected_status, expected_grade, actual_status, actual_grade, grade_only=False):
    if grade_only:
        return actual_grade == expected_grade and (expected_status is None or actual_status == expected_status)
    return actual_status == expected_status and actual_grade == expected_grade


def error_signals(case, actual_status, actual_grade, diagnostics, evidence_recall):
    """Report observable stage signals; absent reference annotations stay unknown."""
    expected = case["expected"]
    allowed = set((case.get("referenceClauses") or {}).get("allowed") or [])
    if case.get("referenceClause"):
        allowed.add(case["referenceClause"])
    def hit(key):
        return bool(allowed.intersection(diagnostics[key] or [])) if allowed and key in diagnostics else None
    retrieved, retained, sent = (hit(key) for key in
                                 ("candidateClauseIds", "retainedClauseIds", "modelInputClauseIds"))
    required = set(case.get("referenceConditionIds") or [])
    reasons = {}
    traces = [diagnostics.get("conditionValidation") or []]
    traces.extend((batch.get("validation") or {}).get("conditionValidation") or []
                  for batch in diagnostics.get("inputBatches") or [])
    relevant_trace = False
    binding_unresolved = False
    for trace in traces:
        for item in trace:
            cid = item.get("conditionId")
            if not isinstance(cid, str):
                continue
            if cid in required or cid in allowed or any(cid.startswith(clause + ":") for clause in allowed):
                relevant_trace = True
                binding_unresolved |= item.get("reason") == "condition_or_injury_binding_unresolved"
            if cid in required:
                reasons.setdefault(cid, set()).add(item.get("reason"))
    unanswered, semantic_unresolved = [], []
    for batch in diagnostics.get("inputBatches") or []:
        selected = batch.get("modelClauseId")
        if not isinstance(selected, str):
            continue
        validation = batch.get("validation") or {}
        rebound = {entry.get("from"): entry.get("to") for entry in validation.get("conditionRebindings") or []}
        checked = {rebound.get(check.get("conditionId"), check.get("conditionId"))
                   for check in batch.get("checks") or []}
        for item in validation.get("conditionValidation") or []:
            cid, reason = item.get("conditionId"), item.get("reason")
            if not isinstance(cid, str) or not cid.startswith(selected + ":"):
                continue
            if reason == "semantic_unresolved":
                unanswered.append(cid not in checked)
            elif reason in ("semantic_grounding_missing", "site_unconfirmed", "quote_conflicted"):
                semantic_unresolved.append(cid in checked)
    return {
        "factOmission": evidence_recall < 1 if evidence_recall is not None else None,
        "retrievalOmission": not retrieved if retrieved is not None else None,
        "candidateNotSent": retained and not sent if retained is not None and sent is not None else None,
        "requiredConditionContradicted": any("objective_contradicted" in r for r in reasons.values()) if reasons else None,
        "requiredSemanticUnresolved": any(r.intersection({"semantic_unresolved", "semantic_grounding_missing", "site_unconfirmed"})
                                          for r in reasons.values()) if reasons else None,
        "injuryBindingUnresolved": binding_unresolved if relevant_trace else None,
        # These are observable pipeline signals, not clinical error labels.
        "modelConditionUnanswered": any(unanswered) if unanswered else None,
        "semanticValidationUnresolved": any(semantic_unresolved) if semantic_unresolved else None,
        "falseReject": expected["status"] == "preliminary" and actual_status in ("insufficient", "needs_review", "review", "not_minor"),
        "falseRelease": actual_status == "preliminary" and
                        (expected["status"] != "preliminary" or actual_grade != expected["grade"]),
        "wrongGrade": (actual_status == "preliminary" and actual_grade != expected["grade"])
                      if expected["status"] == "preliminary" else None,
        "correctGradeOutput": (actual_status == "preliminary" and actual_grade == expected["grade"])
                              if expected["status"] == "preliminary" else None,
        "negativeMatch": actual_status == "not_minor" if expected["status"] == "not_minor" else None,
        "statusError": actual_status != expected["status"],
    }


def proposal_metrics(diagnostics, grades, expected_grade):
    """Aggregate actual proposals across batches and reviews."""
    if not any(key in diagnostics for key in ("inputBatches", "globalComparison", "comparisonRounds",
                                               "targetedReviewResults", "exclusionComparison")):
        return None
    proposed, grade_proposed = set(), set()
    def add_proposal(proposal):
        if not isinstance(proposal, dict):
            return
        if proposal.get("status") in ("grade", "review") and proposal.get("clauseId"):
            proposed.add(proposal["clauseId"])
            if proposal.get("status") == "grade":
                grade_proposed.add(proposal["clauseId"])
        additional = {s["clauseId"] for s in proposal.get("additionalSelections") or []
                      if isinstance(s, dict) and s.get("clauseId")}
        proposed.update(additional)
        grade_proposed.update(additional)

    for batch in diagnostics.get("inputBatches") or []:
        if not isinstance(batch.get("initialProposal"), dict) and batch.get("status") in ("grade", "review"):
            if batch.get("modelClauseId"):
                proposed.add(batch["modelClauseId"])
                if batch.get("status") == "grade":
                    grade_proposed.add(batch["modelClauseId"])
        for proposal in (batch.get("initialProposal"), batch.get("reviewProposal")):
            add_proposal(proposal)
    add_proposal(diagnostics.get("globalComparison"))
    for proposal in diagnostics.get("comparisonRounds") or []:
        add_proposal(proposal)
    for review in diagnostics.get("targetedReviewResults") or []:
        if isinstance(review, dict):
            add_proposal(review.get("result"))
    exclusion = diagnostics.get("exclusionComparison")
    add_proposal(exclusion)
    if isinstance(exclusion, dict):
        add_proposal(exclusion.get("caseDecision"))
        for proposal in exclusion.get("packetReviews") or []:
            add_proposal(proposal)
    validated = None
    if "validatedProposals" in diagnostics:
        validated = {ref["id"] for proposal in diagnostics.get("validatedProposals") or []
                     for ref in proposal.get("references") or [] if ref.get("relation") == "supports"}
    correct = {clause for clause in grade_proposed if grades.get(clause) == expected_grade} if expected_grade else set()
    return {
        "proposed": sorted(proposed),
        "gradeProposed": sorted(grade_proposed),
        "validated": sorted(validated) if validated is not None else None,
        "unvalidatedProposals": sorted(proposed - validated) if validated is not None else None,
        "accepted": any(b.get("accepted") is True for b in diagnostics.get("inputBatches") or []),
        "correctGradeProposed": bool(correct) if expected_grade else None,
        "correctGradeConsidered": any(grades.get(c) == expected_grade for c in proposed) if expected_grade else None,
        "correctGradeRejected": (bool(correct and not any(grades.get(c) == expected_grade for c in validated))
                                 if expected_grade and validated is not None else None),
    }


def reference_condition_reasons(allowed, diagnostics):
    """Report observed condition reasons, without inferring medical causation."""
    if not allowed:
        return None
    reasons = defaultdict(set)

    def collect(validation, batch=None):
        if not isinstance(validation, dict):
            return
        delivered = set((batch or {}).get("deliveredConditionIds") or [])
        checked = {c.get("conditionId") for c in (batch or {}).get("checks") or []
                   if isinstance(c, dict)}
        for item in validation.get("conditionValidation") or []:
            if not isinstance(item, dict):
                continue
            cid, reason = item.get("conditionId"), item.get("reason")
            if not isinstance(cid, str) or not isinstance(reason, str):
                continue
            if not any(cid.startswith(clause + ":") for clause in allowed):
                continue
            reasons[cid].add(reason)
            if reason == "semantic_unresolved" and cid in delivered and "checks" in (batch or {}) and cid not in checked:
                reasons[cid].add("model_condition_unanswered")

    collect(diagnostics)
    for batch in diagnostics.get("inputBatches") or []:
        if isinstance(batch, dict):
            collect(batch.get("validation"), batch)
    return {cid: sorted(values) for cid, values in sorted(reasons.items())} or None


def failure_stage(allowed, expected_grade, actual_grade, actual_status, diagnostics, proposals, expected_status=None):
    """Locate a label mismatch without treating a stage failure as medical proof."""
    if actual_status == "preliminary" and expected_status not in (None, "preliminary"):
        return "false_release"
    if actual_status == "not_minor" and expected_status not in (None, "not_minor"):
        return "false_not_minor"
    if expected_status == "not_minor":
        if actual_status == "not_minor":
            return None
        if "exclusionComparison" not in diagnostics and "inputBatches" not in diagnostics:
            return "cause_unknown"
        comparison = diagnostics.get("exclusionComparison")
        if isinstance(comparison, dict) and comparison.get("status") == "not_minor":
            return "negative_global_validation_failed"
        if any(b.get("status") == "not_minor" for b in diagnostics.get("inputBatches") or []):
            return "negative_global_not_confirmed"
        return "negative_not_proposed"
    if actual_status == "preliminary" and actual_grade == expected_grade and expected_grade:
        return None
    if not allowed or not expected_grade:
        return "cause_unknown" if actual_status != expected_status else None
    stages = ("candidateClauseIds", "retainedClauseIds", "programConfirmedClauseIds",
              "batchModelInputClauseIds", "globalModelInputClauseIds")
    if any(key not in diagnostics for key in stages):
        return "cause_unknown"
    retrieved, retained, confirmed, batch, global_input = (
        set(diagnostics[key] or []) for key in stages)
    if not allowed & retrieved:
        return "retrieval_miss"
    if not allowed & retained:
        return "retention_miss"
    if allowed & confirmed or (proposals and proposals["validated"] is not None
                               and allowed.intersection(proposals["validated"])):
        comparison = diagnostics.get("globalComparison")
        if actual_status != "preliminary" and isinstance(comparison, dict):
            reason = comparison.get("validationReason")
            if reason in ("unresolved_higher_grade_clause", "unresolved_review_only_clause"):
                return "global_pending_higher_clause"
            if reason == "unresolved_relevant_clause":
                return "global_pending_relevant_clause"
            if reason == "higher_validated_grade":
                return "global_selection_conflict"
            if comparison.get("clauseId") is None:
                return "global_comparison_unresolved"
        return "validated_not_selected"
    if not allowed & (batch | global_input):
        return "retained_not_sent"
    if proposals is None:
        return None
    if allowed.intersection(proposals["proposed"]):
        return "proposed_not_validated"
    return "model_not_proposed"


def grade_order(assessment_type):
    return (["重伤一级", "重伤二级", "轻伤一级", "轻伤二级", "轻微伤"] if assessment_type == "injury" else
            ["一级伤残", "二级伤残", "三级伤残", "四级伤残", "五级伤残", "六级伤残", "七级伤残", "八级伤残", "九级伤残", "十级伤残"])


def recheck_recorded_selection(assessment_type, comparison, replays, individual_count=None):
    """Compare a recorded selection with current proofs without making a new medical choice."""
    if not isinstance(comparison, dict) or not comparison.get("clauseId"):
        return None
    selected = comparison["clauseId"]
    order = grade_order(assessment_type)
    # A combined replay can expose conflicting witnesses hidden by individual
    # checks. Its result supersedes individual results for the same clause.
    effective = {}
    for index, proposal in enumerate(replays):
        cid = proposal["clauseId"]
        if individual_count is not None and index >= individual_count:
            effective[cid] = proposal
        elif cid not in effective or proposal.get("status") == "preliminary":
            effective[cid] = proposal
    grades = {cid: p["grade"] for cid, p in effective.items()
              if p.get("status") == "preliminary" and p.get("grade") in order}
    if selected not in grades:
        return {"state": "selected_not_revalidated", "selectedClause": selected, "higherClauses": []}
    higher = sorted(cid for cid, grade in grades.items() if order.index(grade) < order.index(grades[selected]))
    return {"state": "higher_proof_requires_scope_review" if higher else "selected_revalidated",
            "selectedClause": selected, "higherClauses": higher}


def replay_snapshot(cases, args):
    """Recheck stored proposals locally without calling an inference service."""
    by_id = {case["caseId"]: case for case in cases}
    totals, reasons, combined_reasons, semantic_inputs, seen_cases = Counter(), Counter(), Counter(), Counter(), set()
    retrieval = Counter()
    proof_states, execution_states = Counter(), Counter()
    comparison_states = Counter()
    revalidated_comparisons = Counter()
    semantic_relations = Counter()
    case_details = []
    with args.replay_snapshot.open(encoding="utf-8") as source:
        for line in source:
            if not line.strip():
                continue
            row = json.loads(line)
            if args.replay_pipeline and row.get("pipeline") != args.replay_pipeline:
                continue
            case = by_id.get(row["caseId"])
            if case is None or case["assessmentType"] != row["assessmentType"]:
                raise ValueError("回放病例与输入数据不匹配")
            if args.assessment_type != "all" and case["assessmentType"] != args.assessment_type:
                continue
            if args.case_id and case["caseId"] not in args.case_id:
                continue
            diag = row.get("retrievalDiagnostics") or {}
            comparison = diag.get("globalComparison") or {}
            if isinstance(comparison, dict):
                reason = comparison.get("validationReason")
                if reason:
                    comparison_states[reason] += 1
                elif not comparison.get("clauseId") and comparison:
                    comparison_states["no_selection"] += 1
                elif comparison.get("clauseId"):
                    comparison_states["selected"] += 1
            proposals, seen = [], set()
            by_clause = defaultdict(list)
            def add_checks(checks):
                checks_by_clause = defaultdict(list)
                for check in checks:
                    cid = check.get("conditionId")
                    if isinstance(cid, str) and ":" in cid:
                        check = dict(check)
                        relation = check.get("relation")
                        if "status" not in check:
                            check["status"] = ("contradicted" if relation == "contradiction" else
                                               "satisfied" if relation in ("direct", "synonym", "subtype", "causal")
                                               else "conflict" if relation == "conflict" else "unknown")
                        group = checks_by_clause[cid.rsplit(":", 1)[0]]
                        if check not in group:
                            group.append(check)
                for clause, checks in checks_by_clause.items():
                    key = json.dumps([clause, checks], sort_keys=True, ensure_ascii=False)
                    if key not in seen:
                        seen.add(key)
                        proposals.append({"clauseId": clause, "checks": checks})
                        by_clause[clause].append(checks)
            for batch in diag.get("inputBatches") or []:
                add_checks(batch.get("checks") or [])
            def collect_checks(value):
                if isinstance(value, dict):
                    if isinstance(value.get("conditionId"), str) and "relation" in value:
                        yield value
                    model = value.get("model")
                    if isinstance(model, dict) and "relation" in model and isinstance(value.get("conditionId"), str):
                        yield dict(model, conditionId=value["conditionId"])
                    for key, child in value.items():
                        if key != "model":
                            yield from collect_checks(child)
                elif isinstance(value, list):
                    for child in value:
                        yield from collect_checks(child)
            # Global and targeted reviews can supply evidence absent from the
            # initial batch. Replay those witnesses as well.
            for stage in ("globalComparison", "targetedReviewResults", "comparisonRounds", "validatedProposals"):
                add_checks(collect_checks(diag.get(stage)))
            individual_count = len(proposals)
            for clause, groups in by_clause.items():
                if len(groups) < 2:
                    continue
                checks, fingerprints = [], set()
                for group in groups:
                    for check in group:
                        fingerprint = json.dumps(
                            [check.get(key) for key in ("conditionId", "status", "relation", "passageId",
                                                        "quote", "factIds", "siteMapping")],
                            sort_keys=True, ensure_ascii=False)
                        if fingerprint not in fingerprints:
                            fingerprints.add(fingerprint)
                            checks.append(check)
                proposals.append({"clauseId": clause, "checks": checks})
            snapshot = row.get("evidenceSnapshot") or {}
            # Only source text and recorded evidence enter the rule engine.
            request = {"description": case["description"], "clauses": [], "proposals": proposals,
                       "snapshotFacts": snapshot.get("facts") or [], "conflicts": snapshot.get("conflicts") or []}
            exclusion_checks = []
            def collect_exclusions(value):
                if isinstance(value, dict):
                    if (isinstance(value.get("conditionId"), str) and
                            value.get("relation") == "contradiction" and value.get("quote") and value.get("passageId")):
                        check = dict(value, status="contradicted", factIds=[])
                        if check not in exclusion_checks:
                            exclusion_checks.append(check)
                    for child in value.values():
                        collect_exclusions(child)
                elif isinstance(value, list):
                    for child in value:
                        collect_exclusions(child)
            for stage in ("inputBatches", "globalComparison", "targetedReviewResults", "exclusionComparison"):
                collect_exclusions(diag.get(stage))
            if exclusion_checks:
                request["exclusionChecks"] = exclusion_checks
            process = subprocess.run([str(args.replay_executable.resolve()), "--inspect", case["assessmentType"]],
                                     input=json.dumps(request, ensure_ascii=False), capture_output=True,
                                     encoding="utf-8", timeout=args.timeout, check=False)
            if process.returncode:
                raise RuntimeError("离线规则回放失败，请检查可执行文件及数据格式")
            result = json.loads(process.stdout)
            selection_audit = recheck_recorded_selection(case["assessmentType"], comparison, result["replay"], individual_count)
            if selection_audit:
                revalidated_comparisons[selection_audit["state"]] += 1
            seen_cases.add(case["caseId"])
            totals["runs"] += 1
            exclusion = result.get("exclusionReplay")
            if isinstance(exclusion, dict):
                totals["exclusionAccepted" if exclusion.get("accepted") else "exclusionUnconfirmed"] += 1
            # Labels are used only here, after the rule process has returned.
            # Deferred clauses are reachable in principle, not necessarily sent.
            targets = set((case.get("referenceClauses") or {}).get("allowed") or [])
            if case.get("referenceClause"):
                targets.add(case["referenceClause"])
            if targets:
                initial = set(result.get("evidenceCandidateIds") or [])
                deferred = set(result.get("deferredCandidateIds") or [])
                retrieval["annotatedRuns"] += 1
                retrieval["initialHit"] += bool(targets & initial)
                retrieval["reachableHit"] += bool(targets & (initial | deferred))
                retrieval["unreachable"] += not bool(targets & (initial | deferred))
                retrieval["initialCandidates"] += len(initial)
                retrieval["deferredCandidates"] += len(deferred)
            for index, proposal in enumerate(result["replay"]):
                checks = proposals[index]["checks"]
                for item in proposal["validation"].get("conditionValidation", []):
                    if item.get("reason") == "semantic_supported":
                        relations = {check.get("relation", "unknown") for check in checks
                                     if check.get("conditionId") == item.get("conditionId")}
                        semantic_relations["+".join(sorted(relations)) if relations else "no_check"] += 1
                    if item.get("proofState"):
                        proof_states[item["proofState"]] += 1
                    if item.get("executionState"):
                        execution_states[item["executionState"]] += 1
            # Older snapshots predate blockingClauses. Reconstruct only
            # the rank guard's inputs, without inferring medical applicability.
            historical_blockers = []
            if isinstance(comparison, dict) and comparison.get("validationReason") == "higher_validated_grade":
                order = grade_order(case["assessmentType"])
                grades = {ref["id"]: proposal.get("grade") for proposal in diag.get("validatedProposals", [])
                          for ref in proposal.get("references", []) if "id" in ref}
                selected_grade = grades.get(comparison.get("clauseId"))
                if selected_grade in order:
                    historical_blockers = sorted(cid for cid, grade in grades.items()
                                                 if grade in order and order.index(grade) < order.index(selected_grade))
            def condition_details(index, proposal):
                checks = proposals[index]["checks"]
                details = []
                for item in proposal["validation"].get("conditionValidation", []):
                    cid = item.get("conditionId")
                    inputs = [check for check in checks if check.get("conditionId") == cid]
                    details.append({"conditionId": cid, "reason": item.get("reason"),
                                    "proofState": item.get("proofState"),
                                    "executionState": item.get("executionState"),
                                    "relations": sorted({check.get("relation", "unknown") for check in inputs}),
                                    "hasQuote": any(bool(check.get("quote")) for check in inputs)})
                return details
            if args.replay_case_details:
                case_details.append({
                    "caseId": case["caseId"], "historicalFailureStage": row.get("failureStage"),
                    "revalidatedSelection": selection_audit,
                    "exclusionReplay": exclusion,
                    "historicalComparison": {
                        "selectedClause": comparison.get("clauseId"),
                        "validationReason": comparison.get("validationReason"),
                        "blockingClauses": comparison.get("blockingClauses", []),
                        "reconstructedHigherClauses": historical_blockers
                    } if isinstance(comparison, dict) else None,
                    "proposals": [
                        {"clauseId": proposals[i]["clauseId"], "status": proposal["status"],
                         "unresolvedCause": proposal.get("unresolvedCause"),
                         "conditions": condition_details(i, proposal),
                         "reasons": dict(Counter(item["reason"] for item in
                             proposal["validation"].get("conditionValidation", []) if "reason" in item))}
                        for i, proposal in enumerate(result["replay"]) if i < individual_count
                    ],
                    "combined": [
                        {"clauseId": proposals[i]["clauseId"], "status": proposal["status"],
                         "unresolvedCause": proposal.get("unresolvedCause")}
                        for i, proposal in enumerate(result["replay"]) if i >= individual_count
                    ]
                })
            for index, proposal in enumerate(result["replay"]):
                combined = index >= individual_count
                totals["combinedProposals" if combined else "proposals"] += 1
                totals[("combinedStatus:" if combined else "status:") + proposal["status"]] += 1
                if proposal.get("bindingReplayStatus"):
                    totals["bindingReplay:" + proposal["bindingReplayStatus"]] += 1
                if proposal.get("unresolvedCause"):
                    totals["unresolved:" + proposal["unresolvedCause"]] += 1
                (combined_reasons if combined else reasons).update(item["reason"] for item in
                    proposal["validation"].get("conditionValidation", []) if "reason" in item)
                if not combined:
                    checks = proposals[index]["checks"]
                    for item in proposal["validation"].get("conditionValidation", []):
                        if item.get("reason") != "semantic_unresolved":
                            continue
                        statuses = {check.get("status", "missing") for check in checks
                                    if check.get("conditionId") == item.get("conditionId")}
                        semantic_inputs["+".join(sorted(statuses)) if statuses else "no_check"] += 1
    if not seen_cases:
        raise ValueError("所选诊断快照没有匹配的记录")
    if args.case_id and not set(args.case_id) <= seen_cases:
        raise ValueError("指定病例不在所选诊断快照中")
    totals["cases"] = len(seen_cases)
    summary = {"mode": "offline-proposal-recheck", "counts": totals, "retrieval": retrieval, "reasons": reasons,
               "combinedReasons": combined_reasons, "semanticInputs": semantic_inputs}
    summary["historicalGlobalComparison"] = comparison_states
    summary["revalidatedGlobalSelections"] = revalidated_comparisons
    summary["supportedSemanticRelations"] = semantic_relations
    summary["proofStates"] = proof_states
    summary["executionStates"] = execution_states
    if args.replay_case_details:
        summary["cases"] = case_details
    print(json.dumps(summary, ensure_ascii=False))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--model-id", help="Name plus parameter count and GGUF SHA prefix")
    parser.add_argument("--replay-snapshot", type=Path, help="离线复核已有诊断快照，不调用模型")
    parser.add_argument("--replay-executable", type=Path, help="支持 --inspect 的 appraisal-rules-test 可执行文件")
    parser.add_argument("--replay-pipeline", help="仅回放指定 pipeline，避免混合不同实验")
    parser.add_argument("--replay-case-details", action="store_true", help="输出不含原文的逐例证明诊断")
    parser.add_argument("--base-url", default="http://127.0.0.1:5300")
    parser.add_argument("--data", type=Path, default=HERE / "cases.jsonl")
    parser.add_argument("--output", type=Path, default=HERE / "results.jsonl")
    parser.add_argument("--timeout", type=int, default=360, help="Per-case HTTP timeout in seconds")
    parser.add_argument("--limit", type=int, help="Optional first-N pilot; omit for the full 300 cases")
    parser.add_argument("--repeat", type=int, default=1, help="Independent runs per case")
    parser.add_argument("--pipeline", default="current", help="服务端实际启用的流程标识")
    parser.add_argument("--expected-model", help="要求 API 返回的模型标识与此值一致")
    parser.add_argument("--inference-config", type=json.loads,
                        help="本地推理配置 JSON 对象，用于记录权重标识、上下文、GPU 层数等设置")
    parser.add_argument("--partition", choices=("all", "development", "holdout"), default="all")
    parser.add_argument("--assessment-type", choices=("all", "injury", "disability"), default="all")
    parser.add_argument("--sample-per-label", type=int, help="Select this many cases per historical label by stable hash")
    parser.add_argument("--case-id", action="append", help="Restrict a diagnostic run to the named case; repeatable")
    parser.add_argument("--no-resume", action="store_true")
    parser.add_argument("--diagnostics", action="store_true",
                        help="将逐批提议、校验及事实证据写入本地结果文件，可能包含病例原文")
    args = parser.parse_args()
    if args.inference_config is not None and not isinstance(args.inference_config, dict):
        parser.error("--inference-config 必须是 JSON 对象")
    if args.timeout < 1 or args.repeat < 1 or args.limit is not None and args.limit < 1:
        parser.error("timeout and limit must be positive")

    with args.data.open(encoding="utf-8") as source:
        cases = normalize_cases([json.loads(line) for line in source if line.strip()])
    if not cases or len({case["caseId"] for case in cases}) != len(cases):
        parser.error("dataset must contain unique cases")
    if args.sample_per_label is not None and args.sample_per_label < 1:
        parser.error("sample-per-label must be positive")
    if args.replay_snapshot:
        if (not args.replay_executable or args.model_id or args.partition != "all" or args.sample_per_label
                or args.repeat != 1 or args.limit):
            parser.error("离线回放需要 --replay-executable；筛选请使用 --case-id 或 --assessment-type")
        replay_snapshot(cases, args)
        return
    if not args.model_id:
        parser.error("在线评测需要 --model-id")
    if args.replay_executable:
        parser.error("--replay-executable 需要 --replay-snapshot")
    if args.replay_pipeline or args.replay_case_details:
        parser.error("--replay-pipeline 和 --replay-case-details 需要 --replay-snapshot")
    data_hash = hashlib.sha256(args.data.read_bytes()).hexdigest()
    source = HERE.parents[1]
    standards = {
        kind: {clause["id"]: clause["grade"] for clause in json.loads(path.read_text(encoding="utf-8"))["clauses"]}
        for kind, path in (("injury", source / "src/appraisal/core/injury.json"),
                           ("disability", source / "data/disability.json"))
    }
    files = sorted(p for directory in (source / "src" / "appraisal", source / "data")
                   for p in directory.rglob("*") if p.is_file() and p.suffix in (".cpp", ".hpp", ".py", ".json", ".txt"))
    digest = hashlib.sha256()
    for path in files:
        digest.update(path.relative_to(source).as_posix().encode())
        digest.update(path.read_bytes())
    digest.update(Path(__file__).read_bytes())
    code_hash = digest.hexdigest()
    done = set() if args.no_resume else existing_keys(args.output, args.model_id, args.pipeline, code_hash,
                                                     data_hash, args.partition, args.repeat, args.inference_config)
    if args.assessment_type != "all":
        cases = [c for c in cases if c["assessmentType"] == args.assessment_type]
    if args.case_id:
        wanted = set(args.case_id)
        cases = [c for c in cases if c["caseId"] in wanted]
        if {c["caseId"] for c in cases} != wanted:
            parser.error("requested case IDs are missing from the selected dataset or assessment type")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if args.partition != "all":
        if any(not c.get("clusterId") for c in cases):
            parser.error("分组评测需要 clusterId")
        cases = [c for c in cases if (int(hashlib.sha256(str(c["clusterId"]).encode()).hexdigest(), 16) % 5 == 0)
                 == (args.partition == "holdout")]
    selected = sorted(cases, key=lambda c: hashlib.sha256(c["caseId"].encode()).digest())
    if args.sample_per_label:
        counts = defaultdict(int)
        sampled = []
        for case in selected:
            key = (case["assessmentType"], case["expected"]["status"], case["expected"]["grade"])
            if counts[key] < args.sample_per_label:
                sampled.append(case)
                counts[key] += 1
        selected = sampled
    if args.limit:
        selected = selected[:args.limit]
    pending = [(case, i) for case in selected for i in range(args.repeat) if (case["caseId"], i) not in done]
    print(f"model={args.model_id}; total={len(cases)}; completed={len(done)}; pending={len(pending)}", flush=True)

    with args.output.open("a", encoding="utf-8", newline="\n") as output:
        for index, (case, repeat_index) in enumerate(pending, 1):
            started = time.perf_counter()
            error_code = ""
            diagnostics = {}
            try:
                result, http_status, error_code, request_id = request_case(args.base_url, case, args.timeout)
                if result and args.expected_model and result.get("model") != args.expected_model:
                    raise RuntimeError("API model does not match --expected-model")
                elapsed = time.perf_counter() - started
                actual_status = predicted_status(result) if result else None
                actual_grade = result.get("grade") if result else None
                actual_clauses = sorted(
                    reference.get("id", "")
                    for reference in (result or {}).get("references", [])
                    if reference.get("relation") == "supports"
                )
                expected = case["expected"]
                allowed = set(case["referenceClauses"].get("allowed") or [])
                if case.get("referenceClause"):
                    allowed.add(case["referenceClause"])
                grade_only = case.get("gradingMode") == "grade_only"
                exact_match = strict_match(expected["status"], expected["grade"], actual_status, actual_grade, grade_only)
                diagnostics = (result or {}).get("retrievalDiagnostics") or {}
                proposals = proposal_metrics(diagnostics, standards[case["assessmentType"]], expected["grade"])
                accepted = proposals["accepted"] if proposals else diagnostics.get("modelAccepted")
                proposed_grades = sorted({standards[case["assessmentType"]][clause] for clause in proposals["gradeProposed"]
                                          if clause in standards[case["assessmentType"]]}) if proposals else None
                considered_grades = sorted({standards[case["assessmentType"]][clause] for clause in proposals["proposed"]
                                            if clause in standards[case["assessmentType"]]}) if proposals else None
                evidence_quotes = case.get("referenceEvidence")
                fact_text = "\n".join(f.get("evidence", "") for f in (result or {}).get("facts", []))
                evidence_recall = (sum(q in fact_text for q in evidence_quotes) / len(evidence_quotes)
                                   if isinstance(evidence_quotes, list) and evidence_quotes else None)
                input_ids = set(diagnostics.get("modelInputClauseIds") or [])
                input_hit = int(bool(allowed & input_ids)) if allowed and "modelInputClauseIds" in diagnostics else None
                def stage_hit(key):
                    return int(bool(allowed.intersection(diagnostics[key] or []))) if allowed and key in diagnostics else None
                annotations = case.get("referenceDimensions")
                predicted_facts = (result or {}).get("facts", [])
                dimension_scores = {}
                if isinstance(annotations, list) and annotations:
                    for dimension in ("anatomy", "injury", "magnitude", "function", "temporal",
                                      "causality", "assertion", "provenance"):
                        expected_items = [a for a in annotations if a.get("dimension") == dimension]
                        if not expected_items:
                            continue
                        def matches_annotation(fact, annotation):
                            quote = annotation.get("quote", "")
                            dims = fact.get("dimensions") or {}
                            return (dimension in dims and bool(quote) and quote in fact.get("evidence", "")
                                    and ("value" not in annotation or fact.get("value") == annotation["value"]))
                        dimension_scores[dimension] = sum(any(matches_annotation(f, a) for f in predicted_facts)
                                                          for a in expected_items) / len(expected_items)
                required_conditions = set(case.get("referenceConditionIds") or [])
                verified = [condition for ref in (result or {}).get("references", [])
                            if ref.get("relation") == "supports" for condition in ref.get("conditions", [])]
                validation = {}
                traces = [diagnostics.get("conditionValidation") or []]
                traces.extend((b.get("validation") or {}).get("conditionValidation") or []
                              for b in diagnostics.get("inputBatches") or [])
                for trace in traces:
                    for item in trace:
                        validation[item.get("conditionId")] = item.get("reason")
                met_ids = {c.get("conditionId") for c in verified if c.get("met") is True}
                objective = {i for i in met_ids if validation.get(i) in ("objective_satisfied", "measurement_verified")}
                semantic = {i for i in met_ids if validation.get(i) == "semantic_supported"}
                covered = objective | semantic | {c.get("conditionId") for c in verified
                                                   if c.get("met") is True and (c.get("model") or {}).get("quote")}
                precision_counts = None
                if case.get("referenceDimensionsComplete") is True and isinstance(annotations, list):
                    predicted = [(f, d) for f in predicted_facts for d in (f.get("dimensions") or {})]
                    hits = sum(any(a.get("dimension") == d and a.get("quote")
                                   and a["quote"] in f.get("evidence", "")
                                   and ("value" not in a or a["value"] == f.get("value"))
                                   for a in annotations) for f, d in predicted)
                    precision_counts = [hits, len(predicted)]
                row = {
                    "modelId": args.model_id,
                    "caseId": case["caseId"],
                    "clusterId": case.get("clusterId"),
                    "assessmentType": case["assessmentType"],
                    "caseKind": case["caseKind"],
                    "inputPolicy": case.get("inputPolicy", "original"),
                    "gradingMode": case.get("gradingMode", "status_and_grade"),
                    "samplingWeight": case.get("samplingWeight"),
                    "expectedStatus": expected["status"],
                    "expectedGrade": expected["grade"],
                    "actualStatus": actual_status,
                    "actualGrade": actual_grade,
                    "exactMatch": int(exact_match),
                    "scoringVersion": "strict-status-v3",
                    "errorSignals": error_signals(case, actual_status, actual_grade, diagnostics, evidence_recall),
                    "referenceConditionReasons": reference_condition_reasons(allowed, diagnostics),
                    "statusMatch": int(actual_status == expected["status"]) if expected.get("status") is not None else None,
                    "gradeMatch": int(actual_grade == expected["grade"]) if expected["grade"] else None,
                    "clauseHit": int(bool(allowed.intersection(actual_clauses))) if allowed else None,
                    "httpStatus": http_status,
                    "errorCode": error_code,
                    "requestId": request_id,
                    "actualModel": (result or {}).get("model"),
                    "routing": (result or {}).get("routing"),
                    "selectedClauses": actual_clauses,
                    "failureStage": (failure_stage(allowed, expected["grade"], actual_grade, actual_status,
                                                   diagnostics, proposals, expected["status"]) if result else None),
                    "candidateHit": (int(bool(allowed.intersection(result["retrievalDiagnostics"]["candidateClauseIds"])))
                                     if allowed and result and "retrievalDiagnostics" in result
                                     and "candidateClauseIds" in result["retrievalDiagnostics"] else None),
                    "retainedHit": (int(bool(allowed.intersection(result["retrievalDiagnostics"]["retainedClauseIds"])))
                                    if allowed and result and "retrievalDiagnostics" in result
                                    and "retainedClauseIds" in result["retrievalDiagnostics"] else None),
                    "executionMetrics": (result or {}).get("executionMetrics"),
                    "inferenceConfig": args.inference_config,
                    "modelClauseId": (proposals["proposed"][0] if len(proposals["proposed"]) == 1 else None)
                                     if proposals else diagnostics.get("modelClauseId"),
                    "modelGrade": (proposed_grades[0] if len(proposed_grades) == 1 else None)
                                  if proposals else diagnostics.get("modelGrade"),
                    "modelProposedGrades": proposed_grades,
                    "modelConsideredGrades": considered_grades,
                    "modelAccepted": accepted,
                    "batchProposedClauseIds": proposals["proposed"] if proposals else None,
                    "validatedProposalClauseIds": proposals["validated"] if proposals else None,
                    "unvalidatedProposalClauseIds": proposals["unvalidatedProposals"] if proposals else None,
                    "clauseStageIds": {stage: sorted(set(diagnostics[key] or [])) for stage, key in (
                        ("retrieved", "candidateClauseIds"), ("retained", "retainedClauseIds"),
                        ("batchInput", "batchModelInputClauseIds"), ("globalInput", "globalModelInputClauseIds"),
                        ("programConfirmed", "programConfirmedClauseIds"), ("final", "finalClauseIds"))
                        if key in diagnostics},
                    "correctModelRejected": (int(proposals["correctGradeRejected"])
                                             if proposals and proposals["correctGradeRejected"] is not None else None),
                    "factEvidenceRecall": evidence_recall,
                    "dimensionRecall": dimension_scores or None,
                    "dimensionPrecisionCounts": precision_counts,
                    "modelInputHit": input_hit,
                    "batchModelInputHit": stage_hit("batchModelInputClauseIds"),
                    "globalModelInputHit": stage_hit("globalModelInputClauseIds"),
                    "programConfirmedHit": stage_hit("programConfirmedClauseIds"),
                    "finalClauseHit": stage_hit("finalClauseIds"),
                    "modelGradeWhenInput": (int(proposals["correctGradeProposed"])
                                             if input_hit == 1 and proposals and
                                             proposals["correctGradeProposed"] is not None else None),
                    "conditionEvidenceCoverage": (len(required_conditions & covered) / len(required_conditions)
                                                  if required_conditions else None),
                    "objectiveConditionCoverage": (len(required_conditions & objective) / len(required_conditions)
                                                   if required_conditions else None),
                    "semanticConditionCoverage": (len(required_conditions & semantic) / len(required_conditions)
                                                  if required_conditions else None),
                    "modelInvoked": (any((result or {}).get("executionMetrics", {}).get("calls", []))
                                     if (result or {}).get("executionMetrics") else
                                     bool(diagnostics.get("inputBatches") or diagnostics.get("globalModelInputClauseIds"))
                                     if "inputBatches" in diagnostics else None),
                    "elapsedSeconds": round(elapsed, 3),
                }
            except (OSError, TimeoutError, http.client.HTTPException, ValueError, KeyError, TypeError) as error:
                elapsed = time.perf_counter() - started
                row = {
                    "modelId": args.model_id,
                    "caseId": case["caseId"],
                    "clusterId": case.get("clusterId"),
                    "assessmentType": case["assessmentType"],
                    "caseKind": case["caseKind"],
                    "inputPolicy": case.get("inputPolicy", "original"),
                    "gradingMode": case.get("gradingMode", "status_and_grade"),
                    "samplingWeight": case.get("samplingWeight"),
                    "expectedStatus": case["expected"]["status"],
                    "expectedGrade": case["expected"]["grade"],
                    "actualStatus": None,
                    "actualGrade": None,
                    "inferenceConfig": args.inference_config,
                    "exactMatch": 0,
                    "statusMatch": 0,
                    "gradeMatch": 0,
                    "clauseHit": 0,
                    "httpStatus": None,
                    "errorCode": type(error).__name__,
                    "requestId": "",
                    "elapsedSeconds": round(elapsed, 3),
                }
            if args.diagnostics and diagnostics:
                row["retrievalDiagnostics"] = diagnostics
                row["evidenceSnapshot"] = {
                    "facts": (result or {}).get("facts", []),
                    "conflicts": (result or {}).get("conflicts", []),
                    "references": (result or {}).get("references", []),
                    "factAudit": (result or {}).get("factAudit", []),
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
