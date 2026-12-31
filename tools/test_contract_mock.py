"""Exercise actual HTTP status, content type and bytes for every example."""

from http.client import HTTPConnection
from http.server import ThreadingHTTPServer
from threading import Thread
import unittest

from contract_mock import handler, playback


class PlaybackTest(unittest.TestCase):
    def test_examples(self):
        for service in ("openapi", "ai"):
            replies = playback(service)
            with ThreadingHTTPServer(("127.0.0.1", 0), handler(replies)) as server:
                thread = Thread(target=server.serve_forever, kwargs={"poll_interval": 0.02})
                thread.start()
                try:
                    client = HTTPConnection(*server.server_address, timeout=5)
                    try:
                        client.request("GET", "/health")
                        response = client.getresponse()
                        self.assertEqual(response.status, 200)
                        self.assertIn(b'"status": "ok"', response.read())
                    finally:
                        client.close()
                    for (method, path), choices in replies.items():
                        for code, (status, media, body) in choices.items():
                            with self.subTest(method=method, path=path, code=code):
                                client = HTTPConnection(*server.server_address, timeout=5)
                                try:
                                    client.request(method, path, headers={"X-Example-Status": code})
                                    response = client.getresponse()
                                    self.assertEqual(response.status, status)
                                    self.assertEqual(response.getheader("Content-Type"), media)
                                    self.assertEqual(response.read(), body)
                                finally:
                                    client.close()
                finally:
                    server.shutdown()
                    thread.join()


if __name__ == "__main__":
    unittest.main()
