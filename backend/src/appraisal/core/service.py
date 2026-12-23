"""Local model transport and JSON pipe entry point for the assessment engine."""
import json
from pathlib import Path
import sys
import urllib.parse
import urllib.request

# Isolated Python mode excludes the script directory from the import path.
sys.path.insert(0, str(Path(__file__).resolve().parent))
from engine import load_reference, run


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        return None


class LocalModel:
    def __init__(self, request):
        upstream = urllib.parse.urlsplit(request['upstream'])
        if (upstream.scheme != 'http' or upstream.hostname not in ('localhost', '127.0.0.1', '::1')
                or upstream.username or upstream.password or upstream.path or upstream.query or upstream.fragment):
            raise ValueError('upstream_must_be_local')
        self.url = request['upstream'].rstrip('/') + '/v1/chat/completions'
        self.model = request['model']
        self.timeout = request['timeout_seconds']
        self.mode = request['mode']
        self.opener = urllib.request.build_opener(urllib.request.ProxyHandler({}), NoRedirect)

    def __call__(self, messages, schema, thinking):
        payload = {'model': self.model, 'messages': messages, 'temperature': 0,
                   'chat_template_kwargs': {'enable_thinking': thinking},
                   'max_tokens': (4096 if thinking else 2048) if self.mode == 'R9'
                                 else (2048 if self.mode == 'A' else 8192)}
        if schema is not None:
            payload['response_format'] = {'type': 'json_schema', 'json_schema': {
                'name': 'assessment', 'strict': True, 'schema': schema}}
        headers = {'Content-Type': 'application/json'}
        request = urllib.request.Request(self.url, json.dumps(payload, ensure_ascii=False).encode('utf-8'), headers)
        with self.opener.open(request, timeout=self.timeout) as response:
            data = response.read(2 * 1024 * 1024 + 1)
            if len(data) > 2 * 1024 * 1024:
                raise ValueError('response_too_large')
            return json.loads(data)


def main():
    request = json.load(sys.stdin)
    directory = Path(request['reference_dir']).resolve()
    sys.path.insert(0, str(directory))
    catalog = load_reference(directory)
    import ab_think_ref as reference
    compact = (directory / 'injury_compact.txt').read_text(encoding='utf-8')
    result = run(request['statement'], request['record_id'], request['mode'], LocalModel(request),
                 reference, catalog, compact, capture=request.get('include_stage_answers') is True,
                 collect_all=request.get('collect_all_stages') is True,
                 review_context=request.get('review_context'), ablation=request.get('ablation', 'none'),
                 pipeline=request.get('pipeline'))
    json.dump(result, sys.stdout, ensure_ascii=False)


if __name__ == '__main__':
    try:
        sys.stdin.reconfigure(encoding='utf-8')
        sys.stdout.reconfigure(encoding='utf-8')
        main()
    except Exception:
        # Never print material, credentials, or model responses in error output.
        sys.exit(1)
