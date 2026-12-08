#!/usr/bin/env python3
"""PC side of the bring-up phone's test agent (tools/agent/agent.c).

  server.py KEYFILE SPOOL [--port 8765] [--bind ADDRESS] [--usb]

--usb also fetches the phone over the cable (kernel dusb=1) through the PC's
usbmuxd; jobs go over whichever link asks first.

A job is a directory SPOOL/queue/<name>/ holding "args" (one argument per line,
./program for a file of the job, or the built-in "klog") and the files to send.
Create it elsewhere and rename it into queue/. It moves to SPOOL/sent/ when
served; the phone's output is appended to SPOOL/results/<name>.log as it comes.
"""
import argparse
import hashlib
import hmac
import os
import plistlib
import shutil
import socket
import struct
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


def talk(srv, conn, where):
    """One connection from the phone: its greeting, a job, the job's output."""
    rfile, wfile = conn.makefile('rb'), conn.makefile('wb')
    hello = rfile.readline(200).decode('ascii', 'replace').split()
    if len(hello) != 3 or hello[0] != 'DAGENT1':
        return
    _, nonce, boot = hello
    seen = boot
    # without a clock the phone reports the same boot time on every boot, so a
    # silence is reported too
    quiet = time.monotonic() - srv.last.get(where, float('-inf')) > 30
    srv.last[where] = time.monotonic()
    if srv.seen.get(where) != seen or quiet:
        srv.seen[where] = seen
        print(f'{time.strftime("%H:%M:%S")} phone at {where}, booted {boot}', flush=True)
    # the cable is quicker and does not drop: Wi-Fi gets jobs only without it
    if where == 'USB':
        srv.usb_seen = time.monotonic()
    elif time.monotonic() - srv.usb_seen < 10:
        wfile.write(b'NONE\n')
        wfile.flush()
        return
    name, path = next_job(srv.spool)
    if name is None:
        wfile.write(b'NONE\n')
        wfile.flush()
        return
    payload = encode(name, path, srv.key, nonce)
    print(f'{time.strftime("%H:%M:%S")} sending {name} ({len(payload)} bytes) over {where}', flush=True)
    t0 = time.monotonic()
    try:
        wfile.write(payload)
        wfile.flush()
    except OSError as e:
        print(f'{time.strftime("%H:%M:%S")} send error {name} over {where}: {e}', flush=True)
        raise
    log = os.path.join(srv.spool, 'results', name + '.log')
    print(f'{time.strftime("%H:%M:%S")} sent {name} over {where} in {time.monotonic() - t0:.2f}s', flush=True)
    with open(log, 'wb') as out:
        try:
            while chunk := conn.recv(65536):
                out.write(chunk)
                out.flush()
        except OSError as e:
            out.write(f'\n[connection lost: {e}]\n'.encode())
    print(f'{time.strftime("%H:%M:%S")} finished {name}: {log}', flush=True)


class Handler(socketserver.BaseRequestHandler):
    def handle(self):
        self.request.settimeout(240)
        talk(self.server, self.request, self.client_address[0])


# the serial number the kernel's driver gives (bsd/dev/dandelion_usb.c)
PHONE = '00008020000DA0DE110A0001'
PHONE_PORT = 8766


def usbmux(message):
    """Send usbmuxd one request; returns the connection and its answer."""
    s = socket.socket(socket.AF_UNIX)
    s.settimeout(10)
    s.connect('/var/run/usbmuxd')
    body = plistlib.dumps(dict(message, ClientVersionString='dandelion', ProgName='dandelion'))
    s.sendall(struct.pack('<IIII', 16 + len(body), 1, 8, 1) + body)

    def take(n):
        data = b''
        while len(data) < n:
            part = s.recv(n - len(data))
            if not part:
                raise OSError('usbmuxd closed the connection')
            data += part
        return data

    length = struct.unpack('<IIII', take(16))[0]
    return s, plistlib.loads(take(length - 16))


def usb_phone():
    """A connection to the agent on our phone, and no other device, or None."""
    s, answer = usbmux({'MessageType': 'ListDevices'})
    s.close()
    for device in answer.get('DeviceList', []):
        if device.get('Properties', {}).get('SerialNumber', '').replace('-', '') != PHONE:
            continue
        s, answer = usbmux({'MessageType': 'Connect', 'DeviceID': device['DeviceID'],
                            'PortNumber': socket.htons(PHONE_PORT)})
        if answer.get('Number') == 0:
            s.settimeout(240)
            return s
        s.close()
    return None


def usb_loop(srv):
    while True:
        try:
            conn = usb_phone()
            if conn is not None:
                with conn:
                    talk(srv, conn, 'USB')
        except OSError:
            pass
        time.sleep(3)


class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('keyfile')
    ap.add_argument('spool')
    ap.add_argument('--port', type=int, default=8765)
    ap.add_argument('--bind', default='0.0.0.0')
    ap.add_argument('--usb', action='store_true')
    a = ap.parse_args()
    for d in ('queue', 'sent', 'results'):
        os.makedirs(os.path.join(a.spool, d), exist_ok=True)
    with open(a.keyfile, 'rb') as f:
        key = f.read()
    with Server((a.bind, a.port), Handler) as srv:
        srv.key, srv.spool, srv.seen, srv.last = key, a.spool, {}, {}
        srv.usb_seen = float('-inf')
        print(f'listening on {a.bind}:{a.port}', flush=True)
        if a.usb:
            threading.Thread(target=usb_loop, args=(srv,), daemon=True).start()
        srv.serve_forever()


if __name__ == '__main__':
    main()
