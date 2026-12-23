import importlib.util
import os
from pathlib import Path
import sys
import unittest
from unittest.mock import patch
import json
import subprocess
import threading
from http.server import BaseHTTPRequestHandler, HTTPServer

ROOT = Path(__file__).resolve().parents[1]
REFERENCE = Path(os.environ.get('T7B_REFERENCE_DIR', ROOT / 'src/appraisal/core'))
sys.path.insert(0, str(REFERENCE))
import ab_think_ref as ref

spec = importlib.util.spec_from_file_location('assessment_engine', ROOT / 'src/appraisal/core/engine.py')
bridge = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bridge)


class RouterTests(unittest.TestCase):
    def test_r9_uses_candidate_judgment_without_grade_voting(self):
        catalog = bridge.load_reference(REFERENCE)
        atom = dict(catalog['atoms'][0], text='测试材料')
        index = dict(injuries=[], missing_items=[], chapters=[], special_signals=[])
        final = dict(status='grade', primary_sub_id=atom['sub_id'], evidence_quote='测试材料',
                     condition_check='satisfied', reason='核对')
        calls = []
        def call(messages, schema, thinking):
            calls.append(thinking)
            value = index if schema == ref.SCHEMAS['index'] else final
            return {'choices': [{'finish_reason': 'stop', 'message': {'content': json.dumps(value)}}]}
        with patch('clause_retriever_ref.retrieve', return_value={'clauses': [atom]}):
            result = bridge.run('测试材料', 'test', 'R9', call, ref, catalog, '')
        self.assertEqual(result['selected']['primary_sub_id'], atom['sub_id'])
        self.assertEqual(calls, [False, False])

        calls.clear()
        def retry_call(messages, schema, thinking):
            calls.append(thinking)
            value = index if schema == ref.SCHEMAS['index'] else (
                final if thinking else dict(final, primary_sub_id='invalid'))
            return {'choices': [{'finish_reason': 'stop', 'message': {'content': json.dumps(value)}}]}
        with patch('clause_retriever_ref.retrieve', return_value={'clauses': [atom]}):
            result = bridge.run('测试材料', 'test', 'R9', retry_call, ref, catalog, '')
        self.assertEqual(result['action'], 'select')
        self.assertEqual(calls, [False, False, True])

        def invalid_index(messages, schema, thinking):
            value = {} if schema == ref.SCHEMAS['index'] else final
            return {'choices': [{'finish_reason': 'stop', 'message': {'content': json.dumps(value)}}]}
        with patch('clause_retriever_ref.retrieve', return_value={'clauses': [atom]}):
            result = bridge.run('测试材料', 'test', 'R9', invalid_index, ref, catalog, '')
        self.assertEqual(result['action'], 'select')
        self.assertIn('index', result['invalid_stages'])

        calls.clear()
        with patch('clause_retriever_ref.retrieve', return_value={'clauses': [atom]}):
            result = bridge.run('测试材料', 'test', 'R9', call, ref, catalog, '',
                                review_context={'index': index, 'clause_id': atom['clause_id']})
        self.assertEqual(result['action'], 'select')
        self.assertEqual(calls, [True])
        sentences, links = bridge.evidence_index('第一句。第二句。', [
            {'sub_id': 'C#1', 'keywords': ['第二句']}])
        self.assertEqual(sentences[links['C#1'][0]], '第二句。')
        self.assertFalse(bridge.quote_supports_site('拇指离断', '食指离断'))
        self.assertTrue(bridge.quote_supports_site('除拇指外的一个指节缺失', '食指缺失'))
        self.assertFalse(bridge.quote_supports_conditions('任何三指离断或者缺失', '食指缺失'))
        self.assertTrue(bridge.quote_supports_conditions('任何三指离断或者缺失', '三指缺失'))

    def test_direct_mode_does_not_request_b(self):
        catalog = bridge.load_reference(REFERENCE)
        clause = catalog['standard']['clauses'][0]
        answer = dict(dev_id='test', status='grade', grade=clause['grade'], primary_clause=clause['id'],
                      other_clauses=[], evidence_quote='测试材料', condition_check='satisfied', review_notes='核对')
        calls = []
        def call(messages, schema, thinking):
            calls.append(thinking)
            return {'choices': [{'finish_reason': 'stop', 'message': {'content': json.dumps(answer)}}]}
        result = bridge.run('测试材料', 'test', 'A', call, ref, catalog, '标准')
        self.assertEqual((result['action'], result['source']), ('select', 'A'))
        self.assertEqual(calls, [False])

    def test_bridge_http_without_credentials(self):
        seen = []
        class Handler(BaseHTTPRequestHandler):
            def do_POST(self):
                payload = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
                seen.append((self.path, self.headers.get('Authorization'), payload))
                answer = dict(dev_id='test', status='not_minor', grade=None, primary_clause=None,
                              other_clauses=[], evidence_quote='测试材料', condition_check='satisfied', review_notes='核对')
                data = json.dumps({'choices': [{'finish_reason': 'stop', 'message': {'content': json.dumps(answer)}}]}).encode()
                self.send_response(200)
                self.end_headers()
                self.wfile.write(data)
            def log_message(self, *args):
                pass
        server = HTTPServer(('127.0.0.1', 0), Handler)
        worker = threading.Thread(target=server.serve_forever)
        worker.start()
        try:
            request = dict(reference_dir=str(REFERENCE), statement='测试材料', record_id='test', mode='T7b',
                           model='test', upstream='http://127.0.0.1:%d' % server.server_port, timeout_seconds=5)
            proc = subprocess.run([sys.executable, '-I', '-B', str(ROOT / 'src/appraisal/core/service.py')],
                                  input=json.dumps(request).encode(), capture_output=True, timeout=15,
                                  env={k: v for k, v in os.environ.items() if k != 'LLAMA_API_KEY'})
            self.assertEqual(proc.returncode, 0)
            self.assertEqual(json.loads(proc.stdout)['selected']['status'], 'not_minor')
            self.assertEqual(seen[0][:2], ('/v1/chat/completions', None))
            self.assertFalse(seen[0][2]['chat_template_kwargs']['enable_thinking'])
            self.assertIn('json_schema', seen[0][2]['response_format'])
        finally:
            server.shutdown()
            worker.join()
            server.server_close()

    def test_agreement_and_disagreement_modes(self):
        catalog = bridge.load_reference(REFERENCE)
        atom = catalog['atoms'][0]
        other = next(a for a in catalog['atoms'] if a['grade'] != atom['grade'])
        def direct(a):
            return dict(dev_id='test', status='grade', grade=a['grade'], primary_clause=a['clause_id'],
                        other_clauses=[], evidence_quote='测试材料', condition_check='satisfied', review_notes='核对')
        def answer(value, thinking=False):
            message = {'content': json.dumps(value, ensure_ascii=False)}
            if thinking:
                message['reasoning_content'] = '复核'
            return {'choices': [{'finish_reason': 'stop', 'message': message}]}
        index = dict(injuries=[], missing_items=[], chapters=[], special_signals=[])
        check = dict(checks=[dict(sub_id=atom['sub_id'], clause_id=atom['clause_id'],
                                  clause_requirement=atom['text'], evidence_quote='测试材料', evidence_fact='测试材料',
                                  reason='核对', state='已满足')],
                     initial_result=dict(reasoning_summary='核对', status='可以定级',
                                         initial_primary_clause=atom['clause_id'], summary='核对'))
        final = dict(dev_id='test', audit_quote_exists='存在', audit_numbers_and_nature='核对',
                     audit_missed_heavier_or_missing='核对', review_notes='核对', evidence_quote='测试材料',
                     condition_check='已满足', status='可以定级', primary_sub_id=atom['sub_id'],
                     other_clauses=[], needs_human_review=False, human_review_reason='')
        for mode, disagree, expected in [('T7b', False, 'ab_agree'), ('T7b', True, 'at_agree'),
                                         ('R8', True, 'r8_no_agreement')]:
            calls = []
            def call(messages, schema, thinking):
                calls.append(thinking)
                if thinking:
                    return answer(direct(other), True)
                if schema == ref.SCHEMAS['a']:
                    return answer(direct(other if disagree else atom))
                if schema == ref.SCHEMAS['index']:
                    return answer(index)
                if schema == ref.SCHEMAS['check']:
                    return answer(check)
                return answer(final)
            with patch('clause_retriever_ref.retrieve', return_value={'clauses': [atom]}):
                result = bridge.run('测试材料', 'test', mode, call, ref, catalog, '标准')
            self.assertEqual(result['reason'], expected)
            self.assertEqual(calls.count(True), int(mode == 'T7b' and disagree))

    def test_invalid_a_requests_review_without_calling_b(self):
        calls = []
        def call(messages, schema, thinking):
            calls.append(thinking)
            return {'choices': [{'finish_reason': 'length', 'message': {'content': '{}'}}]}
        result = bridge.run('测试材料', 'test', 'T7b', call, ref, None, '')
        self.assertEqual(result['action'], 'review')
        self.assertEqual(calls, [False])

    def test_special_a_stops_without_b(self):
        import json
        catalog = bridge.load_reference(REFERENCE)
        answer = dict(dev_id='test', status='not_minor', grade=None, primary_clause=None,
                      other_clauses=[], evidence_quote='测试材料', condition_check='satisfied', review_notes='核对')
        calls = []
        def call(messages, schema, thinking):
            calls.append(thinking)
            return {'choices': [{'finish_reason': 'stop', 'message': {'content': json.dumps(answer)}}]}
        result = bridge.run('测试材料', 'test', 'T7b', call, ref, catalog, '标准')
        self.assertEqual(result['action'], 'review')
        self.assertEqual(result['selected']['status'], 'not_minor')
        self.assertEqual(calls, [False])


if __name__ == '__main__':
    unittest.main()
