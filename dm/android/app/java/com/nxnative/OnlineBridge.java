// Online play: a room on a relay server (dm/server/cloudflare/worker.js, free on Cloudflare, or dm/server/ws_room_server.py on any PC) made into a local network for the
// game's local play (hle_zald.c), so link battles, trades and raids run with players anywhere as with phones in range. hle_zald.c is unchanged: it already announces
// to the friends' addresses in DM_LDN_PEERS, and it knows each player by the UDP address its packets come from. So this bridge gives it, on the phone's loopback:
//   · one "main" UDP socket, whose address goes into DM_LDN_PEERS before the engine starts (GameActivity): what local play sends there (its announcements, its scans)
//     goes to everyone in the room
//   · one UDP socket per other player in the room: what player P sends arrives from P's socket, so P has an address of its own; what local play answers to that
//     socket goes to P alone
// Each datagram crosses the server as one binary WebSocket message (u32 peer id + the datagram, the server's protocol: worker.js). Room events come as JSON text.
// The WebSocket is RFC 6455 by hand on a plain or TLS socket (no library); a dropped connection comes back with backoff and the same session id, which keeps this
// player's place in the room for 30 s (the others' games never notice a short drop). When a player leaves for good, the bridge tells local play at once, as that
// player's game would have (TP_LEAVE from a member, TP_CLOSE from a host), so a session ends cleanly instead of waiting for a timeout.
// Nothing of Android here (the menu and GameActivity hold the Android side): the PC test runs this class on a desktop JVM.
package com.nxnative;

import java.io.BufferedInputStream;
import java.io.ByteArrayOutputStream;
import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.nio.ByteBuffer;
import java.nio.channels.DatagramChannel;
import java.nio.channels.SelectionKey;
import java.nio.channels.Selector;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.SecureRandom;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Base64;
import java.util.HashMap;
import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.TreeMap;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.concurrent.locks.LockSupport;
import javax.net.ssl.SSLParameters;
import javax.net.ssl.SSLSocket;
import javax.net.ssl.SSLSocketFactory;

final class OnlineBridge {
    // the project's room server (dm/server/cloudflare, deployed 12-17): offered in the menu's server field, used only once the player saves it
    static final String OFFICIAL = "nx-online.galar-native.workers.dev";
    static final int ZALD_PORT = 47810, ZALD_PORTS = 8, ALL = 0xFFFFFFFF;   // hle_zald.c TP_PORT (its first free one of 8)
    static final int TP_ADV = 1, TP_CONNECT = 2, TP_ACCEPT = 3, TP_LEAVE = 6, TP_CLOSE = 7, TP_DATA = 8, TP_PROBE = 9, TP_FRAG = 10, TP_ALIVE = 11;   // hle_zald.c's packet types
    static final int GRACE_MS = 30000;   // the server keeps a dropped player's place this long (worker.js GRACE_MS)
    static final int STALE_MS = 400;   // game data that waited longer than this for a stalled network is not sent any more: the game has sent newer by then
    // in a session with others a ping goes out 4 times a second (one at a time). Its answer overdue (STALL_MS, or 3 times the usual): the network stalls, and game data is held
    //   back until it moves again, or everything said meanwhile would arrive late in one burst. Nothing at all from the server for PLAY_DEAD_MS: a new connection
    //   (local play gives a silent phone 15 s, hle_zald.c ROOM_TIMEOUT_MS)
    static final int PLAY_PING_MS = 250, STALL_MS = 600, PLAY_DEAD_MS = 6000;
    enum State { OFF, CONNECTING, IN_ROOM, RETRYING, REFUSED }
    static final class Member { int id; String name = "", version = ""; boolean away; }
    static final class Room { String code = "", name = "", game = "", version = ""; int players, max = 8; long created; boolean password; }

    static volatile Runnable listener;   // the menu, told when the state or the room changes (any thread)
    // the room's messages (the server passes them on, our own too): the last 40, and whoever shows them as they come (name, text; text null: that player joined)
    static final class Said { int id; String name, text; }
    private final java.util.ArrayDeque<Said> talk = new java.util.ArrayDeque<>();
    static volatile java.util.function.BiConsumer<String, String> onSaid = (n, t) -> { };
    List<Said> said() { synchronized (talk) { return new ArrayList<>(talk); } }
    boolean say(String text) { Conn c = conn; text = text.trim(); if (c == null || state != State.IN_ROOM || text.isEmpty()) return false; c.text("{\"t\":\"chat\",\"text\":" + q(text.length() > 200 ? text.substring(0, 200) : text) + "}"); return true; }
    static volatile java.util.function.Consumer<Boolean> inRoom = b -> { };   // told when a room is wanted (joined) or left: the engine's Auto local play
    static volatile java.util.function.Consumer<String> log = s -> System.err.println("[online] " + s);
    private static OnlineBridge one;
    static synchronized OnlineBridge get() { if (one == null) one = new OnlineBridge(); return one; }

    // ---------- what the menu shows ----------
    private volatile State state = State.OFF; private volatile String error = "";
    private volatile Room room; private volatile int myId; private final Map<Integer, Member> roster = new TreeMap<>();
    State state() { return state; }
    String error() { return error; }   // REFUSED: the server's code (full, password, game, gone); RETRYING: why the last try failed
    Room room() { return room; }
    int myId() { return myId; }
    String code() { Session s = session; return s == null ? "" : s.code; }
    List<Member> members() { synchronized (roster) { return new ArrayList<>(roster.values()); } }
    private void changed() { Runnable l = listener; if (l != null) try { l.run(); } catch (RuntimeException e) { } }
    private void set(State s, String why) { if (state != s || !why.equals(error)) { state = s; error = why; changed(); } }

    // ---------- the loopback side: hle_zald.c's view of the room ----------
    private static final InetAddress LO = InetAddress.getLoopbackAddress();
    private Selector sel; private DatagramChannel main; private int mainPort = -1; private volatile int zaldPort;   // (local play's own port, learnt from its packets)
    private final ConcurrentLinkedQueue<Runnable> todo = new ConcurrentLinkedQueue<>(); private final java.util.concurrent.atomic.AtomicInteger waiting = new java.util.concurrent.atomic.AtomicInteger();   // waiting: datagrams of the room in it
    private static final class Peer { int id, zaldId, ourNode; boolean ourHost; long probeAt; byte[] lastWord; DatagramChannel ch; }   // lastWord: its TP_LEAVE / TP_CLOSE said while the connection was down
    private final Map<Integer, Peer> peers = new HashMap<>();   // (the pump thread's only)
    private final Map<Integer, long[]> advSent = new HashMap<>();   // destination → {hash, time} of the last announcement passed on
    private long sent, got, dropped, lastStat, statAt, lostAt;

    private static boolean zaldPort(int p) { return p >= ZALD_PORT && p < ZALD_PORT + ZALD_PORTS; }
    // A loopback socket on any free port but local play's own eight: on one of those it would hear what is meant for local play, and pass other players' packets on as ours
    private static DatagramChannel socket() throws IOException {
        List<DatagramChannel> no = new ArrayList<>();
        try { for (;;) { DatagramChannel c = DatagramChannel.open(); c.bind(new InetSocketAddress(LO, 0)); if (!zaldPort(((InetSocketAddress) c.getLocalAddress()).getPort())) { c.configureBlocking(false); return c; } no.add(c); } }   // (at most 8)
        finally { for (DatagramChannel c : no) c.close(); }
    }
    // The main socket and its thread, once per process (before the engine starts: its port goes into DM_LDN_PEERS). Returns the port, -1 when it could not
    synchronized int start() {
        if (mainPort > 0) return mainPort;
        try {
            sel = Selector.open(); main = socket(); main.register(sel, SelectionKey.OP_READ, null);
            mainPort = ((InetSocketAddress) main.getLocalAddress()).getPort();
            Thread t = new Thread(this::pump, "online-udp"); t.setDaemon(true); t.start();
            log.accept("ready: local play's room address 127.0.0.1:" + mainPort);
        } catch (IOException e) { log.accept("no loopback socket: " + e); return -1; }
        return mainPort;
    }
    int port() { return mainPort; }   // (-1: not started this run, so local play doesn't announce to it: a server set now applies from the next start)
    // the app closing (Quit, Restart): "bye" sent, so the others see this player leave at once rather than after the server's grace
    static void quit() { OnlineBridge b; synchronized (OnlineBridge.class) { b = one; } if (b == null || b.session == null) return; b.leave(); try { Thread.sleep(200); } catch (InterruptedException e) { } }
    // the phone's network changed (GameActivity): a retry waiting goes at once, and a connection that looks alive has to prove it
    static void networkChanged() { OnlineBridge b; synchronized (OnlineBridge.class) { b = one; } if (b == null || b.session == null) return; b.checkAt = System.currentTimeMillis(); LockSupport.unpark(b.runner); b.post(() -> { }); }
    private volatile long checkAt; private volatile int rtt = -1; private volatile Thread runner;
    int rtt() { return state == State.IN_ROOM ? rtt : -1; }   // the way to the server and back in ms, -1 not known yet
    private boolean playing() { for (Peer p : peers.values()) if (p.ourHost || p.ourNode > 0) return true; return false; }   // (the pump thread's: in a session with someone of the room)
    private void ping(Conn c, long now) { c.pingAt = now; c.text("{\"t\":\"ping\"}"); }   // (worker.js answers it without waking the room)
    private void post(Runnable r) { todo.add(r); Selector s = sel; if (s != null) s.wakeup(); }
    private void pump() {
        ByteBuffer buf = ByteBuffer.allocate(2048); long lastPing = 0; boolean live = false;
        for (;;) {
            try {
                sel.select(live ? 100 : 250);
                for (Runnable r; (r = todo.poll()) != null; ) r.run();
                for (Iterator<SelectionKey> it = sel.selectedKeys().iterator(); it.hasNext(); ) {
                    SelectionKey k = it.next(); it.remove(); if (!k.isValid()) continue;
                    DatagramChannel ch = (DatagramChannel) k.channel();
                    for (int n = 0; n < 64; n++) {   // (each socket drained, a few at a time)
                        buf.clear(); InetSocketAddress from = (InetSocketAddress) ch.receive(buf); if (from == null) break;
                        if (!from.getAddress().isLoopbackAddress() || !zaldPort(from.getPort())) continue;   // (local play's own packets only)
                        byte[] d = Arrays.copyOf(buf.array(), buf.position()); if (!zald(d)) continue;
                        zaldPort = from.getPort();
                        outgoing((Peer) k.attachment(), d);
                    }
                }
                long now = System.currentTimeMillis(); Conn c = conn;
                live = c != null && playing();
                if (c != null && session != null) {   // (left: the connection only still carries the "bye")
                    long quiet = now - c.lastRx, ck = checkAt;
                    if (ck != 0 && state == State.IN_ROOM) { checkAt = 0; c.checked = now; lastPing = now; ping(c, now); }
                    else if (live && state == State.IN_ROOM ? c.pingAt == 0 && now - lastPing >= PLAY_PING_MS : now - lastPing >= 15000) { lastPing = now; ping(c, now); }
                    int most = state != State.IN_ROOM ? 10000 : live ? PLAY_DEAD_MS : 45000;   // (not in the room yet: its welcome is due)
                    boolean unproven = c.checked != 0 && c.lastRx < c.checked && now - c.checked > 3000;
                    if (quiet > most || unproven) { log.accept("the server has said nothing for " + quiet + " ms" + (unproven ? " since the network changed" : "") + ": connecting again"); c.close(); }
                }
                State st = state;   // (read once: a reconnection that finishes between two reads looked like a lost room, and dropped everyone in the raid)
                if (st != State.IN_ROOM && !peers.isEmpty() && (st != State.RETRYING || now - lostAt > GRACE_MS)) dropAll();   // (our place in the room is gone)
                if (now - statAt >= 30000 && sent + got != lastStat) { statAt = now; lastStat = sent + got; log.accept("datagrams: sent " + sent + ", got " + got + ", dropped " + dropped); }
            } catch (IOException | RuntimeException e) { log.accept("loopback: " + e); try { Thread.sleep(100); } catch (InterruptedException ie) { return; } }
        }
    }
    private static boolean zald(byte[] d) { return d.length >= 12 && d.length <= 1600 && d[0] == 'Z' && d[1] == 'A' && d[2] == 'L' && d[3] == 'D'; }   // (magic 0x444C415A, little-endian)
    private static int u32le(byte[] d, int o) { return (d[o] & 0xFF) | (d[o + 1] & 0xFF) << 8 | (d[o + 2] & 0xFF) << 16 | (d[o + 3] & 0xFF) << 24; }
    // local play → the room: to the socket of P, to P; to the main socket, to everyone
    private void outgoing(Peer p, byte[] d) {
        int type = d[8] & 0xFF, to = p == null ? ALL : p.id; long now = System.currentTimeMillis();
        if (p != null && type == TP_ACCEPT) p.ourNode = d[9] & 0xFF;   // (P joined the network we host, as this node)
        if (p != null && type == TP_CLOSE) p.ourNode = 0;
        if (p != null && type == TP_LEAVE) p.ourHost = false;
        if (p != null && (type == TP_LEAVE || type == TP_CLOSE)) p.lastWord = state == State.IN_ROOM ? null : d;   // (said when the connection is back: resumed())
        else if (p != null && type == TP_CONNECT) p.lastWord = null;
        // a host announces 5 times a second, to everyone and to each member: the same announcement again within a second is not passed on (a scan keeps what it
        //   heard for 1.5 s, a member waits 5 s before the host counts as lost), except as the answer to a scan (TP_PROBE) just heard from that player
        if (type == TP_ADV) {
            long h = Arrays.hashCode(d); long[] last = advSent.get(to);
            boolean asked = p != null && now - p.probeAt < 1000; long[] all = p == null ? null : advSent.get(ALL);
            if (!asked && (last != null && last[0] == h && now - last[1] < 1000 || all != null && all[0] == h && now - all[1] < 1500)) return;   // (the one for everyone reached P too)
            advSent.put(to, new long[] { h, now });
        }
        Conn c = conn;
        if (c == null || state != State.IN_ROOM || !c.binary(to, d, type == TP_DATA || type == TP_FRAG || type == TP_ADV || type == TP_PROBE || type == TP_ALIVE)) { dropped++; return; }
        sent++;
    }
    // the room → local play, from the sender's own socket
    private void incoming(int from, byte[] d) {
        if (!zald(d) || from == myId) return;
        synchronized (roster) { if (!roster.containsKey(from)) return; }   // (nobody of this room: no socket for them)
        Peer p = peers.get(from);
        if (p == null) {
            p = new Peer(); p.id = from;
            try { p.ch = socket(); p.ch.register(sel, SelectionKey.OP_READ, p); }
            catch (IOException e) { log.accept("no socket for player " + from + ": " + e); return; }
            peers.put(from, p);
        }
        int type = d[8] & 0xFF; p.zaldId = u32le(d, 4);
        if (type == TP_ACCEPT) p.ourHost = true;   // (we joined P's network)
        if (type == TP_CLOSE) p.ourHost = false;
        if (type == TP_LEAVE && p.ourNode == (d[9] & 0xFF)) p.ourNode = 0;
        if (type == TP_PROBE) p.probeAt = System.currentTimeMillis();
        got++; toLocal(p, d);
    }
    private void toLocal(Peer p, byte[] d) {
        int zp = zaldPort;
        try { for (int i = 0; i < (zp > 0 ? 1 : ZALD_PORTS); i++) p.ch.send(ByteBuffer.wrap(d), new InetSocketAddress(LO, zp > 0 ? zp : ZALD_PORT + i)); }   // (its port not known yet: all 8)
        catch (IOException e) { dropped++; }
    }
    // P is gone: local play hears it as P's game would have said it (the host closing its network, a member leaving), then P's socket closes
    private void drop(int id) {
        Peer p = peers.remove(id); if (p == null) return;
        if (p.zaldId != 0 && p.ourNode >= 1) { toLocal(p, header(p.zaldId, TP_LEAVE, p.ourNode)); log.accept("player " + id + " is gone: local play told it left our network (node " + p.ourNode + ")"); }
        if (p.zaldId != 0 && p.ourHost) { toLocal(p, header(p.zaldId, TP_CLOSE, 0)); log.accept("player " + id + " is gone: local play told its network closed"); }
        advSent.remove(id);
        try { p.ch.close(); } catch (IOException e) { }
    }
    // back in the room after a short drop: "I left" / "closed" said meanwhile go out now; the announcements start afresh
    private void resumed() {
        advSent.clear(); Conn c = conn; if (c == null) return;
        for (Peer p : peers.values()) if (p.lastWord != null) { c.binary(p.id, p.lastWord, false); p.lastWord = null; }
    }
    private void dropAll() { for (Integer id : new ArrayList<>(peers.keySet())) drop(id); }
    private static byte[] header(int from, int type, int node) {
        return new byte[] { 'Z', 'A', 'L', 'D', (byte) from, (byte) (from >> 8), (byte) (from >> 16), (byte) (from >> 24), (byte) type, (byte) node, 0, 0 };
    }

    // ---------- the room: one session, connected again and again until left ----------
    private static final class Session { String server, code, password, name, game, version, sid; boolean welcomed; }
    private volatile Session session; private volatile Conn conn;
    // Joins a room (leaving the one before): the menu, or GameActivity at start with the room saved last time
    void join(String server, String code, String password, String name, String game, String version) {
        leave(); rtt = -1;
        Session s = new Session(); s.server = server; s.code = code.trim().toUpperCase(Locale.ROOT); s.password = password; s.name = name; s.game = game; s.version = version;
        byte[] r = new byte[8]; new SecureRandom().nextBytes(r); StringBuilder sid = new StringBuilder(); for (byte b : r) sid.append(String.format("%02x", b)); s.sid = sid.toString();
        synchronized (talk) { talk.clear(); } synchronized (here) { session = s; } inRoom.accept(true); set(State.CONNECTING, "");
        Thread t = new Thread(() -> run(s), "online-ws"); t.setDaemon(true); runner = t; t.start();
    }
    private final Object here = new Object();   // held while a welcome makes the room ours or a leave takes it away: never both halves mixed
    void leave() {
        Session s; synchronized (here) { s = session; session = null; room = null; myId = 0; state = State.OFF; } Conn c = conn; LockSupport.unpark(runner);
        if (c != null) { c.text("{\"t\":\"bye\"}"); c.closeSoon(); }
        if (s != null) log.accept("left room " + s.code + " (datagrams: sent " + sent + ", got " + got + ", dropped " + dropped + ")");
        synchronized (roster) { roster.clear(); } inRoom.accept(false);
        post(this::dropAll); error = ""; changed();
    }
    private void run(Session s) {
        int backoff = 250;   // (within the grace never more than 1.5 s between two tries: a raid waits 15 s for this phone)
        while (session == s) {
            Conn c = null;
            try {
                boolean hurry = s.welcomed && System.currentTimeMillis() - lostAt < GRACE_MS;
                c = Conn.open(Url.parse(s.server), "/room/" + s.code, hurry ? 4000 : 8000); c.owner = this;
                if (session != s) break;
                c.text("{\"t\":\"hello\",\"v\":1,\"name\":" + q(s.name) + ",\"game\":" + q(s.game) + ",\"version\":" + q(s.version) + ",\"password\":" + q(s.password) + ",\"sid\":" + q(s.sid) + "}"); synchronized (here) { if (session != s) break; conn = c; }   // (only now: the pump's keep-alive ahead of the hello made the PC server hang up)
                for (;;) {
                    Conn.Msg m = c.read();
                    if (session != s) break;
                    if (m.op == 2) { if (m.data.length >= 16) { int from = ByteBuffer.wrap(m.data).getInt(); byte[] d = Arrays.copyOfRange(m.data, 4, m.data.length); if (waiting.get() < 4096) { waiting.incrementAndGet(); post(() -> { waiting.decrementAndGet(); incoming(from, d); }); } } continue; }   // (more than local play takes: dropped, as on a busy network)
                    String err = event(s, new String(m.data, StandardCharsets.UTF_8));
                    if (err != null) { log.accept("refused by room " + s.code + ": " + err); synchronized (here) { if (session == s) { session = null; inRoom.accept(false); set(State.REFUSED, err); } } return; }
                    if (state == State.IN_ROOM) backoff = 250;
                }
            } catch (Conn.Refused e) {   // (no such room: the server said 404)
                log.accept("room " + s.code + ": " + e.getMessage()); synchronized (here) { if (session == s) { session = null; inRoom.accept(false); set(State.REFUSED, "gone"); } } return;
            } catch (IOException | RuntimeException e) {
                if (session == s) log.accept("connection: " + e);
            } finally { if (c != null) { if (session != s) c.closeSoon(); else c.close(); synchronized (here) { if (conn == c) conn = null; } } }   // (left: the "bye" is still on its way out, the others wait 15 s for us without it)
               // (a session joined meanwhile has its own)
            if (session != s) break;
            if (state == State.IN_ROOM) lostAt = System.currentTimeMillis();
            synchronized (here) { if (session != s) break; state = State.RETRYING; error = s.welcomed ? "lost" : "unreachable"; } changed();
            boolean hurry = s.welcomed && System.currentTimeMillis() - lostAt < GRACE_MS; long until = System.currentTimeMillis() + backoff;
            for (long w; session == s && (w = until - System.currentTimeMillis()) > 0; ) { LockSupport.parkNanos(this, w * 1000000L); if (checkAt != 0) { checkAt = 0; backoff = 250; break; } }   // (the network came back: at once)
            backoff = Math.min(backoff * 2, hurry ? 1500 : 30000);
        }
    }
    // a room event; returns the refusal's code when the server turned us away
    private String event(Session s, String text) {
        Map<String, Object> v; try { v = obj(json(text)); } catch (RuntimeException e) { return null; }
        String t = str(v, "t");
        if (t.equals("error")) return str(v, "code").isEmpty() ? "bad" : str(v, "code");
        if (t.equals("welcome")) {
            int id = num(v, "id"); boolean resumed = Boolean.TRUE.equals(v.get("resumed"));
            if (!resumed) post(this::dropAll);   // (a new place in the room: every game we were linked with knows us under another address now)
            java.util.Set<Integer> ids = new java.util.HashSet<>();
            synchronized (roster) { roster.clear(); for (Object o : list(v.get("members"))) { Member mb = member(obj(o)); roster.put(mb.id, mb); ids.add(mb.id); } }
            if (resumed) post(() -> { for (Integer p : new ArrayList<>(peers.keySet())) if (!ids.contains(p)) drop(p); });   // (who left while we were away: their "leave" never reached us)
            synchronized (here) { if (session != s) return null; room = roomOf(obj(v.get("room"))); myId = id; s.welcomed = true; state = State.IN_ROOM; error = ""; }
            post(() -> { if (resumed) resumed(); Conn c = conn; if (c != null) ping(c, System.currentTimeMillis()); });
            log.accept((resumed ? "back in room " : "in room ") + s.code + " as player " + id + ", " + roster.size() + " in it");
            changed();
        } else if (t.equals("join")) {
            Member mb = member(obj(v.get("member"))); synchronized (roster) { roster.put(mb.id, mb); } log.accept("\"" + mb.name + "\" joined"); onSaid.accept(mb.name, null); changed();
        } else if (t.equals("leave")) {
            int id = num(v, "id"); Member mb; synchronized (roster) { mb = roster.remove(id); }
            log.accept((mb != null ? "\"" + mb.name + "\"" : "player " + id) + " left"); post(() -> drop(id)); changed();
        } else if (t.equals("pong")) { Conn c = conn; long p = c == null ? 0 : c.pingAt; if (p != 0) { c.pingAt = 0; int ms = (int) (System.currentTimeMillis() - p); rtt = rtt < 0 ? ms : (rtt * 3 + ms) / 4; if (ms > 1500) log.accept("a stalled connection: " + ms + " ms to the server and back"); }
        } else if (t.equals("chat")) {
            Said m = new Said(); m.id = num(v, "id"); m.name = str(v, "name"); m.text = str(v, "text"); synchronized (talk) { talk.add(m); while (talk.size() > 40) talk.poll(); }
            if (m.id != myId) onSaid.accept(m.name, m.text); changed();
        } else if (t.equals("state")) {
            synchronized (roster) { Member mb = roster.get(num(v, "id")); if (mb != null) mb.away = Boolean.TRUE.equals(v.get("away")); } changed();
        }
        return null;
    }
    private static Member member(Map<String, Object> o) { Member m = new Member(); m.id = num(o, "id"); m.name = str(o, "name"); m.version = str(o, "version"); m.away = Boolean.TRUE.equals(o.get("away")); return m; }
    private static Room roomOf(Map<String, Object> o) {
        Room r = new Room(); r.code = str(o, "code"); r.name = str(o, "name"); r.game = str(o, "game"); r.version = str(o, "version");
        r.players = num(o, "players"); r.max = o.containsKey("max") ? num(o, "max") : 8; Object c = o.get("created"); r.created = c instanceof Double ? ((Double) c).longValue() : 0;
        r.password = Boolean.TRUE.equals(o.get("password")); return r;
    }

    // ---------- the lobby (the menu calls these off the main thread) ----------
    static List<Room> rooms(String server, String family) throws IOException {
        List<Room> out = new ArrayList<>(); for (Object o : list(json(Conn.http(Url.parse(server), "GET", "/rooms?game=" + family, null)))) out.add(roomOf(obj(o))); return out;
    }
    static String create(String server, String name, String family, String version, String password, boolean pub) throws IOException {
        String body = "{\"name\":" + q(name) + ",\"game\":" + q(family) + ",\"version\":" + q(version) + ",\"password\":" + q(password) + ",\"public\":" + pub + "}";
        String code = str(obj(json(Conn.http(Url.parse(server), "POST", "/rooms", body))), "code");
        if (code.isEmpty()) throw new IOException("the server made no room"); return code;
    }
    // the game family a room is for (worker.js lists rooms by it): the games that play together on a Switch share one (Sword and Shield; Scarlet and Violet;
    //   a Switch 2 Edition is the same title, so it shares its Switch 1 game's)
    static String family(String programId) {
        String id = programId.toUpperCase(Locale.ROOT);
        if (id.equals("0100ABF008968000") || id.equals("01008DB008C2C000")) return "galar";
        if (id.equals("0100A3D008C5C000") || id.equals("01008F6008C5E000")) return "paldea";
        if (id.equals("01001F5010DFA000")) return "arceus";
        if (id.equals("0100F43008C44000")) return "lumiose";
        return id.toLowerCase(Locale.ROOT);
    }

    // ---------- the server's address: "https://x.workers.dev", "x.workers.dev" (TLS), "192.168.1.5:8787" or "http://..." (plain) ----------
    static final class Url {
        boolean tls; String host; int port; String base = "";
        static Url parse(String s) throws IOException {
            Url u = new Url(); s = s.trim(); String scheme = null; int i = s.indexOf("://");
            if (i > 0) { scheme = s.substring(0, i).toLowerCase(Locale.ROOT); s = s.substring(i + 3); }
            int sl = s.indexOf('/'); String hp = sl >= 0 ? s.substring(0, sl) : s; if (sl >= 0) u.base = s.substring(sl).replaceAll("/+$", "");
            int c = hp.lastIndexOf(':'); u.host = c > 0 ? hp.substring(0, c) : hp;
            if (u.host.isEmpty()) throw new IOException("no server address");
            boolean local = u.host.matches("[0-9.]+") || u.host.equals("localhost");
            u.tls = scheme != null ? scheme.equals("https") || scheme.equals("wss") : !local && c < 0;   // (a bare name: TLS; an IP address or a port given: a PC on the LAN)
            try { u.port = c > 0 ? Integer.parseInt(hp.substring(c + 1)) : u.tls ? 443 : 80; } catch (NumberFormatException e) { throw new IOException("bad port in " + hp); }
            return u;
        }
        String hostHeader() { return port == (tls ? 443 : 80) ? host : host + ":" + port; }
    }

    // ---------- one connection to the server: an HTTP request, or a WebSocket (RFC 6455, client side) ----------
    static final class Conn implements AutoCloseable {
        static final class Msg { int op; byte[] data; }
        static final class Refused extends IOException { Refused(String m) { super(m); } }
        private static final SecureRandom RND = new SecureRandom();
        final Socket sock; final InputStream in; final OutputStream out; volatile long lastRx = System.currentTimeMillis(), checked, pingAt; volatile OnlineBridge owner;   // pingAt: when the ping not answered yet went out, 0 none
        private boolean stalled(long now) { long p = pingAt; OnlineBridge o = owner; return p != 0 && o != null && now - p > Math.max(STALL_MS, 3L * o.rtt); }
        private static final class Out { byte[] f; long at; boolean stale; }   // stale: worthless once late (game data, announcements); everything else always goes
        private final java.util.ArrayDeque<Out> q = new java.util.ArrayDeque<>(); private volatile boolean dead; private int late;
        private Conn(Socket s) throws IOException { sock = s; in = new BufferedInputStream(s.getInputStream(), 16384); out = s.getOutputStream(); }
        private static Socket socket(Url u, int ms) throws IOException {
            Socket s = new Socket(); s.setSendBufferSize(48 * 1024);   // (small: what the system has taken cannot be called back, and would go out late after a stall)
            s.connect(new InetSocketAddress(u.host, u.port), ms); s.setTcpNoDelay(true); s.setSoTimeout(ms < 8000 ? 6000 : 15000);
            if (!u.tls) return s;
            SSLSocket t = (SSLSocket) ((SSLSocketFactory) SSLSocketFactory.getDefault()).createSocket(s, u.host, u.port, true);   // (the name given: SNI)
            SSLParameters p = t.getSSLParameters(); p.setEndpointIdentificationAlgorithm("HTTPS"); t.setSSLParameters(p);   // (the certificate checked against the name)
            t.startHandshake(); return t;
        }
        private String headers() throws IOException {   // the response's status line and headers, up to the empty line
            ByteArrayOutputStream b = new ByteArrayOutputStream();
            for (int n = 0, c; n < 16384; n++) { if ((c = in.read()) < 0) throw new EOFException("the server closed the connection"); b.write(c);
                byte[] a = b.toByteArray(); int l = a.length; if (l >= 4 && a[l - 4] == '\r' && a[l - 3] == '\n' && a[l - 2] == '\r' && a[l - 1] == '\n') return new String(a, StandardCharsets.ISO_8859_1); }
            throw new IOException("headers too long");
        }
        private static int status(String h) { try { return Integer.parseInt(h.split(" ", 3)[1]); } catch (RuntimeException e) { return 0; } }
        private static String header(String h, String name) {
            for (String l : h.split("\r\n")) { int c = l.indexOf(':'); if (c > 0 && l.substring(0, c).trim().equalsIgnoreCase(name)) return l.substring(c + 1).trim(); } return "";
        }
        static String http(Url u, String method, String path, String body) throws IOException {
            try (Conn c = new Conn(socket(u, 8000))) {
                byte[] b = body == null ? new byte[0] : body.getBytes(StandardCharsets.UTF_8);
                c.out.write((method + " " + u.base + path + " HTTP/1.1\r\nHost: " + u.hostHeader() + "\r\nUser-Agent: nx-online\r\nAccept: application/json\r\nConnection: close\r\n"
                    + (body != null ? "Content-Type: application/json\r\nContent-Length: " + b.length + "\r\n" : "") + "\r\n").getBytes(StandardCharsets.ISO_8859_1));
                c.out.write(b); c.out.flush();
                String h = c.headers(); ByteArrayOutputStream r = new ByteArrayOutputStream();
                if (header(h, "Transfer-Encoding").equalsIgnoreCase("chunked")) {
                    for (;;) { StringBuilder ln = new StringBuilder(); for (int ch; (ch = c.in.read()) != '\n'; ) { if (ch < 0) throw new EOFException(); if (ch != '\r') ln.append((char) ch); }
                        int n = Integer.parseInt(ln.toString().split(";")[0].trim(), 16); if (n == 0) break; if (r.size() + n > 1 << 20) throw new IOException("too long");
                        byte[] d = new byte[n]; c.full(d); r.write(d); c.in.read(); c.in.read(); }
                } else {
                    String cl = header(h, "Content-Length"); int n = cl.isEmpty() ? -1 : Integer.parseInt(cl); byte[] d = new byte[8192];
                    for (int k; (n < 0 || r.size() < n) && (k = c.in.read(d, 0, n < 0 ? d.length : Math.min(d.length, n - r.size()))) > 0; ) { r.write(d, 0, k); if (r.size() > 1 << 20) throw new IOException("too long"); }
                }
                int st = status(h); String text = r.toString("UTF-8");
                if (st < 200 || st >= 300) throw new IOException("the server answered " + st + (text.length() < 200 ? ": " + text : ""));
                return text;
            }
        }
        static Conn open(Url u, String path, int ms) throws IOException {
            Conn c = new Conn(socket(u, ms));
            try {
                byte[] k = new byte[16]; RND.nextBytes(k); String key = Base64.getEncoder().encodeToString(k);
                c.out.write(("GET " + u.base + path + " HTTP/1.1\r\nHost: " + u.hostHeader() + "\r\nUser-Agent: nx-online\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                    + "Sec-WebSocket-Key: " + key + "\r\nSec-WebSocket-Version: 13\r\n\r\n").getBytes(StandardCharsets.ISO_8859_1));
                c.out.flush();
                String h = c.headers(); int st = status(h);
                if (st == 404) throw new Refused("no such room");
                if (st != 101) throw new IOException("the server answered " + st + " (not a room server?)");
                String want = Base64.getEncoder().encodeToString(MessageDigest.getInstance("SHA-1").digest((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").getBytes(StandardCharsets.ISO_8859_1)));
                if (!header(h, "Sec-WebSocket-Accept").equals(want)) throw new IOException("bad WebSocket answer");
                c.sock.setSoTimeout(60000);   // (the pump's 45 s heartbeat check closes a silent one first)
                Thread w = new Thread(c::write, "online-send"); w.setDaemon(true); w.start();
                return c;
            } catch (IOException | java.security.NoSuchAlgorithmException | RuntimeException e) { c.close(); throw e instanceof IOException ? (IOException) e : new IOException(e); }
        }
        private void full(byte[] d) throws IOException { for (int o = 0, n; o < d.length; o += n) if ((n = in.read(d, o, d.length - o)) < 0) throw new EOFException("the server closed the connection"); }
        private int rd() throws IOException { int c = in.read(); if (c < 0) throw new EOFException("the server closed the connection"); return c; }
        Msg read() throws IOException {
            ByteArrayOutputStream acc = null; int op0 = 0;
            for (;;) {
                int b0 = rd(), b1 = rd(), op = b0 & 0x0F; long n = b1 & 0x7F;
                if (n == 126) n = rd() << 8 | rd(); else if (n == 127) { n = 0; for (int i = 0; i < 8; i++) n = n << 8 | rd(); }
                if (n > 1 << 20) throw new IOException("message too big");
                if (op >= 8 && n > 125) throw new IOException("bad frame");   // (RFC 6455: a ping is small, and each one is answered)
                byte[] mask = null; if ((b1 & 0x80) != 0) { mask = new byte[4]; full(mask); }
                byte[] d = new byte[(int) n]; full(d); if (mask != null) for (int i = 0; i < d.length; i++) d[i] ^= mask[i & 3];
                lastRx = System.currentTimeMillis();
                if (op == 8) throw new EOFException("closed by the server" + (d.length >= 2 ? " (" + ((d[0] & 0xFF) << 8 | d[1] & 0xFF) + (d.length > 2 ? " " + new String(d, 2, d.length - 2, StandardCharsets.UTF_8) : "") + ")" : ""));
                if (op == 9) { send(frame(10, null, d)); continue; }
                if (op == 10) continue;
                if (op == 1 || op == 2) { op0 = op; acc = new ByteArrayOutputStream(); }
                if (acc == null) throw new IOException("bad frame");
                if (acc.size() + d.length > 1 << 20) throw new IOException("message too big");   // (sent in pieces: the same limit for all of them together)
                acc.write(d);
                if ((b0 & 0x80) != 0) { Msg m = new Msg(); m.op = op0; m.data = acc.toByteArray(); return m; }
            }
        }
        // a client frame, masked as RFC 6455 asks: prefix (the peer id) + data
        private static byte[] frame(int op, byte[] prefix, byte[] data) {
            int pl = prefix == null ? 0 : prefix.length, n = pl + data.length, hl = n < 126 ? 2 : n < 65536 ? 4 : 10;
            byte[] f = new byte[hl + 4 + n]; f[0] = (byte) (0x80 | op);
            if (n < 126) f[1] = (byte) (0x80 | n); else if (n < 65536) { f[1] = (byte) (0x80 | 126); f[2] = (byte) (n >> 8); f[3] = (byte) n; }
            else { f[1] = (byte) (0x80 | 127); for (int i = 0; i < 8; i++) f[2 + i] = (byte) ((long) n >> (56 - 8 * i)); }
            byte[] m = new byte[4]; RND.nextBytes(m); System.arraycopy(m, 0, f, hl, 4);
            for (int i = 0; i < n; i++) f[hl + 4 + i] = (byte) ((i < pl ? prefix[i] : data[i - pl]) ^ m[i & 3]);
            return f;
        }
        private boolean send(byte[] f) { return send(f, false); }
        private boolean send(byte[] f, boolean stale) {   // (full: the oldest game data makes room, as a busy network drops a datagram)
            Out o = new Out(); o.f = f; o.at = System.currentTimeMillis(); o.stale = stale;
            synchronized (q) { if (dead) return false; if (q.size() >= 512) { boolean room = false; for (Iterator<Out> i = q.iterator(); i.hasNext(); ) if (i.next().stale) { i.remove(); late++; room = true; break; } if (!room) return false; }
                q.add(o); q.notify(); }
            return true;
        }
        boolean binary(int to, byte[] d, boolean stale) { return send(frame(2, new byte[] { (byte) (to >> 24), (byte) (to >> 16), (byte) (to >> 8), (byte) to }, d), stale); }
        void text(String s) { send(frame(1, null, s.getBytes(StandardCharsets.UTF_8))); }
        private void write() {   // the sending thread: the queue to the socket, so a slow network never holds up the loopback side
            // everything waiting goes in one piece (up to 8 KB): a raid's host has 3 to 9 datagrams at a time, and one write costs the phone and its radio as much as nine
            byte[] b = new byte[8192];
            try { while (!dead) {
                int n = 0; byte[] big = null; long now;
                synchronized (q) {
                    while (q.isEmpty() && !dead) q.wait(1000);
                    now = System.currentTimeMillis(); boolean hold = stalled(now);
                    for (Iterator<Out> i = q.iterator(); i.hasNext(); ) { Out o = i.next();
                        if (o.stale && now - o.at > STALE_MS) { i.remove(); late++; continue; }
                        if (o.stale && hold) continue;
                        if (n + o.f.length > b.length) { if (n == 0) { big = o.f; i.remove(); } break; }
                        System.arraycopy(o.f, 0, b, n, o.f.length); n += o.f.length; i.remove();
                    }
                    if (n == 0 && big == null && !q.isEmpty()) q.wait(20);   // (held back)
                }
                if (big != null) out.write(big); else if (n > 0) out.write(b, 0, n); else continue;
                out.flush();
            } } catch (IOException | InterruptedException e) { close(); }
            if (late > 0) log.accept(late + " datagrams were too late for a stalled network and not sent");
        }
        void closeSoon() { Thread t = new Thread(() -> { try { Thread.sleep(300); } catch (InterruptedException e) { } close(); }, "online-close"); t.setDaemon(true); t.start(); }   // (the "bye" sent first)
        @Override public void close() { dead = true; synchronized (q) { q.notifyAll(); } try { sock.close(); } catch (IOException e) { } }
    }

    // ---------- JSON, the little the protocol needs (org.json is Android's alone: the PC test runs this class on a desktop JVM) ----------
    static String q(String s) {
        StringBuilder b = new StringBuilder("\""); if (s == null) s = "";
        for (char c : s.toCharArray()) { if (c == '"' || c == '\\') b.append('\\').append(c); else if (c < 0x20) b.append(String.format("\\u%04x", (int) c)); else b.append(c); }
        return b.append('"').toString();
    }
    static Object json(String s) { int[] i = { 0, 0 }; return val(s, i); }   // i: where we are, and how deep
    @SuppressWarnings("unchecked") static Map<String, Object> obj(Object o) { return o instanceof Map ? (Map<String, Object>) o : new HashMap<String, Object>(); }
    @SuppressWarnings("unchecked") static List<Object> list(Object o) { return o instanceof List ? (List<Object>) o : new ArrayList<Object>(); }
    static String str(Map<String, Object> m, String k) { Object o = m.get(k); return o instanceof String ? (String) o : ""; }
    static int num(Map<String, Object> m, String k) { Object o = m.get(k); return o instanceof Double ? ((Double) o).intValue() : 0; }
    private static void ws(String s, int[] i) { while (i[0] < s.length() && Character.isWhitespace(s.charAt(i[0]))) i[0]++; }
    private static Object val(String s, int[] i) {
        if (++i[1] > 32) throw new IllegalArgumentException("json");   // (lists in lists without end: the thread's stack is not)
        try { return val1(s, i); } finally { i[1]--; }
    }
    private static Object val1(String s, int[] i) {
        ws(s, i); char c = s.charAt(i[0]);
        if (c == '{') { i[0]++; Map<String, Object> m = new LinkedHashMap<>(); ws(s, i); if (s.charAt(i[0]) == '}') { i[0]++; return m; }
            for (;;) { ws(s, i); String k = (String) val(s, i); ws(s, i); if (s.charAt(i[0]++) != ':') throw new IllegalArgumentException("json"); m.put(k, val(s, i)); ws(s, i);
                char d = s.charAt(i[0]++); if (d == '}') return m; if (d != ',') throw new IllegalArgumentException("json"); } }
        if (c == '[') { i[0]++; List<Object> l = new ArrayList<>(); ws(s, i); if (s.charAt(i[0]) == ']') { i[0]++; return l; }
            for (;;) { l.add(val(s, i)); ws(s, i); char d = s.charAt(i[0]++); if (d == ']') return l; if (d != ',') throw new IllegalArgumentException("json"); } }
        if (c == '"') { StringBuilder b = new StringBuilder(); i[0]++;
            for (char d; (d = s.charAt(i[0]++)) != '"'; ) {
                if (d != '\\') { b.append(d); continue; }
                char e = s.charAt(i[0]++);
                switch (e) { case 'n': b.append('\n'); break; case 't': b.append('\t'); break; case 'r': b.append('\r'); break; case 'b': b.append('\b'); break; case 'f': b.append('\f'); break;
                    case 'u': b.append((char) Integer.parseInt(s.substring(i[0], i[0] + 4), 16)); i[0] += 4; break; default: b.append(e); }
            }
            return b.toString(); }
        if (s.startsWith("true", i[0])) { i[0] += 4; return Boolean.TRUE; }
        if (s.startsWith("false", i[0])) { i[0] += 5; return Boolean.FALSE; }
        if (s.startsWith("null", i[0])) { i[0] += 4; return null; }
        int st = i[0]; while (i[0] < s.length() && "+-0123456789.eE".indexOf(s.charAt(i[0])) >= 0) i[0]++;
        return Double.parseDouble(s.substring(st, i[0]));
    }
}
