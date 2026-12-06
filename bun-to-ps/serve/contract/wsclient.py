"""Minimal RFC 6455 client for the contract suite: handshake, masked client frames, unmasked
server frames up to 16 MiB. SPDX-License-Identifier: GPL-3.0-or-later"""
from __future__ import annotations

import base64
import hashlib
import os
import socket
import struct

GUID = b'258EAFA5-E914-47DA-95CA-C5AB0DC85B11'
MAX_FRAME = 16 * 1024 * 1024
TEXT, BINARY, CLOSE, PING, PONG = 0x1, 0x2, 0x8, 0x9, 0xA


class WebSocket:
    def __init__(self, host, port, path='/ws', timeout=10, rcvbuf=None):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        if rcvbuf:
            self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, rcvbuf)
        self.sock.settimeout(timeout)
        self.sock.connect((host, port))
        key = base64.b64encode(os.urandom(16))
        self.sock.sendall(b'GET ' + path.encode() + b' HTTP/1.1\r\nHost: ' + f'{host}:{port}'.encode() +
                          b'\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: ' + key +
                          b'\r\nSec-WebSocket-Version: 13\r\n\r\n')
        self.buffer = b''
        while b'\r\n\r\n' not in self.buffer:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise ConnectionError('closed during handshake')
            self.buffer += chunk
        head, self.buffer = self.buffer.split(b'\r\n\r\n', 1)
        lines = head.decode('latin-1').split('\r\n')
        if ' 101 ' not in lines[0] + ' ':
            raise ConnectionError(f'handshake failed: {lines[0]}')
        accept = base64.b64encode(hashlib.sha1(key + GUID).digest()).decode()
        if not any(line.lower().startswith('sec-websocket-accept:') and line.split(':', 1)[1].strip() == accept
                   for line in lines):
            raise ConnectionError('bad Sec-WebSocket-Accept')

    def send_frame(self, opcode, payload: bytes):
        mask = os.urandom(4)
        length = len(payload)
        if length < 126:
            header = struct.pack('!BB', 0x80 | opcode, 0x80 | length)
        elif length < 65536:
            header = struct.pack('!BBH', 0x80 | opcode, 0x80 | 126, length)
        else:
            header = struct.pack('!BBQ', 0x80 | opcode, 0x80 | 127, length)
        masked = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
        self.sock.sendall(header + mask + masked)

    def send_text(self, text: str):
        self.send_frame(TEXT, text.encode())

    def send_binary(self, data: bytes):
        self.send_frame(BINARY, data)

    def close(self, code=1000, reason=''):
        try:
            self.send_frame(CLOSE, struct.pack('!H', code) + reason.encode())
        except OSError:
            pass

    def _read(self, n):
        while len(self.buffer) < n:
            chunk = self.sock.recv(max(65536, n - len(self.buffer)))
            if not chunk:
                raise ConnectionError('closed')
            self.buffer += chunk
        out, self.buffer = self.buffer[:n], self.buffer[n:]
        return out

    def recv(self):
        """Returns (opcode, payload) of the next complete message; answers pings."""
        message, first_opcode = b'', None
        while True:
            b1, b2 = self._read(2)
            fin, opcode, length = b1 & 0x80, b1 & 0x0F, b2 & 0x7F
            if b2 & 0x80:
                raise ConnectionError('server frames must not be masked')
            if length == 126:
                length = struct.unpack('!H', self._read(2))[0]
            elif length == 127:
                length = struct.unpack('!Q', self._read(8))[0]
            if length > MAX_FRAME:
                raise ConnectionError(f'frame too large: {length}')
            payload = self._read(length)
            if opcode == PING:
                self.send_frame(PONG, payload)
                continue
            if opcode in (CLOSE, PONG):
                return opcode, payload
            if opcode != 0:
                first_opcode = opcode
            message += payload
            if fin:
                return first_opcode, message

    def shutdown(self):
        try:
            self.sock.close()
        except OSError:
            pass
