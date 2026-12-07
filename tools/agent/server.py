#!/usr/bin/env python3
"""PC side of the bring-up phone's test agent (tools/agent/agent.c).

  server.py KEYFILE SPOOL [--port 8765] [--bind ADDRESS]

A job is a directory SPOOL/queue/<name>/ holding "args" (one argument per line,
./program for a file of the job, or the built-in "klog") and the files to send.
Create it elsewhere and rename it into queue/. It moves to SPOOL/sent/ when
served; the phone's output is appended to SPOOL/results/<name>.log as it comes.
"""
import argparse
import hashlib
import hmac
import os
import shutil
import socketserver
import threading
import time

lock = threading.Lock()


def next_job(spool):
    with lock:
        queue = os.path.join(spool, 'queue')
        names = sorted(n for n in os.listdir(queue)
                       if os.path.isfile(os.path.join(queue, n, 'args')))
        if not names:
            return None, None
        dst = os.path.join(spool, 'sent', names[0])
        shutil.rmtree(dst, ignore_errors=True)
        os.rename(os.path.join(queue, names[0]), dst)
        return names[0], dst


def encode(name, path, key, nonce):
    body = [f'JOB {name}\n'.encode()]
    with open(os.path.join(path, 'args')) as f:
        body += [f'ARG {line}\n'.encode() for line in f.read().splitlines()]
    for entry in sorted(os.listdir(path)):
        if entry == 'args':
            continue
        with open(os.path.join(path, entry), 'rb') as f:
            data = f.read()
        body += [f'FILE {entry} {len(data)}\n'.encode(), data]
    body = b''.join(body)
    # the phone hashes every line and file after the greeting, in order
    mac = hmac.new(key, nonce.encode() + body, hashlib.sha256).hexdigest()
    return body + f'END {mac}\n'.encode()


class Handler(socketserver.StreamRequestHandler):
    timeout = 240

    def handle(self):
        hello = self.rfile.readline(200).decode('ascii', 'replace').split()
        if len(hello) != 3 or hello[0] != 'DAGENT1':
            return
        _, nonce, boot = hello
        srv = self.server
        seen = (self.client_address[0], boot)
        if seen != srv.seen:
            srv.seen = seen
            print(f'{time.strftime("%H:%M:%S")} phone at {seen[0]}, booted {boot}', flush=True)
        name, path = next_job(srv.spool)
        if name is None:
            self.wfile.write(b'NONE\n')
            return
        self.wfile.write(encode(name, path, srv.key, nonce))
        self.wfile.flush()
        log = os.path.join(srv.spool, 'results', name + '.log')
        print(f'{time.strftime("%H:%M:%S")} sent {name}', flush=True)
        with open(log, 'wb') as out:
            try:
                while chunk := self.connection.recv(65536):
                    out.write(chunk)
                    out.flush()
            except OSError as e:
                out.write(f'\n[connection lost: {e}]\n'.encode())
        print(f'{time.strftime("%H:%M:%S")} finished {name}: {log}', flush=True)


class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('keyfile')
    ap.add_argument('spool')
    ap.add_argument('--port', type=int, default=8765)
    ap.add_argument('--bind', default='0.0.0.0')
    a = ap.parse_args()
    for d in ('queue', 'sent', 'results'):
        os.makedirs(os.path.join(a.spool, d), exist_ok=True)
    with open(a.keyfile, 'rb') as f:
        key = f.read()
    with Server((a.bind, a.port), Handler) as srv:
        srv.key, srv.spool, srv.seen = key, a.spool, None
        print(f'listening on {a.bind}:{a.port}', flush=True)
        srv.serve_forever()


if __name__ == '__main__':
    main()
