"""Exercise global pending-clause validation with a local synthetic model."""
import base64
import json
import os
import socket
import subprocess
import sys
import threading
import time
import unittest
import urllib.request
import urllib.error
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


def leaves(node):
    return [leaf for child in node["children"] for leaf in leaves(child)] if "children" in node else [node]


class GlobalAssessmentTest(unittest.TestCase):
    def run_case(self, nonunion, padding=False, ribs=False, global_conflict=False, unresolved_recheck=False,
                 budget_probe=False, extraction_gap=False, nonselected_proof=False, count_comparison_tokens=False,
                 cross_checks=False, passage_split=False, duplicate_proof=False, retry_contract=False,
                 joint_comparison=False, direct_batch=False, silent_global=False, single_scope=False, global_split=False, compact_proof=False,
                 unanswered_higher=False, independent_injury=False, independent_extra=False, image_only=False, allow_unverified=False,
                 negative_split=False, negative_final_rejected=False):
        steps = []
        comparison_tokenizations = []
        retry_instructions = []
        quote = "右股骨骨折不愈合" if nonunion else "右股骨粉碎性骨折"

        class Handler(BaseHTTPRequestHandler):
            def log_message(self, *args):
                pass

            def reply(self, value):
                data = json.dumps(value, ensure_ascii=False).encode()
                self.send_response(200)
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

            def do_GET(self):
                self.reply({"data": [{"id": "synthetic"}]})

            def do_POST(self):
                request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                if self.path == "/tokenize":
                    content = request["content"]
                    if count_comparison_tokens == "all" or (count_comparison_tokens and '"choices"' in content and '"clauses"' in content):
                        comparison_tokenizations.append(content)
                    # Simulate a full global packet exceeding the model budget.
                    global_full = (padding and '"proofAlternatives"' in content and '"clauses"' in content and
                                   (padding == "overflow" or '"sourcePassagesScoped"' not in content))
                    if negative_split and content.startswith("{"):
                        packet = json.loads(content)
                        if packet.get("decisionScope") == "case":
                            global_full = not packet.get("sourcePassagesScoped")
                        else:
                            global_full = sum(bool(c.get("sourceExclusionCandidate")) for c in packet.get("clauses", [])) > 1
                    count = len(content) // (8 if padding else 2)
                    if negative_split and '"exclusionCandidates"' in content:
                        count = 1000
                    if direct_batch:
                        count = min(count, 1000)
                    if passage_split and content.startswith("{"):
                        packet = json.loads(content)
                        if "choices" not in packet and len(packet.get("sourcePassages", [])) > 250:
                            count = 12000
                    if single_scope and content.startswith("{"):
                        packet = json.loads(content)
                        clauses = packet.get("clauses", [])
                        if (any(c["clauseId"] == "5.9.2.l" for c in clauses) and
                                len(packet.get("sourcePassages", [])) > 1):
                            count = 12000
                    if global_split and content.startswith("{"):
                        packet = json.loads(content)
                        if (packet.get("sourcePassagesScoped") and packet.get("facts") == [] and
                                len(packet.get("sourcePassages", [])) > 100):
                            count = 12000
                            if ("reviewRequests" in packet and
                                    [c["clauseId"] for c in packet.get("clauses", [])] == ["5.9.2.l"]):
                                steps.append("global_split_budget")
                    if compact_proof == "overflow" and content.startswith("{"):
                        packet = json.loads(content)
                        for clause in packet.get("clauses", []):
                            logic = clause.get("logic", {})
                            if (clause["clauseId"] == "5.9.3.e" and logic.get("op") == "any" and
                                    len(logic.get("children", [])) > 1 and
                                    any(c.get("state") == "satisfied" for c in logic["children"])):
                                count = 12000
                                steps.append("compact_budget")
                    if cross_checks == "review" and '"choices"' in content and '"clauses"' in content:
                        count = 12000
                    if budget_probe and content.lstrip().startswith("[") and '"clauseId"' in content:
                        count = 9000
                    self.reply({"tokens": [0] * (12000 if global_full else count)})
                    return
                properties = request["response_format"]["json_schema"]["schema"]["properties"]
                if image_only and "pages" in properties:
                    steps.append("transcribed")
                    self.reply({"choices": [{"finish_reason": "stop", "message": {"content": json.dumps({
                        "pages": [{"imageIndex": 1, "text": "右膝关节未见骨折。", "issues": []}]}, ensure_ascii=False)}}]})
                    return
                context = json.loads(request["messages"][1]["content"])
                if (global_split and context.get("sourcePassagesScoped") and context.get("facts") == [] and
                        "reviewRequests" in context and
                        [c["clauseId"] for c in context.get("clauses", [])] == ["5.9.2.l"] and
                        "choices" not in context):
                    steps.append("global_piece")
                if padding == "overflow" and context.get("sourcePassagesScoped") and "choices" not in context:
                    steps.append("targeted_overflow")
                if direct_batch and "checks" in properties and "clauses" in context:
                    condition_ids = {leaf["conditionId"] for clause in context["clauses"]
                                     for leaf in leaves(clause["logic"]) if "conditionId" in leaf}
                    if properties["checks"]["maxItems"] < min(256, 2 * len(condition_ids)):
                        raise AssertionError("同一条件须允许独立损伤或冲突证据分别返回")
                if retry_contract and "facts" not in properties:
                    instruction = request["messages"][0]["content"]
                    if not retry_instructions:
                        retry_instructions.append(instruction)
                        self.reply({"choices": [{"finish_reason": "stop", "message": {"content": "{}"}}]})
                        return
                    if instruction.startswith(retry_instructions[0]) and "siteMapping" in instruction:
                        steps.append("retry_preserved")
                if "facts" in properties:
                    if direct_batch:
                        if "鉴定结论" in context.get("description", "") or "轻伤二级" in context.get("description", ""):
                            raise AssertionError("历史鉴定结论不得进入事实提取")
                        steps.append("clean_input")
                    if extraction_gap:
                        self.reply({"choices": [{"finish_reason": "length", "message": {"content": ""}}]})
                        return
                    output = {"facts": [], "missingMaterials": [], "requiresReview": False, "conflicts": []}
                    if independent_extra is True:
                        for index, finding_quote in enumerate(("右股骨骨折不愈合", "左股骨粉碎性骨折"), 1):
                            if finding_quote in context.get("description", ""):
                                output["facts"].append({"id": f"F{index}", "eventId": "E1", "injuryId": f"I{index}",
                                    "field": "clinical_finding", "value": finding_quote, "certainty": "reported",
                                    "source": "description", "evidence": finding_quote})
                else:
                    if extraction_gap:
                        ids = set(context.get("unprocessedPassageIds", []))
                        if ids and ids <= {p["passageId"] for p in context["sourcePassages"]}:
                            steps.append("raw_gap_visible")
                    clauses = {c["clauseId"]: c for c in context.get("clauses", [])}
                    if compact_proof and "5.9.3.e" in clauses:
                        logic = clauses["5.9.3.e"]["logic"]
                        if (logic.get("op") == "any" and len(logic.get("children", [])) > 1 and
                                any(child.get("state") == "satisfied" for child in logic["children"])):
                            steps.append("full_proof")
                        if (logic.get("op") == "any" and len(logic.get("children", [])) == 1 and
                                logic["children"][0].get("state") == "satisfied"):
                            steps.append("pruned_proof")
                    passages = {p["passageId"]: p["text"] for p in context.get("sourcePassages", [])}
                    if passage_split and context.get("sourcePassagesScoped") and "choices" not in context:
                        steps.append("source_scoped")
                    if single_scope and context.get("sourcePassagesScoped") and "5.9.2.l" in clauses:
                        steps.append("single_scope")
                    for evidence in context.get("evidence", []):
                        for passage_id in evidence.get("passageIds", []):
                            if evidence["quote"] not in passages.get(passage_id, ""):
                                raise AssertionError("全局证据必须能回查同一来源的原文语境")
                    for choice in context.get("choices", []):
                        for proof in choice["proofAlternatives"]:
                            for condition in proof:
                                if condition.get("state") != "satisfied":
                                    raise AssertionError("全局比较应复用已核验条件状态")
                                for measurement in condition.get("measurements", []):
                                    if (not isinstance(measurement["value"], (int, float)) or
                                            condition.get("requirement", {}).get("unit") and not measurement["unit"]):
                                        raise AssertionError("已核验测量须保留数值及单位")
                                    if ribs and measurement.get("verifiedMinimum"):
                                        minimum = measurement["verifiedMinimum"]
                                        if (minimum["field"] != "fracture_site_count" or minimum["unit"] != "处" or
                                                condition.get("requirement", {}).get("field") != "fracture_site_count"):
                                            raise AssertionError("肋骨数量下界须对应已核验的骨折处数条件")
                                        steps.append("rib_minimum")
                    output = {"status": "insufficient", "clauseId": None, "checks": [],
                              "reason": "待核", "additionalSelections": []}
                    if negative_split and (context.get("decisionScope") == "case" or
                                           any(c.get("sourceExclusionCandidate") for c in context.get("clauses", []))):
                        steps.append("negative_case_decision" if context.get("decisionScope") == "case" else "negative_packet")
                        checks = []
                        for candidate in context["clauses"]:
                            for leaf in leaves(candidate["logic"]):
                                text = leaf.get("text", candidate["text"].rstrip("。"))
                                negative = "未见" + text
                                passage = next((p for p in context["sourcePassages"] if negative in p["text"]), None)
                                if passage and "conditionId" in leaf:
                                    checks.append({"conditionId": leaf["conditionId"], "quote": negative,
                                        "passageId": passage["passageId"], "factIds": [],
                                        "relation": "contradiction", "rationale": "原文明确阴性"})
                        output.update(status="insufficient" if not checks or (context.get("decisionScope") == "case" and negative_final_rejected) else "not_minor",
                                      clauseId=None, checks=checks)
                    elif negative_split:
                        output.update(status="insufficient", clauseId=None, checks=[])
                    elif nonunion in ("empty_review", "silent_review"):
                        if "5.9.2.c" in clauses:
                            requests = [r for r in context.get("reviewRequests", []) if r["clauseId"] == "5.9.2.c"]
                            if requests:
                                if nonunion == "empty_review" and not any(v.get("reason") == "model_condition_unanswered" for v in requests[0]["validation"]):
                                    raise AssertionError("未回答的必要条件须明确进入复核任务")
                                steps.append("empty_review")
                                finding = "右正中神经肘上段损伤遗留右手肌瘫(肌力2级)"
                                passage = next(p for p in context["sourcePassages"] if finding in p["text"])
                                output.update(status="grade", clauseId="5.9.2.c", checks=[
                                    {"conditionId": n["conditionId"], "quote": finding, "passageId": passage["passageId"],
                                     "factIds": [], "relation": "synonym", "rationale": "核对完整损伤"}
                                    for n in leaves(clauses["5.9.2.c"]["logic"]) if "conditionId" in n])
                            elif nonunion == "empty_review":
                                output.update(status="review", clauseId="5.9.2.c")
                            else:
                                node = next(n for n in leaves(clauses["5.9.2.c"]["logic"])
                                            if "conditionId" in n and "正中神经" in n.get("text", ""))
                                finding = "右正中神经肘上段损伤遗留右手肌瘫(肌力2级)"
                                passage = next(p for p in context["sourcePassages"] if finding in p["text"])
                                output.update(status="insufficient", clauseId=None, checks=[{
                                    "conditionId": node["conditionId"], "quote": finding, "passageId": passage["passageId"],
                                    "factIds": [], "relation": "synonym", "rationale": "先核对神经损伤"}])
                    elif nonunion == "global_only_proof":
                        if "5.9.2.c" in clauses:
                            nodes = [n for n in leaves(clauses["5.9.2.c"]["logic"]) if "conditionId" in n]
                            finding = "右正中神经肘上段损伤遗留右手肌瘫(肌力2级)"
                            passage = next(p for p in context["sourcePassages"] if finding in p["text"])
                            if "choices" in context:
                                steps.append("global_only_proof")
                                output.update(status="grade", clauseId="5.9.2.c", checks=[
                                    {"conditionId": n["conditionId"], "quote": finding, "passageId": passage["passageId"],
                                     "factIds": [], "relation": "synonym", "rationale": "核对完整损伤"}
                                    for n in nodes])
                            else:
                                node = next(n for n in nodes if "正中神经" in n.get("text", ""))
                                output.update(status="review", clauseId="5.9.2.c", checks=[
                                    {"conditionId": node["conditionId"], "quote": finding, "passageId": passage["passageId"],
                                     "factIds": [], "relation": "synonym", "rationale": "先核对神经损伤"}])
                    elif unanswered_higher:
                        if any(r["clauseId"] == "5.9.2.c" for r in context.get("reviewRequests", [])):
                            steps.append("unanswered_review")
                            output.update(status="review", clauseId=None)
                            if unanswered_higher == "excluded":
                                leaf = next(l for l in leaves(clauses["5.9.2.c"]["logic"])
                                            if "conditionId" in l and "肌瘫" in l.get("text", ""))
                                passage = next(p for p in context["sourcePassages"] if "左手未见肌瘫" in p["text"])
                                output["checks"] = [{"conditionId": leaf["conditionId"], "status": "contradicted",
                                    "quote": "左手未见肌瘫", "passageId": passage["passageId"], "factIds": [],
                                    "relation": "contradiction", "rationale": "原文明确排除肌瘫"}]
                        elif "choices" in context:
                            output = {"clauseId": "5.9.3.e", "reason": "核对骨折条例"}
                            if "status" in properties:
                                output.update(status="grade", checks=[], additionalSelections=[])
                        elif "5.9.3.e" in clauses:
                            output.update(status="grade", clauseId="5.9.3.e")
                            leaf = next((l for l in leaves(clauses["5.9.3.e"]["logic"])
                                         if "conditionId" in l and "粉碎性" in l.get("text", "")), None)
                            passage = next((p for p in context.get("sourcePassages", []) if "右股骨粉碎性骨折" in p["text"]), None)
                            if leaf and passage:
                                output["checks"] = [{"conditionId": leaf["conditionId"], "quote": "右股骨粉碎性骨折",
                                    "passageId": passage["passageId"], "factIds": [], "relation": "direct", "rationale": "明确粉碎性骨折"}]
                    elif direct_batch and "choices" in context:
                        steps.append("global")
                        output = {"clauseId": None if silent_global else "5.2.5.d", "reason": "核对已成立条例"}
                        if "status" in properties:
                            output.update(status="grade", checks=[], additionalSelections=[])
                    elif direct_batch and "5.2.5.d" in clauses:
                        steps.append("direct_batch")
                        output.update(status="insufficient" if silent_global else "grade",
                                      clauseId=None if silent_global else "5.2.5.d", checks=[])
                    elif joint_comparison and "choices" in context:
                        choice = next(c for c in context["choices"] if c["clauseId"] == "5.7.6.4")
                        evidence_by_id = {e["id"]: e for e in context["evidence"]}
                        if len(choice["proofAlternatives"]) != 1:
                            raise AssertionError("共享关节见证的组合应合并传递")
                        for proof in choice["proofAlternatives"]:
                            measurements = proof[0]["measurements"]
                            ids = {m["evidenceId"] for m in measurements}
                            joints = {evidence_by_id[i].get("anatomy") for i in ids}
                            if (len(ids) != 3 or len(joints) != 3 or None in joints or
                                    proof[0]["requirement"].get("distinctMinimum") != 2):
                                raise AssertionError("相同数值的不同关节必须保留独立证据")
                        steps.append("joint_comparison")
                        output = {"clauseId": "5.7.6.4", "reason": "核对两个独立关节"}
                        if "status" in properties:
                            output.update(status="grade", checks=[], additionalSelections=[])
                    elif duplicate_proof and "5.9.2.l" in clauses and "choices" not in context:
                        leaf = next(l for l in leaves(clauses["5.9.2.l"]["logic"])
                                    if "conditionId" in l and "不愈合" in l.get("text", ""))
                        order = ("右股骨骨折不愈合", "左股骨骨折不愈合") if steps.count("separate_witness") % 2 == 0 else ("左股骨骨折不愈合", "右股骨骨折不愈合")
                        witness = next(((q, pid) for q in order
                                        for pid, text in passages.items() if q in text), None)
                        if witness:
                            q, pid = witness
                            steps.append("separate_witness")
                            output.update(status="grade", clauseId="5.9.2.l", checks=[{
                                "conditionId": leaf["conditionId"], "quote": q, "passageId": pid,
                                "factIds": [], "relation": "subtype", "rationale": "骨折不愈合"}])
                    elif duplicate_proof and "5.9.3.e" in clauses and not any("右股骨粉碎性骨折" in p for p in passages.values()):
                        pass
                    elif passage_split and "5.9.2.l" in clauses and not any(quote in p for p in passages.values()):
                        pass
                    elif nonunion == "site_mapping" and "5.9.2.l" in clauses:
                        quote_text = "右大腿骨骨折不愈合"
                        if any(r["clauseId"] == "5.9.2.l" for r in context.get("reviewRequests", [])):
                            steps.append("site_mapping_review")
                        passage = next(p for p in context["sourcePassages"] if quote_text in p["text"])
                        output.update(status="grade", clauseId="5.9.2.l", checks=[{
                            "conditionId": "5.9.2.l:0", "quote": quote_text, "passageId": passage["passageId"],
                            "factIds": [], "relation": "subtype", "rationale": "部位对应",
                            "siteMapping": {"source": "大腿骨", "standard": "四肢长骨"}}])
                    elif nonunion == "site_mapping":
                        if "choices" in context:
                            output = {"clauseId": "5.9.2.l", "reason": "比较已核验条件"}
                    elif nonunion == "rebound_proof" and "5.1.2.c" in clauses:
                        passage = next(p for p in context["sourcePassages"] if "额骨粉碎性骨折" in p["text"])
                        output.update(status="grade", clauseId="5.1.2.c", checks=[{
                            "conditionId": "5.1.2.c:0", "quote": "额骨粉碎性骨折", "passageId": passage["passageId"],
                            "factIds": [], "relation": "direct", "rationale": "定位骨折类型"}])
                    elif nonunion == "binding_review" and "5.9.2.c" in clauses:
                        candidate = clauses["5.9.2.c"]
                        if "reviewRequests" in context:
                            steps.append("binding_exposed" if candidate.get("bindingPending") else "binding_missing")
                            output.update(status="review", clauseId="5.9.2.c")
                        else:
                            nodes = [n for n in leaves(candidate["logic"]) if "conditionId" in n]
                            checks = []
                            for node, finding_quote in zip(nodes, ("左正中神经肘上段损伤", "右手遗留肌瘫(肌力2级)")):
                                passage = next(p for p in context["sourcePassages"] if finding_quote in p["text"])
                                checks.append({"conditionId": node["conditionId"], "quote": finding_quote,
                                    "passageId": passage["passageId"], "factIds": [], "relation": "synonym", "rationale": "核对损伤"})
                            output.update(status="review", clauseId="5.9.2.c", checks=checks)
                    elif nonunion in ("partial_proof", "repeated_proof"):
                        clause = clauses.get("5.9.2.c")
                        if clause:
                            nodes = [n for n in leaves(clause["logic"]) if "conditionId" in n]
                            requests = context.get("reviewRequests", [])
                            reviewing = any(r["clauseId"] == "5.9.2.c" for r in requests)
                            partial_quote = "右正中神经肘上段损伤遗留右手肌瘫(肌力2级)"
                            passage = next(p for p in context["sourcePassages"] if partial_quote in p["text"])
                            node = next(n for n in nodes if ("正中神经" if not reviewing else "肌瘫") in n.get("text", ""))
                            if reviewing:
                                request = next(r for r in requests if r["clauseId"] == "5.9.2.c")
                                if not any(p.get("status") == "satisfied" for p in request.get("verifiedProofs", [])):
                                    if not allow_unverified:
                                        raise AssertionError("复核请求须携带已核验条件")
                                    steps.append("unverified_semantic_review")
                                steps.append("partial_review")
                            else:
                                steps.append("partial_initial")
                            output.update(status="grade" if reviewing else "review", clauseId="5.9.2.c", checks=[{
                                "conditionId": node["conditionId"], "quote": partial_quote, "passageId": passage["passageId"],
                                "factIds": [], "relation": "synonym", "rationale": "核对临床损伤及肌力记录"}])
                            if reviewing and nonunion == "repeated_proof" and request.get("verifiedProofs"):
                                saved_id = next(p["conditionId"] for p in request["verifiedProofs"] if p["status"] == "satisfied")
                                output["checks"].append({"conditionId": saved_id, "quote": "右手肌瘫",
                                    "passageId": passage["passageId"], "factIds": [], "relation": "direct",
                                    "rationale": "重复判断已核验条件"})
                    elif nonunion in ("partial_negative", "partial_negative_not_minor") and "5.9.2.l" in clauses:
                        requests = [r for r in context.get("reviewRequests", []) if r["clauseId"] == "5.9.2.l"]
                        if requests:
                            if not any(p.get("status") == "contradicted" for p in requests[0].get("verifiedProofs", [])):
                                raise AssertionError("已核验的部分反证应保留到复核")
                            steps.append("partial_negative_reused")
                            output.update(status="review", clauseId="5.9.2.l")
                        else:
                            leaf = next(l for l in leaves(clauses["5.9.2.l"]["logic"])
                                        if "conditionId" in l and "不愈合" in l.get("text", ""))
                            finding = "未见右股骨骨折不愈合"
                            passage = next(p for p in context["sourcePassages"] if finding in p["text"])
                            output.update(status="not_minor" if nonunion == "partial_negative_not_minor" else "review",
                                          clauseId=None if nonunion == "partial_negative_not_minor" else "5.9.2.l", checks=[{
                                "conditionId": leaf["conditionId"], "status": "contradicted", "quote": finding,
                                "passageId": passage["passageId"], "factIds": [], "relation": "contradiction",
                                "rationale": "原文明确排除该条件"}])
                    elif nonunion == "negative_review":
                        if context.get("decisionScope") == "case":
                            steps.append("global_negative")
                        elif "5.9.2.l" in clauses:
                            checks = []
                            for leaf in leaves(clauses["5.9.2.l"]["logic"]):
                                text = leaf.get("text", "")
                                term = "不愈合" if "不愈合" in text else "假关节" if "假关节" in text else "慢性骨髓炎"
                                negative = "未见右股骨骨折" + term
                                passage = next(p for p in context["sourcePassages"] if negative in p["text"])
                                checks.append({"conditionId": leaf["conditionId"], "quote": negative,
                                               "passageId": passage["passageId"], "factIds": [],
                                               "relation": "contradiction", "rationale": "明确排除该条件"})
                            output.update(status="review", checks=checks)
                    elif nonunion == "grounded_opaque" and "choices" in context:
                        output.update(status="grade", clauseId="5.9.3.e")
                    elif "choices" in context and "clauses" not in context:
                        steps.append("global")
                        if padding == "overflow":
                            output = {"clauseId": "5.9.2.l", "reason": "比较已核验条例"}
                        elif (global_conflict or nonunion == "bare_with_evidence" or cross_checks) and context.get("selectionConflict"):
                            steps.append("reconsidered")
                            output = {"clauseId": None if unresolved_recheck else "5.9.2.l", "reason": "核实不愈合条件"}
                        elif global_conflict:
                            if unresolved_recheck:
                                output = {"clauseId": None, "reason": "适用关系不明"}
                            elif independent_extra:
                                output = {"clauseId": "5.9.2.l", "reason": "比较独立损伤"}
                            else:
                                lower = next(c for c in context["choices"] if c["grade"] == "轻微伤")
                                output = {"clauseId": lower["clauseId"], "reason": "模拟冲突选择"}
                        else:
                            output = {"clauseId": "5.9.2.l" if nonunion == "bare_with_evidence" or nonselected_proof or cross_checks or duplicate_proof or single_scope or independent_extra else "5.9.3.e", "reason": "比较已核验条例"}
                    elif "choices" in context and "clauses" in context:
                        steps.append("global")
                        if context.get("sourcePassagesScoped"):
                            steps.append("scoped")
                        if nonunion == "review_exclusion":
                            leaf = next(l for l in leaves(clauses["5.9.2.l"]["logic"])
                                        if "conditionId" in l and "不愈合" in l.get("text", ""))
                            passage = next(p for p in context["sourcePassages"] if "未见右股骨骨折不愈合" in p["text"])
                            output.update(status="review", clauseId=None, checks=[{
                                "conditionId": leaf["conditionId"], "quote": "未见右股骨骨折不愈合",
                                "passageId": passage["passageId"], "factIds": [], "relation": "contradiction",
                                "rationale": "原文存在相反记录，需复核"}])
                        elif nonunion == "excluded":
                            checks = []
                            for leaf in leaves(clauses["5.9.2.l"]["logic"]):
                                text = leaf.get("text", "")
                                term = "不愈合" if "不愈合" in text else "假关节" if "假关节" in text else "慢性骨髓炎"
                                negative = "未见右股骨骨折" + term
                                passage = next(p for p in context["sourcePassages"] if negative in p["text"])
                                checks.append({"conditionId": leaf["conditionId"], "quote": negative,
                                               "passageId": passage["passageId"], "factIds": [],
                                               "relation": "contradiction", "rationale": "明确排除该条件"})
                            output.update(status="grade", clauseId="5.9.3.e", checks=checks)
                        else:
                            leaf = next(l for l in leaves(clauses["5.9.2.l"]["logic"])
                                        if "conditionId" in l and "不愈合" in l.get("text", ""))
                            passage = next(p for p in context["sourcePassages"] if quote in p["text"])
                            if nonselected_proof:
                                steps.append("nonselected_proof")
                            output.update(status="grade", clauseId="5.9.3.e" if nonselected_proof else "5.9.2.l", checks=[{
                                "conditionId": leaf["conditionId"], "quote": quote, "passageId": passage["passageId"],
                                "factIds": [], "relation": "subtype", "rationale": "核对不愈合"
                            }])
                    elif nonunion in ("ungrounded_opaque", "grounded_opaque", "misgrounded_opaque"):
                        if nonunion in ("grounded_opaque", "misgrounded_opaque") and clauses.get("5.7.2.i", {}).get("reviewOnly"):
                            opaque_quote = "肾损伤致肾性高血压" if nonunion == "grounded_opaque" else "右股骨粉碎性骨折"
                            passage = next(p for p in context["sourcePassages"] if opaque_quote in p["text"])
                            steps.append(nonunion)
                            output.update(status="review", clauseId="5.7.2.i", checks=[{
                                "conditionId": "5.7.2.i:0", "quote": opaque_quote,
                                "passageId": passage["passageId"], "factIds": [], "relation": "direct",
                                "rationale": "原文记载肾损伤致肾性高血压"}])
                        elif "5.9.3.e" in clauses:
                            leaf = next(l for l in leaves(clauses["5.9.3.e"]["logic"])
                                        if "conditionId" in l and "粉碎性" in l.get("text", ""))
                            passage = next(p for p in context["sourcePassages"] if "右股骨粉碎性骨折" in p["text"])
                            output.update(status="grade", clauseId="5.9.3.e", checks=[{
                                "conditionId": leaf["conditionId"], "quote": "右股骨粉碎性骨折",
                                "passageId": passage["passageId"], "factIds": [], "relation": "direct",
                                "rationale": "明确粉碎性骨折"}])
                        else:
                            opaque = next((c for c in clauses.values() if c.get("reviewOnly")), None)
                            if opaque:
                                steps.append("opaque")
                                if opaque["grade"] not in ("重伤一级", "重伤二级"):
                                    raise AssertionError("测试候选须高于已验证等级")
                                output.update(status="review", clauseId=opaque["clauseId"])
                    elif (nonunion == "bare_with_evidence" or padding == "overflow") and "reviewRequests" in context and "5.9.2.l" in clauses:
                        steps.append("evidence_review")
                        leaf = next(l for l in leaves(clauses["5.9.2.l"]["logic"])
                                    if "conditionId" in l and "不愈合" in l.get("text", ""))
                        passage = next((p for p in context["sourcePassages"] if "右股骨骨折不愈合" in p["text"]), None)
                        if passage:
                            output.update(status="grade", clauseId="5.9.2.l", checks=[{
                                "conditionId": leaf["conditionId"], "quote": "右股骨骨折不愈合",
                                "passageId": passage["passageId"], "factIds": [], "relation": "subtype", "rationale": "明确不愈合"}])
                        else:
                            output.update(status="review", clauseId=None, checks=[])
                        if padding == "overflow" and not context.get("sourcePassagesScoped"):
                            output.update(status="review", checks=[])
                    elif cross_checks == "review" and "reviewRequests" in context and "5.9.2.l" in clauses:
                        leaf = next(l for l in leaves(clauses["5.9.2.l"]["logic"])
                                    if "conditionId" in l and "不愈合" in l.get("text", ""))
                        passage = next(p for p in context["sourcePassages"] if quote in p["text"])
                        steps.append("cross_checks")
                        output.update(status="review", clauseId=None, checks=[{
                            "conditionId": leaf["conditionId"], "quote": quote, "passageId": passage["passageId"],
                            "factIds": [], "relation": "subtype", "rationale": "明确不愈合"}])
                    elif single_scope and "5.9.2.l" in clauses and any(quote in p for p in passages.values()):
                        leaf = next(l for l in leaves(clauses["5.9.2.l"]["logic"])
                                    if "conditionId" in l and "不愈合" in l.get("text", ""))
                        passage = next(p for p in context["sourcePassages"] if quote in p["text"])
                        steps.append("high")
                        output.update(status="grade", clauseId="5.9.2.l", checks=[{
                            "conditionId": leaf["conditionId"], "quote": quote, "passageId": passage["passageId"],
                            "factIds": [], "relation": "subtype", "rationale": "明确不愈合"}])
                    elif "5.9.2.l" in clauses and "high" not in steps and not single_scope:
                        steps.append("high")
                        output.update(status="grade", clauseId="5.9.2.l")
                        if nonunion == "bare_with_evidence":
                            output.update(status="review")
                        if (nonunion == "excluded" or global_conflict or independent_extra) and "5.9.3.e" in clauses:
                            leaf = next(l for l in leaves(clauses["5.9.3.e"]["logic"])
                                        if "conditionId" in l and "粉碎性" in l.get("text", ""))
                            extra_quote = "左股骨粉碎性骨折" if independent_extra else "右股骨粉碎性骨折"
                            passage = next(p for p in context["sourcePassages"] if extra_quote in p["text"])
                            output["additionalSelections"] = [{"clauseId": "5.9.3.e", "separationBasis": "独立损伤" if independent_extra else "同一损伤",
                                "checks": [{"conditionId": leaf["conditionId"], "quote": extra_quote,
                                            "passageId": passage["passageId"], "factIds": [], "relation": "direct",
                                            "rationale": "明确粉碎性骨折"}]}]
                        if nonunion is True or nonunion == "review_exclusion":
                            leaf = next(l for l in leaves(clauses["5.9.2.l"]["logic"])
                                        if "conditionId" in l and "不愈合" in l.get("text", ""))
                            passage = next(p for p in context["sourcePassages"] if quote in p["text"])
                            output.update(status="grade" if global_conflict or independent_extra else "review", checks=[{
                                "conditionId": leaf["conditionId"], "quote": quote,
                                "passageId": passage["passageId"], "factIds": [],
                                "relation": "subtype", "rationale": "明确不愈合，整体待核"
                            }])
                            if cross_checks is True:
                                steps.append("cross_checks")
                                output.update(status="review", clauseId=None)
                    elif "5.9.3.e" in clauses:
                        steps.append("low")
                        leaf = next(l for l in leaves(clauses["5.9.3.e"]["logic"])
                                    if "conditionId" in l and "粉碎性" in l.get("text", ""))
                        passage = next(p for p in context["sourcePassages"] if "右股骨粉碎性骨折" in p["text"])
                        output.update(status="grade", clauseId="5.9.3.e", checks=[{
                            "conditionId": leaf["conditionId"], "quote": "右股骨粉碎性骨折",
                            "passageId": passage["passageId"], "factIds": [],
                            "relation": "direct", "rationale": "明确粉碎性骨折"
                        }])
                if "choices" in context and "clauses" in context:
                    output.pop("additionalSelections", None)
                    if "additionalSelections" in properties:
                        raise AssertionError("全局比较不需要重复输出独立结论")
                if (global_split and "choices" not in context and output.get("clauseId") == "5.9.2.l" and
                        not (context.get("sourcePassagesScoped") and context.get("facts") == [] and
                             "reviewRequests" in context)):
                    output["status"] = "review"
                if nonunion == "partial_negative_not_minor" and output.get("status") == "not_minor" and output.get("checks"):
                    output["checks"].append(dict(output["checks"][0], rationale="重复说明同一引文"))
                self.reply({"choices": [{"finish_reason": "stop", "message": {
                    "content": json.dumps(output, ensure_ascii=False)}}]})

        server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        env = os.environ.copy()
        env.update(HOST="127.0.0.1", PORT=str(port), LLAMA_TEXT_MODEL="synthetic",
                   LLAMA_BASE_URL=f"http://127.0.0.1:{server.server_port}", APPRAISAL_WORKFLOW="EVIDENCE")
        process = subprocess.Popen([sys.argv[1]], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            base = f"http://127.0.0.1:{port}"
            for _ in range(100):
                try:
                    urllib.request.urlopen(base + "/api/health/live", timeout=1).close()
                    break
                except OSError:
                    if process.poll() is not None:
                        self.fail("鉴定服务启动失败")
                    time.sleep(0.1)
            description = "右股骨粉碎性骨折。"
            if negative_split:
                description = "全身检查未见损伤。未见鼓室积血。未见舌骨骨折。" + "资料归档完成。" * 600
            elif direct_batch:
                description = "左眶内壁骨折。\n三、鉴定结论：轻伤二级"
            elif unanswered_higher:
                description = "右股骨粉碎性骨折。左正中神经肘部以上损伤。"
                if unanswered_higher == "excluded":
                    description += "左手未见肌瘫。"
            elif joint_comparison:
                description = ("本次外伤后左肩关节活动度受限。关节功能丧失80%。"
                               "左肘关节活动度受限。关节功能丧失80%。左腕关节活动度受限。关节功能丧失80%。")
            elif duplicate_proof:
                description = "右股骨骨折不愈合。" + "资料归档完成。" * 300 + "左股骨骨折不愈合。"
            elif nonunion == "rebound_proof":
                description = "额骨粉碎性骨折。出现脑受压症状和体征。须手术治疗。"
            elif nonunion == "site_mapping":
                description = "右大腿骨骨折不愈合。"
            elif nonunion == "binding_review":
                description = "左正中神经肘上段损伤。右手遗留肌瘫（肌力2级）。"
            elif nonunion in ("partial_proof", "repeated_proof", "global_only_proof", "empty_review", "silent_review"):
                description = "右正中神经肘上段损伤遗留右手肌瘫（肌力2级）。"
            elif nonunion == "bare_with_evidence":
                description += "右股骨骨折不愈合。"
            elif nonunion is True:
                description += "右股骨骨折不愈合。"
            elif nonunion in ("excluded", "negative_review", "partial_negative", "partial_negative_not_minor"):
                description += "未见右股骨骨折不愈合。未见右股骨骨折假关节。未见右股骨骨折慢性骨髓炎。"
            elif nonunion == "review_exclusion":
                description += "右股骨骨折不愈合。未见右股骨骨折不愈合。"
            elif nonunion == "grounded_opaque":
                description += "肾损伤致肾性高血压。"
            if padding:
                description += "资料归档完成。" * 600
            if global_split:
                description += "".join(f"股骨骨折不愈合鉴别资料待核，资料序号{i}。" for i in range(160))
            if compact_proof == "overflow":
                description += "".join(f"股骨骨折复查资料待核，资料序号{i}。" for i in range(160))
            if global_conflict:
                description += "左手背有一长4.2cm瘢痕。"
            if independent_injury:
                description += "左桡骨骨折。"
            if independent_extra:
                description += "左股骨粉碎性骨折。"
            if ribs:
                description += "左侧第1-6肋骨骨折。"
            body = json.dumps({"assessmentType": "disability" if joint_comparison else "injury",
                               "treatmentStatus": "stable" if joint_comparison else "unknown", "description": description,
                               "forceReanalysis": True}, ensure_ascii=False).encode()
            if image_only:
                payload = json.loads(body)
                payload["description"] = ""
                payload["images"] = [{"mimeType": "image/jpeg", "data": base64.b64encode(
                    b"\xff\xd8\xff" + b"\x00" * 16 + b"\xff\xd9").decode()}]
                body = json.dumps(payload, ensure_ascii=False).encode()
            request = urllib.request.Request(base + "/api/analyze", body, {"Content-Type": "application/json"})
            try:
                with urllib.request.urlopen(request, timeout=60) as response:
                    result = json.load(response)["result"]
            except urllib.error.HTTPError as error:
                self.fail(f"鉴定请求失败 {error.code} {error.read().decode(errors='replace')} {steps[-20:]}")
            diagnostics = result.get("retrievalDiagnostics") or {}
            fact_ids = {fact["id"] for fact in result.get("facts", [])}
            for ref in result.get("references", []):
                for path in [ref.get("conditions", []), *ref.get("proofAlternatives", [])]:
                    for condition in path:
                        self.assertLessEqual(set(condition.get("factIds", [])), fact_ids,
                                             "最终证明引用的事实必须保留在输出中")
            self.assertLessEqual(set(diagnostics.get("modelInputClauseIds") or []),
                                 set(diagnostics.get("candidateClauseIds") or []),
                                 "送达模型的条例必须出现在检索阶段记录中")
            if negative_split:
                return result
            if image_only:
                self.assertIn("transcribed", steps)
                self.assertEqual(result["status"], "needs_review")
                self.assertIsNone(result["grade"])
                self.assertEqual(result["executionMetrics"]["calls"][2:], [0, 0])
                return result
            if joint_comparison:
                self.assertIn("joint_comparison", steps, (result["status"], steps))
                return result
            if direct_batch:
                self.assertIn("clean_input", steps)
                self.assertIn("direct_batch", steps, (result["status"], steps))
                if silent_global:
                    self.assertIn("global", steps, (result["status"], steps))
                else:
                    self.assertNotIn("global", steps, (result["status"], steps))
                return result
            if unanswered_higher:
                self.assertIn("unanswered_review", steps, (result["status"], steps[-20:]))
                return result
            supporting = [ref for ref in result.get("references", []) if ref.get("relation") == "supports"]
            if result["status"] == "preliminary":
                self.assertTrue(any(ref.get("grade") == result.get("grade") for ref in supporting))
            else:
                self.assertIsNone(result.get("grade"))
                self.assertFalse(supporting)
            for proposal in diagnostics.get("validatedProposals", []):
                witnesses = {e["factId"] for e in proposal.get("proofEvidence", [])}
                for ref in proposal.get("references", []):
                    for path in [ref.get("conditions", []), *ref.get("proofAlternatives", [])]:
                        for condition in path:
                            self.assertTrue(set(condition.get("factIds", [])) <= witnesses,
                                            "已核验条件的证据须随候选进入全局比较")
            if nonunion == "ungrounded_opaque":
                self.assertIn("opaque", steps)
                return result
            if nonunion == "grounded_opaque":
                self.assertIn("grounded_opaque", steps)
                return result
            if nonunion == "misgrounded_opaque":
                self.assertIn("misgrounded_opaque", steps)
                return result
            if nonunion == "negative_review":
                self.assertIn("global_negative", steps)
                return result
            if nonunion in ("partial_negative", "partial_negative_not_minor"):
                if nonunion == "partial_negative":
                    self.assertIn("partial_negative_reused", steps, (result["status"], steps))
                return result
            if nonunion == "global_only_proof":
                if not allow_unverified:
                    self.assertIn("global_only_proof", steps, (result["status"], steps))
                return result
            if nonunion in ("empty_review", "silent_review"):
                if not allow_unverified:
                    self.assertIn("empty_review", steps, (result["status"], steps, diagnostics.get("retainedClauseIds")))
                return result
            if nonunion in ("partial_proof", "repeated_proof"):
                if not allow_unverified:
                    self.assertIn("partial_review", steps, (steps, result["status"]))
                return result
            if nonunion == "binding_review":
                if not allow_unverified:
                    self.assertIn("binding_exposed", steps, (steps, result["status"]))
                return result
            if nonunion == "site_mapping":
                self.assertIn("site_mapping_review", steps)
                return result
            if nonunion == "rebound_proof":
                return result
            if padding == "overflow":
                self.assertIn("targeted_overflow", steps)
                if global_split:
                    self.assertGreaterEqual(steps.count("global_piece"), 2)
                    self.assertIn("global_split_budget", steps)
                return result
            if extraction_gap:
                self.assertIn("raw_gap_visible", steps)
                return result
            if retry_contract:
                self.assertIn("retry_preserved", steps)
            if nonselected_proof:
                self.assertIn("nonselected_proof", steps)
                self.assertGreaterEqual(steps.count("global"), 2)
            if duplicate_proof:
                self.assertGreaterEqual(steps.count("separate_witness"), 2)
                return result
            if nonunion == "bare_with_evidence":
                return result
            if nonunion is False:
                self.assertNotIn("global", steps)
                return result
            if not single_scope:
                self.assertIn("global", steps, (result["status"], result.get("warnings"), steps,
                                              [(b.get("modelClauseId"), b.get("status"), "5.9.3.e" in b.get("clauseIds", []))
                                               for b in diagnostics.get("inputBatches", [])],
                                              len(diagnostics.get("validatedProposals", []))))
            if padding and cross_checks != "review" and not passage_split and not single_scope:
                self.assertIn("scoped", steps)
            if passage_split:
                self.assertIn("source_scoped", steps)
            if compact_proof == "overflow":
                self.assertIn("compact_budget", steps)
                self.assertIn("pruned_proof", steps)
            elif compact_proof:
                self.assertIn("full_proof", steps)
            if single_scope:
                self.assertIn("single_scope", steps)
            if count_comparison_tokens:
                self.assertTrue(comparison_tokenizations)
                self.assertEqual(len(comparison_tokenizations), len(set(comparison_tokenizations)),
                                 "同一全局比较包不应重复请求分词")
            if cross_checks:
                self.assertIn("cross_checks", steps)
            if ribs:
                self.assertIn("rib_minimum", steps)
            if global_conflict:
                self.assertLessEqual(steps.count("reconsidered"), 1)
            return result
        finally:
            process.terminate()
            process.wait(timeout=10)
            server.shutdown()
            server.server_close()

    def test_complete_batch_selection_avoids_repeat_comparison(self):
        result = self.run_case(False, direct_batch=True)
        self.assertEqual(result["status"], "preliminary")
        self.assertEqual(result["retrievalDiagnostics"]["globalComparison"].get("source"), "complete_batch_selection")
        self.assertEqual(sum(result["executionMetrics"]["calls"]), 2)
        proposals = result["retrievalDiagnostics"]["validatedProposals"]
        self.assertEqual(sum(ref["id"] == "5.2.5.d" for p in proposals for ref in p["references"]), 1)

    def test_null_global_selection_requires_review(self):
        result = self.run_case(False, direct_batch=True, silent_global=True)
        self.assertEqual(result["status"], "needs_review")
        self.assertIsNone(result["grade"])
        self.assertIsNone(result["retrievalDiagnostics"]["globalComparison"].get("clauseId"))

    def test_image_only_skips_unverifiable_grading(self):
        self.run_case(False, image_only=True)

    def test_global_comparison_keeps_distinct_joint_evidence(self):
        self.assertEqual(self.run_case(False, joint_comparison=True)["status"], "preliminary")

    def test_structured_retry_preserves_assessment_instruction(self):
        result = self.run_case(False, retry_contract=True)
        self.assertEqual(result["status"], "preliminary")

    def test_pending_choice_requires_source_evidence(self):
        absent = self.run_case(False)
        self.assertEqual(absent["status"], "preliminary")
        self.assertEqual(absent["grade"], "轻伤一级")
        present = self.run_case(True)
        self.assertEqual(present["status"], "preliminary")
        self.assertEqual(present["grade"], "重伤二级")
        self.assertIn("5.9.2.l", present["retrievalDiagnostics"]["deferredGlobalReviewClauseIds"])
        excluded = self.run_case("excluded")
        self.assertEqual(excluded["status"], "preliminary")
        self.assertEqual(excluded["grade"], "轻伤一级")

    def test_opaque_selection_without_evidence_does_not_block_grade(self):
        result = self.run_case("ungrounded_opaque")
        self.assertEqual(result["status"], "preliminary")
        self.assertEqual(result["grade"], "轻伤一级")

    def test_grounded_opaque_higher_clause_remains_for_review(self):
        result = self.run_case("grounded_opaque")
        self.assertEqual(result["status"], "needs_review")
        self.assertIsNone(result["grade"])

    def test_unrelated_quote_does_not_block_grade(self):
        result = self.run_case("misgrounded_opaque")
        self.assertEqual(result["status"], "preliminary")
        self.assertEqual(result["grade"], "轻伤一级")

    def test_review_retains_exclusion_validation(self):
        result = self.run_case("review_exclusion")
        self.assertEqual(result["status"], "needs_review")
        self.assertIsNone(result["grade"])
        checks = result["retrievalDiagnostics"]["globalComparison"].get("pendingExclusions", [])
        self.assertTrue(any(c["clauseId"] == "5.9.2.l" for c in checks))

    def test_global_comparison_retains_relevant_context_under_budget(self):
        result = self.run_case(True, padding=True, count_comparison_tokens=True)
        self.assertEqual(result["status"], "preliminary")
        self.assertEqual(result["grade"], "重伤二级")

    def test_request_reuses_token_counts(self):
        result = self.run_case(True, padding=True, count_comparison_tokens="all")
        self.assertEqual(result["status"], "preliminary")

    def test_source_exclusions_are_reviewed_in_bounded_packets(self):
        result = self.run_case("negative_split", negative_split=True)
        comparison = result["retrievalDiagnostics"]["exclusionComparison"]
        self.assertGreater(len(result["retrievalDiagnostics"]["inputBatches"]), 1)
        self.assertEqual(comparison["status"], "not_minor")
        self.assertEqual(result["status"], "not_minor")
        rejected = self.run_case("negative_split", negative_split=True, negative_final_rejected=True)
        self.assertNotEqual(rejected["status"], "not_minor")

    def test_clause_exclusion_survives_an_inconclusive_batch(self):
        result = self.run_case("negative_review")
        self.assertNotEqual(result["status"], "not_minor")

    def test_global_comparison_reuses_verified_rib_count(self):
        self.run_case(True, ribs=True)

    def test_review_does_not_promote_unverified_semantic_condition(self):
        result = self.run_case("partial_proof", allow_unverified=True)
        self.assertEqual(result["status"], "needs_review")
        self.assertIsNone(result["grade"])
        self.assertIn("semantic_grounding_missing", json.dumps(result["retrievalDiagnostics"], ensure_ascii=False))

    def test_repeated_unverified_check_does_not_establish_proof(self):
        result = self.run_case("repeated_proof", allow_unverified=True)
        self.assertEqual(result["status"], "needs_review")
        self.assertIsNone(result["grade"])
        self.assertIn("semantic_grounding_missing", json.dumps(result["retrievalDiagnostics"], ensure_ascii=False))

    def test_misassigned_alternative_quote_reaches_rebinding(self):
        result = self.run_case("rebound_proof")
        bindings = [binding for batch in result["retrievalDiagnostics"].get("inputBatches", [])
                    for binding in batch.get("validation", {}).get("conditionRebindings", [])]
        self.assertTrue(any(b.get("from") == "5.1.2.c:0" and b.get("to") == "5.1.2.c:1" for b in bindings), bindings)

    def test_unverified_leaves_cannot_establish_injury_binding(self):
        result = self.run_case("binding_review", allow_unverified=True)
        self.assertEqual(result["status"], "needs_review")
        self.assertIsNone(result["grade"])
        self.assertIn("semantic_grounding_missing", json.dumps(result["retrievalDiagnostics"], ensure_ascii=False))

    def test_incomplete_extraction_uses_original_passages(self):
        result = self.run_case(False, extraction_gap=True)
        self.assertEqual(result["status"], "preliminary")
        self.assertEqual(result["grade"], "轻伤一级")
        self.assertIn("truncated", {r["status"] for r in result["retrievalDiagnostics"]["extractionCoverage"]})

    def test_repeated_site_mapping_cannot_prove_grade(self):
        result = self.run_case("site_mapping")
        self.assertEqual(result["status"], "needs_review")
        self.assertNotEqual(result.get("grade"), "重伤二级")

    def test_full_packet_controls_batch_size(self):
        result = self.run_case(False, budget_probe=True)
        diagnostics = result["retrievalDiagnostics"]
        batches = diagnostics["inputBatches"]
        self.assertGreaterEqual(max(len(batch["clauseIds"]) for batch in batches),
                                (len(diagnostics["retainedClauseIds"]) + 1) // 2)

    def test_global_conflict_is_resolved_by_scoped_model_choice(self):
        result = self.run_case(True, global_conflict=True)
        self.assertEqual(result["status"], "preliminary")
        self.assertEqual(result["grade"], "重伤二级")
        self.assertEqual(result["retrievalDiagnostics"]["globalComparison"]["selectionRecheck"]["clauseId"], "5.9.2.l")
        self.assertIn("5.9.2.l", result["retrievalDiagnostics"]["globalComparison"]["blockingClauses"])

    def test_unresolved_global_conflict_remains_for_review(self):
        result = self.run_case(True, global_conflict=True, unresolved_recheck=True)
        self.assertEqual(result["status"], "needs_review")
        self.assertIsNone(result["grade"])

    def test_independent_additional_proof_survives_comparison(self):
        result = self.run_case(True, global_conflict=True, independent_extra=True)
        self.assertEqual(result["status"], "preliminary")
        self.assertEqual(result["grade"], "重伤二级")
        conclusions = result["retrievalDiagnostics"]["independentConclusions"]
        self.assertTrue(any(item["clauseId"] == "5.9.3.e" for item in conclusions))

    def test_unbound_additional_proof_waits_for_global_comparison(self):
        result = self.run_case(True, global_conflict=True, independent_extra="unbound")
        self.assertEqual(result["status"], "preliminary")
        self.assertEqual(result["retrievalDiagnostics"]["independentConclusions"], [])

    def test_higher_candidate_can_locate_omitted_evidence_in_review(self):
        result = self.run_case("bare_with_evidence")
        self.assertEqual(result["status"], "preliminary")
        self.assertEqual(result["grade"], "重伤二级")

    def test_global_comparison_cannot_complete_unverified_equivalence(self):
        result = self.run_case("global_only_proof", allow_unverified=True)
        self.assertEqual(result["status"], "needs_review")
        self.assertIsNone(result["grade"])
        self.assertIn("semantic_grounding_missing", json.dumps(result["retrievalDiagnostics"], ensure_ascii=False))

    def test_empty_answer_leaves_unverified_condition_open(self):
        result = self.run_case("empty_review", allow_unverified=True)
        self.assertEqual(result["status"], "needs_review")
        self.assertIsNone(result["grade"])
        self.assertIn("semantic_grounding_missing", json.dumps(result["retrievalDiagnostics"], ensure_ascii=False))

    def test_unselected_unverified_candidate_remains_open(self):
        result = self.run_case("silent_review", allow_unverified=True)
        self.assertEqual(result["status"], "needs_review")
        self.assertIsNone(result["grade"])
        self.assertIn("semantic_grounding_missing", json.dumps(result["retrievalDiagnostics"], ensure_ascii=False))

    def test_partial_exclusion_is_reused_in_review(self):
        result = self.run_case("partial_negative")
        self.assertNotEqual(result["status"], "not_minor")

    def test_incomplete_negative_proposal_preserves_partial_exclusion(self):
        result = self.run_case("partial_negative_not_minor")
        self.assertNotEqual(result["status"], "not_minor")
        self.assertEqual(result["retrievalDiagnostics"]["verifiedConditionProofCount"]["contradicted"], 1)

    def test_unanswered_grounded_higher_candidate_is_reviewed(self):
        result = self.run_case(False, unanswered_higher=True)
        self.assertEqual(result["status"], "needs_review")
        self.assertIsNone(result["grade"])
        for batch in result["retrievalDiagnostics"]["inputBatches"]:
            self.assertIn("deliveredConditionIds", batch)
            for item in batch["validation"]["conditionValidation"] or []:
                self.assertNotEqual(item.get("executionState"), "not_answered_or_delivered")

    def test_unbound_exclusion_keeps_review(self):
        result = self.run_case(False, unanswered_higher="excluded")
        self.assertEqual(result["status"], "needs_review")
        self.assertIsNone(result["grade"])

    def test_clause_exclusion_allows_independent_injury(self):
        result = self.run_case("excluded", independent_injury=True)
        self.assertEqual(result["status"], "preliminary")
        self.assertEqual(result["grade"], "轻伤一级")

    def test_overflow_resolves_pending_candidate_separately(self):
        result = self.run_case(True, padding="overflow")
        self.assertEqual(result["status"], "preliminary")
        self.assertEqual(result["grade"], "重伤二级")

    def test_global_review_splits_oversized_evidence(self):
        result = self.run_case(True, padding="overflow", global_split=True)
        self.assertEqual(result["status"], "preliminary")
        self.assertEqual(result["grade"], "重伤二级")

    def test_complete_proof_retains_optional_branches_when_budget_allows(self):
        result = self.run_case(False, compact_proof=True)
        self.assertEqual(result["status"], "preliminary")

    def test_complete_proof_compacts_when_over_budget(self):
        result = self.run_case(False, padding=True, compact_proof="overflow")
        self.assertEqual(result["status"], "preliminary")

    def test_single_candidate_splits_source_passages(self):
        result = self.run_case(True, padding=True, passage_split=True)
        self.assertEqual(result["status"], "preliminary")
        self.assertEqual(result["grade"], "重伤二级")

    def test_single_clause_splits_passages_under_tight_budget(self):
        result = self.run_case(True, padding=True, single_scope=True)
        self.assertEqual(result["status"], "preliminary")
        self.assertEqual(result["grade"], "重伤二级")

    def test_same_clause_keeps_separate_batch_proofs(self):
        result = self.run_case(True, padding=True, passage_split=True, duplicate_proof=True)
        ref = next(r for r in result["references"] if r["id"] == "5.9.2.l" and r["relation"] == "supports")
        self.assertTrue(ref.get("proofAlternatives"))
        facts = {f["id"]: f["evidence"] for f in result["facts"]}
        paths = [ref["conditions"], *ref["proofAlternatives"]]
        quotes = {facts[fid] for path in paths for condition in path for fid in condition["factIds"]}
        self.assertTrue({"右股骨骨折不愈合", "左股骨骨折不愈合"} <= quotes)

    def test_global_comparison_retains_nonselected_complete_proof(self):
        result = self.run_case(True, nonselected_proof=True)
        self.assertEqual(result["status"], "preliminary")
        self.assertEqual(result["grade"], "重伤二级")

    def test_initial_batch_retains_other_candidate_checks(self):
        result = self.run_case(True, cross_checks=True)
        self.assertEqual(result["status"], "preliminary")
        self.assertEqual(result["grade"], "重伤二级")

    def test_review_batch_retains_other_candidate_checks(self):
        result = self.run_case(True, padding=True, cross_checks="review")
        self.assertEqual(result["status"], "preliminary")
        self.assertEqual(result["grade"], "重伤二级")
        self.assertNotIn("pendingValidation", result["retrievalDiagnostics"]["globalComparison"])



if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
