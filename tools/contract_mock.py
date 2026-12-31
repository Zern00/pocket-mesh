#!/usr/bin/env python3
"""Stateless loopback playback for the public or worker HTTP examples."""

import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from urllib.parse import urlsplit

from contract_cases import contracts, operations, read_json, response_content
from contract_samples import samples


def playback(service):
    docs, files = contracts(), samples()
    routes, replies = operations(docs), {}
    for case in read_json("examples/http.json"):
        name = case["operationId"]
        target, method, template, _, operation = routes[name]
        if target != service:
            continue
        path = template.format(**case.get("parameters", {}))
        status = case["status"]
        content = response_content(docs[service], operation, status)
        media = next(iter(content), None)
        body = b""
        if media in ("image/png", "model/gltf-binary"):
            body = files[case["response"]]
        elif media:
            body = json.dumps(case["response"], ensure_ascii=False).encode()
        replies.setdefault((method, path), {})[str(status)] = (status, media, body)
    return replies


def handler(replies):
    class Playback(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def respond(self):
            # One request per connection. Never interpret uploaded files, save data or log tokens.
            self.close_connection = True
            try:
                size = int(self.headers.get("Content-Length", "0"))
            except ValueError:
                self.send_error(400)
                return
            if self.headers.get("Transfer-Encoding") or size < 0 or size > 8 * 1024 * 1024:
                self.send_error(413)
                return
            self.connection.settimeout(10)
            if len(self.rfile.read(size)) != size:
                self.send_error(400)
                return
            choices = replies.get((self.command, urlsplit(self.path).path), {})
            selected = self.headers.get("X-Example-Status", next(iter(choices), None))
            if selected not in choices:
                status, media = 404, "application/problem+json"
                body = json.dumps({"type": "about:blank", "title": "No such example",
                                   "code": "missing_example", "status": 404}).encode()
            else:
                status, media, body = choices[selected]
            self.send_response(status)
            if media:
                self.send_header("Content-Type", media)
                self.send_header("Content-Length", str(len(body)))
            self.send_header("Connection", "close")
            self.end_headers()
            if body:
                self.wfile.write(body)

        do_GET = do_POST = do_PUT = do_PATCH = do_DELETE = respond

    return Playback


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("service", choices=("public", "ai"))
    parser.add_argument("--port", type=int)
    args = parser.parse_args()
    service = "openapi" if args.service == "public" else "ai"
    port = args.port or (8080 if service == "openapi" else 8090)
    with ThreadingHTTPServer(("127.0.0.1", port), handler(playback(service))) as server:
        print(f"Serving {args.service} examples at http://127.0.0.1:{port}", flush=True)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    main()
