#!/usr/bin/env python3
# (as root of a network namespace of its own: unshare -rn python3 run_zald.py ...)
# Local play and online rooms with several phones, on one PC:  run_zald.py <t_zald> <case> [java classes dir]
#   raid: 4 players, a fifth refused, traffic; loss: the same with 5 % of the packets and every node list lost; killed: an app killed without a word, its place taken again;
#   hostgone: the host's app killed; room: 4 players who reach each other only through a room server (ws_room_server.py + OnlineBridge.java), one connection cut and back
#   frag: 7 players' large messages at one moment; ghost: a player's "I left" lost while it goes on searching; rehost: the host's "closed" lost and a new network opened; late: the answer to a join comes after the player gave up;
#   slow: a join over a very slow connection; roomcut: 10 s without a network; roomhang: a connection that goes silent without closing; roomlag: a connection that stalls for 3 s
import json, os, re, subprocess, sys, time, urllib.request, random, threading
exe, case = os.path.abspath(sys.argv[1]), sys.argv[2]; here = os.path.dirname(os.path.abspath(__file__)); procs = []; fails = 0
def check(what, ok):
    global fails; print(('ok    ' if ok else 'FAIL  ') + what, flush=True); fails += not ok
other = os.environ.get('T_OTHER', '').split()   # "<t_zald> <classes dir>" of another version of the app: Ben and Dee run that one (versions meet in one room)
if other: other = [os.path.abspath(x) for x in other]
def old(n): return bool(other) and n in ('Ben', 'Dee')
class Phone:
    def __init__(self, name, ns=(), **env):
        self.name = name; self.p = subprocess.Popen([*ns, other[0] if old(name) else exe, name], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=open(f'zald-{case}-{name}.log', 'w'), text=True, env={**os.environ, 'DM_LDN_LOOPBACK': '1', **env}); procs.append(self.p)
    def __call__(self, c):
        self.p.stdin.write(c + '\n'); self.p.stdin.flush()
        while True:
            l = self.p.stdout.readline().strip()
            if not l.startswith('BAD'): return l
            check(f'{self.name}: {l}', False)
    def stat(self):
        d = dict(x.split('=') for x in self('stat').split()); g = [tuple(map(int, x.split('/'))) for x in d.pop('got').split(',') if x]; d = {k: int(v) for k, v in d.items()}; d['got'] = g; return d
    def join(self, tries=8):
        for _ in range(tries):
            if int(self('scan')) > 0: return int(self('join'))
        return -1
def wait(f, t):
    e = time.time() + t
    while time.time() < e:
        if f(): return True
        time.sleep(0.2)
    return False
def full(ps, n): return all(p.stat()['players'] == n for p in ps)
def traffic(ps, secs, least, large=None):   # every player hears every other one, small and large datagrams alike
    a = [p.stat() for p in ps]; time.sleep(secs); b = [p.stat() for p in ps]; worst = 1.0; big = 1.0
    for x, y in zip(a, b):
        for z in b:
            k = z['node']
            if k == y['node']: continue
            worst = min(worst, (y['got'][k][0] - x['got'][k][0]) / (secs * 60 * 14 / 15)); big = min(big, (y['got'][k][1] - x['got'][k][1]) / (secs * 4))
    check(f'everyone hears everyone ({worst:.0%} of the small, {big:.0%} of the large datagrams at worst)', worst >= least and big >= (least - 0.1 if large is None else large))
def lobby(names, env={}, henv={}):
    ps = [Phone(names[0], **env, **henv)] + [Phone(n, **env) for n in names[1:]]; return ps
def fill(ps):
    check('everyone starts local play', all(p('init') == '0' for p in ps)); check('the host opens a raid for 4', ps[0]('host') == '0')
    for p in ps[1:]: check(f'{p.name} joins', p.join() == 0)
    check('everyone sees all 4 players', wait(lambda: full(ps, 4), 5)); [p('play') for p in ps]
try:
    if case in ('raid', 'loss'):
        l = case == 'loss'; ps = lobby(['Ana', 'Ben', 'Cho', 'Dee'], {'T_LOSS': '5'} if l else {}, {'T_NONETINFO': '1'} if l else {}); fill(ps); traffic(ps, 5, 0.75 if l else 0.90, 0.45 if l else None)   # (5 % lost on each of 2 hops: 90 % of the small ones, 81 % of the large (2 pieces), of which 20 are sent)
        if not l:
            x = Phone('Eve'); x('init'); check('a fifth player is refused', x.join() != 0)
            ps[3]('leave'); check('one leaves: 3 left everywhere', wait(lambda: full(ps[:3], 3), 3)); check('the fifth takes the place', x.join() == 0 and wait(lambda: full(ps[:3] + [x], 4), 3))
    elif case == 'killed':
        ps = lobby(['Ana', 'Ben', 'Cho', 'Dee']); fill(ps); time.sleep(2.5); ps[2].p.kill(); t = time.time(); live = [ps[0], ps[1], ps[3]]
        check('a killed app is noticed', wait(lambda: full(live, 3), 9)); print(f'      after {time.time() - t:.1f} s')
        x = Phone('Eve'); x('init'); check('its place is free again', x.join() == 0 and wait(lambda: full(live + [x], 4), 3)); time.sleep(7); check('nobody else was dropped', full(live + [x], 4))
    elif case == 'together':   # the menu's Play together page: who plays, whose mods, a game seen from outside, a player removed
        rows = lambda p, k: [x.split(',') for x in p('room').split(';') if x.startswith(k + ',')]
        ps = lobby(['Ana', 'Ben', 'Cho', 'Dee']); check('nothing told before local play runs', ps[0]('room') == ''); [p('mods ' + m) for p, m in zip(ps, ('0', 'ab', '0', '0'))]; fill(ps); time.sleep(2.5)
        r = rows(ps[0], 'node'); check(f'the host sees everyone and their mods {r}', [x[4] for x in r] == ['Ana', 'Ben', 'Cho', 'Dee'] and [int(x[3], 16) for x in r] == [0, 0xab, 0, 0] and [x[2] for x in r] == ['1', '0', '0', '0'])
        r = rows(ps[1], 'node'); check(f'a member sees the host\'s {r}', r[0][3] == '0' * 16 and int(r[1][3], 16) == 0xab and r[2][3] == '-' and rows(ps[1], 'role') == [['role', 'member']])
        x = Phone('Eve'); x('init'); x('scan'); r = rows(x, 'near'); check(f'from outside: the game and its players {r}', [y[1:] for y in r] == [['4', '4', '0', 'Ana']]); check('one\'s own is not among the games around', not rows(ps[0], 'near') and not rows(ps[1], 'near'))
        check('a member can remove nobody, nor the host itself', ps[1]('kick 2') == '0' and ps[0]('kick 0') == '0'); check('the host removes one', ps[0]('kick 2') == '1')
        check('3 left everywhere, the removed one out', wait(lambda: full([ps[0], ps[1], ps[3]], 3) and ps[2].stat()['players'] == 0, 3)); ps[2]('leave'); ps[2]('init')
        check('it can\'t come straight back', ps[2].join(3) != 0); check('another player can', x.join() == 0 and wait(lambda: full([ps[0], ps[1], ps[3], x], 4), 3))
    elif case == 'hostgone':
        ps = lobby(['Ana', 'Ben', 'Cho', 'Dee']); fill(ps); time.sleep(1); ps[0].p.kill()
        check('the host killed: every station loses the network (signal lost)', wait(lambda: all(p.stat()['state'] == 4 and p.stat()['reason'] == 6 for p in ps[1:]), 9))
    elif case == 'frag':
        n = Phone('Ana')('frag'); check(f'large messages of 7 players at once all come out whole ({n} of 350)', n == '350')
    elif case == 'ghost':
        ps = lobby(['Ana', 'Ben', 'Cho', 'Dee']); fill(ps); time.sleep(2); ps[3]('lose 6'); ps[3]('disc'); stop = time.time() + 10; ok = False
        while time.time() < stop and not ok: ps[3]('scan'); ok = full(ps[:3], 3)
        check('gone without a word, still searching: its place is freed', ok); ps[3]('lose 0'); check('and it can come back', ps[3].join() == 0 and wait(lambda: full(ps, 4), 3))
    elif case in ('rehost', 'rehost1'):   # (rehost: every "closed" is lost; rehost1: only the first ones)
        ps = lobby(['Ana', 'Ben', 'Cho', 'Dee']); fill(ps); time.sleep(1); ps[0]('lose 7'); ps[0]('close'); check('the host opens another raid', ps[0]('host') == '0')
        if case == 'rehost1': ps[0]('lose 0')
        check('nobody stays in the old one', wait(lambda: all(p.stat()['state'] == 4 for p in ps[1:]), 8)); ps[0]('lose 0'); check('they join the new one', all(p.join() == 0 for p in ps[1:]) and wait(lambda: full(ps, 4), 3))
    elif case == 'late':
        ps = lobby(['Ana', 'Ben']); [p('init') for p in ps]; ps[0]('host'); check('found', wait(lambda: int(ps[1]('scan')) > 0, 5)); ps[0]('delay 4000'); check('no answer in time: the join fails', ps[1]('join') != '0'); time.sleep(4.5); ps[0]('delay 0')
        check('no empty seat stays behind', wait(lambda: full(ps[:1], 1), 4)); check('a new try works', ps[1].join() == 0 and wait(lambda: full(ps, 2), 3))
    elif case == 'slow':
        ps = lobby(['Ana', 'Ben']); [p('init') for p in ps]; ps[0]('host'); wait(lambda: int(ps[1]('scan')) > 0, 5); [p('delay 700') for p in ps]; a = ps[0].stat()['ev']; check('joins', ps[1]('join') == '0'); time.sleep(3)
        check(f"the host's game hears of it once ({ps[0].stat()['ev'] - a} times)", ps[0].stat()['ev'] - a == 1); check('both see 2 players', full(ps, 2)); time.sleep(4); check('and still do', full(ps, 2))
    elif case.startswith('room'):   # (roomquit: only the leaving at the end; roomports: each phone has few free ports, local play's own among them; roomidle: leaving a room where nothing has happened for a while)
        port = 21000 + random.randrange(2000); srv = f'http://127.0.0.1:{port}'; s = subprocess.Popen([sys.executable, here + '/../../server/ws_room_server.py', str(port)], stdout=subprocess.DEVNULL); procs.append(s); time.sleep(1.5)
        code = json.loads(urllib.request.urlopen(urllib.request.Request(srv + '/rooms', data=json.dumps({'name': 'Raid', 'game': 'galar', 'version': '1.3.2', 'public': True}).encode(), method='POST')).read())['code']
        import socket
        cut = {'socks': [], 'on': False, 'hold': None}   # one player's way to the server: cut for a while
        lp = socket.socket(); lp.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 8192); lp.bind(('0.0.0.0', 0)); lp.listen()   # (little room on the way: a stalled phone keeps what it could not send)
        def pump(a, b):
            try:
                while (d := a.recv(4096)):
                    while cut['hold'] and a in cut['hold']: time.sleep(0.02)
                    b.sendall(d)
                while cut['hold'] and a in cut['hold']: time.sleep(0.02)
            except OSError: pass
            for q in (a, b):
                try: q.shutdown(2)
                except OSError: pass
        def proxy():
            while True:
                a, _ = lp.accept()
                if cut['on']: a.close(); continue
                b = socket.create_connection(('127.0.0.1', port)); cut['socks'] += [a, b]; [threading.Thread(target=pump, args=x, daemon=True).start() for x in ((a, b), (b, a))]
        threading.Thread(target=proxy, daemon=True).start()
        # each phone in a network namespace of its own, linked to the server's only: no phone reaches another one, and each has its own loopback, as real ones
        ps = []; bs = []; gate = {}
        for i, n in enumerate(['Ana', 'Ben', 'Cho', 'Dee'], 1):
            h = subprocess.Popen(['unshare', '-n', 'sleep', '600']); procs.append(h); time.sleep(0.4); ns = ['nsenter', '-t', str(h.pid), '-n']
            sh = lambda *c: subprocess.run(c, check=True)
            sh('ip', 'link', 'add', f'v{i}', 'type', 'veth', 'peer', 'name', 'eth0', 'netns', str(h.pid)); sh('ip', 'addr', 'add', f'10.9.{i}.1/24', 'dev', f'v{i}'); sh('ip', 'link', 'set', f'v{i}', 'up')
            sh(*ns, 'ip', 'addr', 'add', f'10.9.{i}.2/24', 'dev', 'eth0'); sh(*ns, 'ip', 'link', 'set', 'eth0', 'up'); sh(*ns, 'ip', 'link', 'set', 'lo', 'up')
            if case == 'roomports': sh(*ns, 'sh', '-c', 'echo 47806 47830 > /proc/sys/net/ipv4/ip_local_port_range')
            p = Phone(n, ns); p.ns = ns; gate[n] = f'10.9.{i}.1'; ps.append(p)
        for p in ps:
            u = f'http://{gate[p.name]}:{port if p.name != "Cho" else lp.getsockname()[1]}'
            b = subprocess.Popen([*p.ns, os.environ.get('JAVA', 'java'), '-Xmx64m', '-cp', other[1] if old(p.name) else sys.argv[3], 'com.nxnative.ZaldRoom', u, code, p.name], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=open(f'zald-room-bridge-{p.name}.log', 'w'), text=True); procs.append(b); bs.append(b)
        def ask(b): b.stdin.write('s'); b.stdin.flush(); return b.stdout.readline().strip()
        for p, b in zip(ps, bs): p.bp = b.stdout.readline().split()[1]
        check('everyone is in the room', wait(lambda: all(ask(b) == 'IN_ROOM 4' for b in bs), 12))
        if case == 'roomidle':
            # (the server's answers to it on their way for a while, as over the internet)
            time.sleep(11); cut['hold'] = cut['socks'][1::2]; bs[2].stdin.write('q'); bs[2].stdin.flush(); check('one leaves a quiet room: gone at once, not "connection lost"', wait(lambda: all(ask(b) == 'IN_ROOM 3' for b in (bs[0], bs[1], bs[3])), 2)); time.sleep(0.5); check('its goodbye was not cut short', 'connecting again' not in open(f'zald-room-bridge-{ps[2].name}.log').read()); raise SystemExit
        early = [p.name for p in ps if not old(p.name) and 'closed by the server' in open(f'zald-room-bridge-{p.name}.log').read()]; check(f'at the first try {early or ""}', not early)
        check('local play alone finds nobody', ps[1]('init') == '0' and ps[1]('scan') == '0'); [p('peers 127.0.0.1:' + p.bp) for p in ps]   # (the server set while playing)
        fill(ps); traffic(ps, 6, 0.85)
        bs[0].stdin.write('m'); bs[0].stdin.flush(); time.sleep(1); ask2 = lambda b: (b.stdin.write('t'), b.stdin.flush(), b.stdout.readline().strip())[2]; g = [ask2(b) for b in bs]
        check(f'a message reaches everyone, its sender too {g[1]}', all(x == 'Ana: Raid "open"! \u30ec' for x in g))
        def shut():
            for q in cut['socks']:
                try: q.shutdown(2)
                except OSError: pass
        if case in ('roomquit', 'roomports'): pass
        elif case == 'roomlag':
            a = [p.stat() for p in ps]; cut['hold'] = list(cut['socks']); time.sleep(3); cut['hold'] = None; t = time.time(); time.sleep(3); b = [p.stat() for p in ps]; old = sum(y['old'] - x['old'] for x, y, p in zip(a, b, ps) if p.name != 'Cho')   # (what the others get from it; what reaches the stalled phone late is kept: it is there already)
            check(f'a 3 s stall: little of the old traffic still comes ({old} datagrams over 1 s old)', old < 250); check('still in the raid', full(ps, 4)); traffic(ps, 4, 0.85); check(f"and nothing lags behind ({max(p.stat()['lat'] for p in ps)} ms at worst)", True)
        elif case == 'roomhang':
            cut['hold'] = list(cut['socks']); was = len(cut['socks']); t = time.time(); time.sleep(3); ok = wait(lambda: ask(bs[2]) == 'IN_ROOM 4' and len(cut['socks']) > was, 30); check(f'a silent connection is replaced ({time.time() - t:.1f} s)', ok and time.time() - t < 12); time.sleep(1); check('and still in the raid', full(ps, 4)); traffic(ps, 4, 0.85)
        else:
            s = 10 if case == 'roomcut' else 6; cut['on'] = True; shut(); time.sleep(s); cut['on'] = False; t = time.time()
            ok = wait(lambda: ask(bs[2]) == 'IN_ROOM 4', 12); check(f'a {s} s cut: back in the room ({time.time() - t:.1f} s after the network)', ok and time.time() - t < 3); time.sleep(1); check('and still in the raid', full(ps, 4)); traffic(ps, 4, 0.85)
        bs[3].stdin.write('q'); bs[3].stdin.flush(); check('one quits: the others hear it at once', wait(lambda: full(ps[:3], 3), 3))
except SystemExit: pass
finally:
    for p in procs: p.kill()
print(f'{case}: ' + ('all passed' if not fails else f'{fails} FAILED')); sys.exit(1 if fails else 0)
