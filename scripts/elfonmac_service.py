#!/usr/bin/env python3
"""Per-user ElfOnMac process service; lifecycle management, not a sandbox."""
import argparse
import json
import os
from pathlib import Path
import signal
import socket
import socketserver
import subprocess
import sys
import threading
import time
import uuid


MAX_REQUEST = 64 * 1024


def stop_process_group(proc, grace=0.25):
    pgid = proc.pid
    for sig in (signal.SIGTERM, signal.SIGKILL):
        try:
            os.killpg(pgid, sig)
        except ProcessLookupError:
            return
        except PermissionError:
            if proc.poll() is None:
                raise
            try:
                os.killpg(pgid, sig)
            except ProcessLookupError:
                return
        if sig == signal.SIGTERM:
            time.sleep(grace)


class Session:
    def __init__(self, session_id, name, proc):
        self.id = session_id
        self.name = name
        self.proc = proc
        self.state = 'running'
        self.exit_code = None
        self.done = threading.Event()
        self.stop_lock = threading.Lock()


class Manager:
    def __init__(self):
        self.lock = threading.Lock()
        self.sessions = {}
        self.server = None

    @staticmethod
    def summary(session):
        return {'id': session.id, 'name': session.name,
                'pid': session.proc.pid, 'state': session.state,
                'exit_code': session.exit_code}

    def start(self, name, command):
        if not isinstance(name, str) or not name or len(name) > 128:
            raise ValueError('name must contain 1-128 characters')
        if (not isinstance(command, list) or not command or
                len(command) > 256 or
                any(not isinstance(arg, str) or len(arg) > 8192
                    for arg in command)):
            raise ValueError('command must be a non-empty string array')
        env = dict(os.environ)
        env['EOM_SUPERVISED'] = '1'
        proc = subprocess.Popen(command, env=env, start_new_session=True,
                                close_fds=True)
        session = Session(uuid.uuid4().hex, name, proc)
        with self.lock:
            self.sessions[session.id] = session
        threading.Thread(target=self._reap, args=(session,),
                         name=f'eom-session-{session.id[:8]}',
                         daemon=True).start()
        return self.summary(session)

    def _reap(self, session):
        code = session.proc.wait()
        with session.stop_lock:
            try:
                stop_process_group(session.proc)
            finally:
                session.exit_code = code if code >= 0 else 128 - code
                session.state = 'exited'
                session.done.set()

    def list(self):
        with self.lock:
            return [self.summary(session)
                    for session in self.sessions.values()]

    def stop(self, session_id):
        with self.lock:
            session = self.sessions.get(session_id)
        if session is None:
            raise KeyError('unknown session')
        with session.stop_lock:
            if not session.done.is_set():
                stop_process_group(session.proc)
                try:
                    session.proc.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    raise RuntimeError('leader did not exit after group kill')
        session.done.wait(timeout=5)
        return self.summary(session)

    def shutdown(self):
        with self.lock:
            sessions = list(self.sessions.values())
        for session in sessions:
            if not session.done.is_set():
                self.stop(session.id)
        if self.server is not None:
            threading.Thread(target=self.server.shutdown, daemon=True).start()


class RequestHandler(socketserver.StreamRequestHandler):
    def handle(self):
        try:
            raw = self.rfile.readline(MAX_REQUEST + 1)
            if len(raw) > MAX_REQUEST or not raw.endswith(b'\n'):
                raise ValueError('request must be one JSON line under 64 KiB')
            request = json.loads(raw)
            if not isinstance(request, dict):
                raise ValueError('request must be a JSON object')
            result = self.dispatch(request)
            response = {'ok': True, 'result': result}
        except (ValueError, KeyError, RuntimeError, OSError,
                json.JSONDecodeError) as exc:
            response = {'ok': False, 'error': str(exc)}
        self.wfile.write(json.dumps(response).encode() + b'\n')

    def dispatch(self, request):
        op = request.get('op')
        manager = self.server.manager
        if op == 'start':
            return manager.start(request.get('name'), request.get('command'))
        if op == 'list':
            return manager.list()
        if op == 'stop':
            return manager.stop(request.get('id'))
        if op == 'shutdown':
            manager.shutdown()
            return {'stopping': True}
        raise ValueError('op must be start, list, stop or shutdown')


class LocalServer(socketserver.ThreadingUnixStreamServer):
    daemon_threads = True
    allow_reuse_address = False

    def __init__(self, path, manager):
        self.manager = manager
        super().__init__(path, RequestHandler)


def serve(path):
    socket_path = Path(path).expanduser().absolute()
    if socket_path.exists() or socket_path.is_symlink():
        raise FileExistsError(f'socket path already exists: {socket_path}')
    socket_path.parent.mkdir(parents=True, exist_ok=True)
    manager = Manager()
    old_umask = os.umask(0o177)
    try:
        server = LocalServer(str(socket_path), manager)
    finally:
        os.umask(old_umask)
    manager.server = server
    os.chmod(socket_path, 0o600)
    socket_stat = socket_path.stat()
    print(f'ElfOnMac service listening: {socket_path}', flush=True)
    try:
        server.serve_forever(poll_interval=0.1)
    finally:
        manager.shutdown()
        server.server_close()
        try:
            current = socket_path.stat()
            if (current.st_dev, current.st_ino) == (socket_stat.st_dev,
                                                     socket_stat.st_ino):
                socket_path.unlink()
        except FileNotFoundError:
            pass


def request(path, payload):
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
        client.settimeout(10)
        client.connect(str(Path(path).expanduser()))
        client.sendall(json.dumps(payload).encode() + b'\n')
        chunks = bytearray()
        while not chunks.endswith(b'\n'):
            part = client.recv(4096)
            if not part:
                raise ConnectionError('service closed without a response')
            chunks.extend(part)
            if len(chunks) > MAX_REQUEST:
                raise ValueError('service response exceeds 64 KiB')
    response = json.loads(chunks)
    if not response.get('ok'):
        raise RuntimeError(response.get('error', 'service request failed'))
    return response['result']


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='action', required=True)
    server_parser = sub.add_parser('serve', help='run the foreground service')
    server_parser.add_argument('--socket', required=True)
    for action in ('list', 'stop', 'shutdown'):
        command = sub.add_parser(action)
        command.add_argument('--socket', required=True)
        if action == 'stop':
            command.add_argument('id')
    start_parser = sub.add_parser('start', help='start a managed process')
    start_parser.add_argument('--socket', required=True)
    start_parser.add_argument('--name', required=True)
    start_parser.add_argument('command', nargs=argparse.REMAINDER)
    args = parser.parse_args()
    if args.action == 'serve':
        try:
            serve(args.socket)
            return 0
        except OSError as exc:
            print(f'ElfOnMac service: {exc}', file=sys.stderr)
            return 1
    try:
        if args.action == 'start':
            command = args.command[1:] if args.command[:1] == ['--'] else args.command
            result = request(args.socket, {'op': 'start', 'name': args.name,
                                           'command': command})
        elif args.action == 'list':
            result = request(args.socket, {'op': 'list'})
        elif args.action == 'stop':
            result = request(args.socket, {'op': 'stop', 'id': args.id})
        else:
            result = request(args.socket, {'op': 'shutdown'})
        print(json.dumps(result, sort_keys=True))
        return 0
    except (OSError, RuntimeError, ValueError, ConnectionError) as exc:
        print(f'ElfOnMac service: {exc}', file=sys.stderr)
        return 1


if __name__ == '__main__':
    sys.exit(main())
