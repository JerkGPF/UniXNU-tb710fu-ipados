#!/usr/bin/env python3
"""Small static HTTP file server with single-range byte requests (for Safari <video> seeking)."""
import http.server
import os
import re
import socketserver
import sys

ROOT = os.path.realpath(sys.argv[1] if len(sys.argv) > 1 else '.')
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 8000
RANGE_RE = re.compile(r'bytes=(\d*)-(\d*)$')

MIME = {
    '.html': 'text/html; charset=utf-8', '.htm': 'text/html; charset=utf-8',
    '.mp4': 'video/mp4', '.m4v': 'video/mp4', '.m4a': 'audio/mp4',
    '.js': 'text/javascript; charset=utf-8', '.css': 'text/css; charset=utf-8',
    '.png': 'image/png', '.jpg': 'image/jpeg', '.txt': 'text/plain; charset=utf-8',
}


class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def log_message(self, fmt, *args):
        sys.stderr.write('%s - %s\n' % (self.address_string(), fmt % args))

    def _resolve(self):
        path = self.path.split('?', 1)[0]
        path = path.split('#', 1)[0]
        if path == '/':
            path = '/index.html'
        rel = os.path.normpath(path.lstrip('/'))
        if rel.startswith('..') or '\x00' in rel:
            return None
        full = os.path.realpath(os.path.join(ROOT, rel))
        if full != ROOT and not full.startswith(ROOT + os.sep):
            return None
        return full

    def _serve(self, send_body):
        full = self._resolve()
        if full is None or not os.path.isfile(full):
            body = b'Not Found\n'
            self.send_response(404)
            self.send_header('Content-Type', 'text/plain')
            self.send_header('Content-Length', str(len(body)))
            self.send_header('Connection', 'close')
            self.end_headers()
            if send_body:
                self.wfile.write(body)
            return
        size = os.path.getsize(full)
        ctype = MIME.get(os.path.splitext(full)[1].lower(), 'application/octet-stream')
        rng = self.headers.get('Range')
        start, end, partial = 0, size - 1, False
        if rng:
            m = RANGE_RE.match(rng.strip())
            if m:
                a, b = m.group(1), m.group(2)
                if a == '' and b != '':
                    suffix = int(b)
                    start = max(0, size - suffix)
                    end = size - 1
                    partial = True
                elif a != '':
                    start = int(a)
                    end = int(b) if b != '' else size - 1
                    end = min(end, size - 1)
                    partial = start <= end and start < size
                    if not partial:
                        self.send_response(416)
                        self.send_header('Content-Range', 'bytes */%d' % size)
                        self.send_header('Content-Length', '0')
                        self.send_header('Connection', 'close')
                        self.end_headers()
                        return
        length = end - start + 1 if size else 0
        self.send_response(206 if partial else 200)
        self.send_header('Content-Type', ctype)
        self.send_header('Accept-Ranges', 'bytes')
        if partial:
            self.send_header('Content-Range', 'bytes %d-%d/%d' % (start, end, size))
        self.send_header('Content-Length', str(length))
        self.send_header('Cache-Control', 'no-store')
        self.send_header('Connection', 'close')
        self.end_headers()
        if not send_body:
            return
        try:
            with open(full, 'rb') as f:
                f.seek(start)
                remain = length
                while remain > 0:
                    chunk = f.read(min(256 * 1024, remain))
                    if not chunk:
                        break
                    self.wfile.write(chunk)
                    remain -= len(chunk)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def do_GET(self):
        self._serve(True)

    def do_HEAD(self):
        self._serve(False)


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


if __name__ == '__main__':
    os.chdir(ROOT)
    with Server(('0.0.0.0', PORT), Handler) as srv:
        print('serving %s on 0.0.0.0:%d' % (ROOT, PORT), flush=True)
        srv.serve_forever()
