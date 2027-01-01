#!/usr/bin/env python3
# The online play relay for any PC: the same rooms, lobby and protocol as the Cloudflare Worker (cloudflare/worker.js, where the protocol is written out), so the
# app's Online page (OnlineBridge.java) works with either. Standard library only (WebSocket by hand, RFC 6455), no TLS: on a LAN, or behind a tunnel / reverse proxy
# that adds it. The room server for the older Online room (room_server.py, hle_relay.c) is a different protocol and stays as it is.
#   python3 ws_room_server.py            (port from $PORT, default 8787)
# Players enter http://<this PC's address>:8787 as the server in ☰ → Online.
import asyncio, base64, hashlib, json, os, re, secrets, struct, sys, time

MAX_PLAYERS = 8; GRACE_S = 30; EMPTY_ROOM_S = 600; MAX_DATAGRAM = 1600; BROADCAST = 0xFFFFFFFF; ZALD = b'ZALD'
RATE_MSGS = 1500; RATE_BYTES = 1500000; MAX_ROOMS = 2000; MAX_MSG = 64 * 1024; MAX_BUFFERED = 1 << 20
MAX_CONNS = 800   # all connections together (Linux gives a program 1024 open files)
CODE_CHARS = 'ABCDEFGHJKLMNPQRSTUVWXYZ23456789'
WS_GUID = '258EAFA5-E914-47DA-95CA-C5AB0DC85B11'
rooms = {}   # code → Room

def log(*a): print(time.strftime('%H:%M:%S'), *a, flush=True)
def clean(s, n): return re.sub(r'[\x00-\x1f\x7f]', '', str(s if s is not None else '')).strip()[:n]
def family(s): return re.sub(r'[^a-z0-9_-]', '', clean(s, 24).lower())
def sha256(s): return hashlib.sha256(s.encode()).hexdigest()

class Member:
    def __init__(self, mid, name, version, sid, ws): self.id, self.name, self.version, self.sid, self.ws, self.away, self.rate = mid, name, version, sid, ws, None, [0, 0, 0]
    def public(self): return {'id': self.id, 'name': self.name, 'version': self.version, 'away': self.away is not None}

class Room:
    def __init__(self, code, meta):
        self.code, self.name, self.game, self.version, self.public = code, meta['name'], meta['game'], meta['version'], meta['public']
        self.salt = secrets.token_hex(8); self.passhash = sha256(self.salt + meta['password']) if meta['password'] else ''
        self.created = int(time.time() * 1000); self.next_id = 1; self.members = {}; self.used = False
        asyncio.get_running_loop().call_later(EMPTY_ROOM_S, self.expire_unused)
    def info(self):
        return {'code': self.code, 'name': self.name, 'game': self.game, 'version': self.version, 'players': len(self.members), 'max': MAX_PLAYERS,
                'created': self.created, 'password': bool(self.passhash), 'public': self.public}
    def roster(self): return sorted((m.public() for m in self.members.values()), key=lambda m: m['id'])
    def tell(self, v, except_id=None):
        for m in list(self.members.values()):
            if m.id != except_id and m.ws and m.away is None: m.ws.send_text(json.dumps(v))
    def expire_unused(self):
        if not self.used and not self.members and rooms.get(self.code) is self: del rooms[self.code]; log(f'room {self.code} never used: closed')
    def gone(self, m, why):   # a member leaves for good
        if self.members.get(m.id) is not m: return
        del self.members[m.id]; self.tell({'t': 'leave', 'id': m.id})
        log(f'room {self.code}: "{m.name}" left ({why}), {len(self.members)} in it')
        if not self.members and rooms.get(self.code) is self: del rooms[self.code]; log(f'room {self.code} empty: closed')

class WS:   # one WebSocket connection, server side
    def __init__(self, r, w): self.r, self.w, self.closed, self.sec = r, w, False, [0, 0]
    def frame(self, op, data):
        if self.closed: return
        full = self.w.transport.get_write_buffer_size()
        if op == 2 and full > MAX_BUFFERED: return   # (a slow phone: datagrams dropped, as on a busy network)
        if full > 4 * MAX_BUFFERED: self.closed = True; self.w.transport.abort(); return   # (one that reads nothing at all: what waits for it would grow without end)
        n = len(data); h = bytes([0x80 | op]) + (bytes([n]) if n < 126 else bytes([126]) + struct.pack('>H', n) if n < 65536 else bytes([127]) + struct.pack('>Q', n))
        try: self.w.write(h + data)
        except Exception: self.closed = True
    def send_text(self, s): self.frame(1, s.encode())
    def send_bin(self, b): self.frame(2, b)
    def close(self, code=1000, why=''):
        if not self.closed: self.frame(8, struct.pack('>H', code) + why.encode()[:100]); self.closed = True
        try: self.w.close()
        except Exception: pass
    async def recv(self):   # a whole message: (opcode 1 / 2, bytes); None once closed
        buf, op0 = b'', None
        while True:
            h = await self.r.readexactly(2); fin, op, masked, n = h[0] & 0x80, h[0] & 0x0F, h[1] & 0x80, h[1] & 0x7F
            if n == 126: n = struct.unpack('>H', await self.r.readexactly(2))[0]
            elif n == 127: n = struct.unpack('>Q', await self.r.readexactly(8))[0]
            if n > MAX_MSG or len(buf) + n > MAX_MSG: raise ValueError('message too big')
            if op >= 8 and n > 125: raise ValueError('bad frame')
            now = time.monotonic()
            if now - self.sec[0] >= 1: self.sec[:] = [now, 0]
            self.sec[1] += 1
            if self.sec[1] > 4 * RATE_MSGS: raise ValueError('flood')   # (far over what any game sends: it only costs the others)
            mask = await self.r.readexactly(4) if masked else b'\0\0\0\0'
            d = await self.r.readexactly(n)
            if masked and n: d = (int.from_bytes(d, 'big') ^ int.from_bytes((mask * (n // 4 + 1))[:n], 'big')).to_bytes(n, 'big')   # (the client's mask, all at once)
            if op == 8: return None
            if op == 9: self.frame(10, d); continue
            if op == 10: continue
            if op in (1, 2): op0, buf = op, d
            elif op == 0 and op0: buf += d
            else: raise ValueError('bad frame')
            if fin: return op0, buf

def allow(m, nbytes):
    now = time.monotonic()
    if now - m.rate[0] >= 1: m.rate[:] = [now, 0, 0]
    m.rate[1] += 1; m.rate[2] += nbytes; return m.rate[1] <= RATE_MSGS and m.rate[2] <= RATE_BYTES

async def player(ws, room):
    me = None
    try:
        first = await asyncio.wait_for(ws.recv(), 30)
        if not first or first[0] != 1: return
        v = json.loads(first[1])
        if not isinstance(v, dict) or v.get('t') != 'hello': return
        def fail(code, msg): ws.send_text(json.dumps({'t': 'error', 'code': code, 'message': msg})); ws.close(4000, code)
        if rooms.get(room.code) is not room: return fail('gone', 'This room is closed.')
        if family(v.get('game')) != room.game: return fail('game', 'This room is for another game.')
        if room.passhash and sha256(room.salt + clean(v.get('password'), 64)) != room.passhash: return fail('password', 'Wrong password.')
        sid, name, version = clean(v.get('sid'), 64), clean(v.get('name'), 32) or 'Player', clean(v.get('version'), 24)
        same = next((m for m in room.members.values() if sid and m.sid == sid), None)
        if same:   # the same player again (a dropped connection, or one the server still holds): its id back
            if same.ws and same.ws is not ws: same.ws.close(4001, 'replaced')
            if same.away: same.away.cancel(); same.away = None
            me, resumed = same, True; me.ws, me.name, me.version = ws, name, version
        else:
            if len(room.members) >= MAX_PLAYERS: return fail('full', 'The room is full.')
            me, resumed = Member(room.next_id, name, version, sid, ws), False; room.next_id += 1; room.members[me.id] = me
        room.used = True
        ws.send_text(json.dumps({'t': 'welcome', 'id': me.id, 'resumed': resumed, 'room': room.info(), 'members': room.roster()}))
        if resumed: room.tell({'t': 'state', 'id': me.id, 'away': False}, me.id)
        else: room.tell({'t': 'join', 'member': me.public()}, me.id)
        log(f'room {room.code}: "{name}" {"is back" if resumed else "joined"} as {me.id}, {len(room.members)} in it')
        while True:
            msg = await ws.recv()
            if msg is None or me.ws is not ws: break
            op, d = msg
            if op == 2:
                if len(d) < 16 or len(d) > 4 + MAX_DATAGRAM or d[4:8] != ZALD or not allow(me, len(d)): continue   # (only the local-play protocol: no open proxy)
                to = struct.unpack('>I', d[:4])[0]; out = struct.pack('>I', me.id) + d[4:]
                for o in list(room.members.values()):
                    if o.id != me.id and o.ws and o.away is None and (to == BROADCAST or to == o.id): o.ws.send_bin(out)
                continue
            try: v = json.loads(d)
            except ValueError: continue
            if not isinstance(v, dict): continue
            t = v.get('t')
            if t == 'ping': ws.send_text('{"t":"pong"}')
            elif t == 'chat':
                text = clean(v.get('text'), 200)
                if text and allow(me, 2000): room.tell({'t': 'chat', 'id': me.id, 'name': me.name, 'text': text})
            elif t == 'bye': room.gone(me, 'left'); me = None; break
    except (asyncio.IncompleteReadError, ConnectionError, asyncio.TimeoutError, ValueError, OSError): pass
    finally:
        if me and me.ws is ws and room.members.get(me.id) is me:   # dropped without "bye": away for GRACE_S, then gone
            me.ws = None; room.tell({'t': 'state', 'id': me.id, 'away': True})
            me.away = asyncio.get_running_loop().call_later(GRACE_S, room.gone, me, 'connection lost')
        ws.close()

conns = 0
async def http(r, w):
    global conns; conns += 1
    try:
        if conns > MAX_CONNS: return
        head = await asyncio.wait_for(r.readuntil(b'\r\n\r\n'), 15)
        if len(head) > 8192: return
        lines = head.decode('latin-1').split('\r\n'); method, target = lines[0].split(' ')[:2]
        hdr = {k.strip().lower(): v.strip() for k, v in (l.split(':', 1) for l in lines[1:] if ':' in l)}
        n = int(hdr.get('content-length', '0') or 0); body = await r.readexactly(n) if 0 < n <= 4096 else b''
        path, _, query = target.partition('?'); path = path.rstrip('/') or '/'
        q = dict(p.split('=', 1) for p in query.split('&') if '=' in p)
        def reply(v, status=200):
            b = json.dumps(v).encode()
            w.write(f'HTTP/1.1 {status} {"OK" if status == 200 else "Error"}\r\nContent-Type: application/json\r\nContent-Length: {len(b)}\r\nAccess-Control-Allow-Origin: *\r\nConnection: close\r\n\r\n'.encode() + b)
        m = re.fullmatch(r'/room/([A-Za-z0-9]{4,12})', path)
        if path == '/' : return reply({'service': 'nx-online', 'protocol': 1})
        if path == '/rooms' and method == 'GET':
            g = family(q.get('game', ''))
            return reply(sorted(({k: v for k, v in r_.info().items() if k != 'public'} for r_ in rooms.values()
                                 if r_.public and r_.members and len(r_.members) < MAX_PLAYERS and (not g or r_.game == g)), key=lambda e: -e['created'])[:100])
        if path == '/rooms' and method == 'POST':
            try: b = json.loads(body or b'{}')
            except ValueError: b = None
            if not isinstance(b, dict): return reply({'error': 'bad request'}, 400)
            meta = {'name': clean(b.get('name'), 32) or 'Room', 'game': family(b.get('game')), 'version': clean(b.get('version'), 24), 'public': b.get('public') is not False, 'password': clean(b.get('password'), 64)}
            if not meta['game']: return reply({'error': 'no game'}, 400)
            if len(rooms) >= MAX_ROOMS: return reply({'error': 'the server is full'}, 503)
            code = ''
            while not code or code in rooms: code = ''.join(secrets.choice(CODE_CHARS) for _ in range(6))
            rooms[code] = Room(code, meta); log(f'room {code} made: "{meta["name"]}", {meta["game"]} {meta["version"]}{", password" if meta["password"] else ""}{"" if meta["public"] else ", private"}')
            return reply({'code': code})
        if m:
            room = rooms.get(m.group(1).upper())
            if not room: return reply({'error': 'no such room'}, 404)
            if hdr.get('upgrade', '').lower() != 'websocket': return reply(room.info())
            key = hdr.get('sec-websocket-key', '')
            if not key: return reply({'error': 'bad request'}, 400)
            acc = base64.b64encode(hashlib.sha1((key + WS_GUID).encode()).digest()).decode()
            w.write(f'HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: {acc}\r\n\r\n'.encode())
            return await player(WS(r, w), room)
        return reply({'error': 'not found'}, 404)
    except (asyncio.IncompleteReadError, asyncio.LimitOverrunError, asyncio.TimeoutError, ConnectionError, ValueError, OSError): pass
    finally:
        conns -= 1
        try: await asyncio.wait_for(w.drain(), 10); w.close()
        except Exception: pass

async def main():
    port = int(os.environ.get('PORT', sys.argv[1] if len(sys.argv) > 1 else 8787))
    srv = await asyncio.start_server(http, '0.0.0.0', port)
    log(f'online play relay on port {port} (enter http://<this PC>:{port} in the app)')
    async with srv: await srv.serve_forever()

if __name__ == '__main__': asyncio.run(main())
