// Online play relay on Cloudflare (free plan): rooms where players anywhere play the game's own local link battles, trades and raids as if their consoles were in
// range. The app (OnlineBridge.java) turns a room into a virtual LAN for its local-play transport (hle_zald.c): each datagram that transport sends travels here as
// one binary WebSocket message and comes out on the other phone as the same datagram. Nothing here knows the game: it passes ZALD datagrams between the members of
// a room and keeps the lobby. ws_room_server.py (one folder up) speaks the same protocol for running it on any PC.
//
// HTTP
//   GET  /                     {"service":"nx-online","protocol":1}: the app's "is this a room server" check
//   GET  /rooms?game=<family>  the open public rooms of that game family (galar, paldea, arceus, lumiose): [{code, name, game, version, players, max, created, password}]
//   POST /rooms                {name, game, version, password, public} → {code}: a new room, listed once someone is in it
//   GET  /room/<code>          its info ({code, name, game, version, players, max, password}); with Upgrade: websocket, joins it
// WebSocket (one per player)
//   text, client → server   {"t":"hello","v":1,"name","game","version","password","sid"}   first; sid: the client's random id for this room, so a dropped
//                           connection that comes back within GRACE_MS keeps its member id (the others never see it leave)
//                           {"t":"ping"} (answered {"t":"pong"} without waking the room), {"t":"chat","text"}, {"t":"bye"} (leaving for good, no grace)
//   text, server → client   {"t":"welcome","id","resumed","room":{...},"members":[{id,name,version,away}]}, {"t":"join","member"}, {"t":"leave","id"},
//                           {"t":"state","id","away"}, {"t":"chat","id","name","text"}, {"t":"error","code","message"} (then closed: full, password, game, gone, bad)
//   binary                  u32 big-endian peer id + one ZALD datagram (its own header: magic "ZALD" little-endian first). Client → server: the id is where to
//                           (0xFFFFFFFF: every other member); server → client: who sent it
// Cost: a room is one Durable Object (SQLite-backed: the free plan's kind). Incoming WebSocket messages bill 20 to a request and outgoing ones are free, so the
// game's traffic is what counts; the app sends the host's 5-a-second announcements only once a second when unchanged (OnlineBridge) to keep it low.
import { DurableObject } from "cloudflare:workers";

const MAX_PLAYERS = 8, GRACE_MS = 30000, EMPTY_ROOM_MS = 10 * 60000, LOBBY_REFRESH_MS = 5 * 60000, LOBBY_STALE_MS = 12 * 60000;
const MAX_DATAGRAM = 1600, BROADCAST = 0xFFFFFFFF, ZALD = [0x5A, 0x41, 0x4C, 0x44];   // ("ZALD" as the little-endian u32 0x444C415A lies in memory)
const RATE_MSGS = 1500, RATE_BYTES = 1500000;   // per player and second: a raid's host passes on every other player's traffic (4 players at 60 packets a second: 540); a flood is dropped
const CODE_CHARS = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";   // (no 0 / O, 1 / I: read out over a call)

const json = (v, status = 200) => new Response(JSON.stringify(v), { status, headers: { "content-type": "application/json", "access-control-allow-origin": "*" } });
const clean = (s, n) => String(s ?? "").replace(/[\u0000-\u001f\u007f]/g, "").trim().slice(0, n);
const family = s => clean(s, 24).toLowerCase().replace(/[^a-z0-9_-]/g, "");
async function sha256(s) { const d = await crypto.subtle.digest("SHA-256", new TextEncoder().encode(s)); return [...new Uint8Array(d)].map(b => b.toString(16).padStart(2, "0")).join(""); }

export default {
  async fetch(req, env) {
    const url = new URL(req.url), p = url.pathname.replace(/\/+$/, "") || "/";
    if (p === "/") return json({ service: "nx-online", protocol: 1 });
    if (p === "/rooms" && req.method === "GET") return env.LOBBY.get(env.LOBBY.idFromName("lobby")).fetch("https://lobby/list?game=" + encodeURIComponent(family(url.searchParams.get("game"))));
    if (p === "/rooms" && req.method === "POST") {
      let b; try { b = await req.json(); } catch { b = null; }
      if (!b || typeof b !== "object") return json({ error: "bad request" }, 400);
      const meta = { name: clean(b.name, 32) || "Room", game: family(b.game), version: clean(b.version, 24), public: b.public !== false, password: clean(b.password, 64) };
      if (!meta.game) return json({ error: "no game" }, 400);
      for (let tries = 0; tries < 5; tries++) {   // (a code already in use: another one)
        const code = [...crypto.getRandomValues(new Uint8Array(6))].map(x => CODE_CHARS[x % CODE_CHARS.length]).join("");
        const r = await env.ROOM.get(env.ROOM.idFromName(code)).fetch("https://room/create", { method: "POST", body: JSON.stringify({ ...meta, code }) });
        if (r.status === 200) return json({ code });
      }
      return json({ error: "no free room code, try again" }, 503);
    }
    const m = p.match(/^\/room\/([A-Za-z0-9]{4,12})$/);
    if (m) return env.ROOM.get(env.ROOM.idFromName(m[1].toUpperCase())).fetch(req);
    return json({ error: "not found" }, 404);
  },
};

// ---------- a room: its members' WebSockets (hibernating while quiet), its settings in storage ----------
export class Room extends DurableObject {
  constructor(ctx, env) {
    super(ctx, env);
    this.rate = new Map();   // (in memory only: a hibernated room starts every count afresh, which is fine)
    // the app's keep-alive answered without waking the room (no duration billed for it)
    ctx.setWebSocketAutoResponse(new WebSocketRequestResponsePair('{"t":"ping"}', '{"t":"pong"}'));
  }
  async meta() { return (await this.ctx.storage.get("meta")) ?? null; }
  members() {   // the players who said hello, with their WebSocket
    const out = [];
    for (const ws of this.ctx.getWebSockets()) { const a = ws.deserializeAttachment(); if (a && a.id && !a.gone) out.push({ ws, ...a }); }
    return out;
  }
  async away() { return (await this.ctx.storage.get("away")) ?? {}; }   // id → {id, name, version, sid, until}: dropped, may come back within GRACE_MS
  info(meta, members, away) {
    return { code: meta.code, name: meta.name, game: meta.game, version: meta.version, players: members.length + Object.keys(away).length, max: MAX_PLAYERS,
             created: meta.created, password: !!meta.pass, public: meta.public };
  }
  roster(members, away) {
    return [...members.map(m => ({ id: m.id, name: m.name, version: m.version, away: false })), ...Object.values(away).map(a => ({ id: a.id, name: a.name, version: a.version, away: true }))]
      .sort((x, y) => x.id - y.id);
  }
  send(ws, v) { try { ws.send(typeof v === "string" ? v : JSON.stringify(v)); } catch { } }
  tell(v, except) { const s = JSON.stringify(v); for (const m of this.members()) if (m.id !== except) this.send(m.ws, s); }

  async fetch(req) {
    const url = new URL(req.url);
    if (url.pathname === "/create") {   // (from the Worker above only: Durable Objects are not reachable from outside)
      if (await this.meta()) return new Response("taken", { status: 409 });
      const b = await req.json();
      const meta = { code: b.code, name: b.name, game: b.game, version: b.version, public: b.public, created: Date.now(), nextId: 1, pass: "" };
      if (b.password) { meta.salt = crypto.randomUUID(); meta.pass = await sha256(meta.salt + b.password); }
      await this.ctx.storage.put("meta", meta); await this.schedule();
      return new Response("ok");
    }
    const meta = await this.meta();
    if (!meta) return json({ error: "no such room" }, 404);
    if (req.headers.get("Upgrade")?.toLowerCase() !== "websocket") return json(this.info(meta, this.members(), await this.away()));
    // (each message looks through them all. One being closed does not count: a phone that keeps changing networks leaves several behind)
    if (this.ctx.getWebSockets().filter(ws => ws.readyState === 1 && !ws.deserializeAttachment()?.gone).length >= 3 * MAX_PLAYERS) return json({ error: "too many connections to this room" }, 503);
    const pair = new WebSocketPair();
    this.ctx.acceptWebSocket(pair[1]); pair[1].serializeAttachment({ at: Date.now() });   // (no id until its hello)
    const at = await this.ctx.storage.getAlarm(); if (at === null || at > Date.now() + 11000) await this.ctx.storage.setAlarm(Date.now() + 11000);   // (looks for one that never says it; its hello sets the next alarm anew)
    return new Response(null, { status: 101, webSocket: pair[0] });
  }

  async webSocketMessage(ws, msg) {
    const me = ws.deserializeAttachment() ?? {};
    if (typeof msg !== "string") {   // a datagram: u32 peer id + the ZALD datagram
      if (!me.id || me.gone || msg.byteLength < 4 + 12 || msg.byteLength > 4 + MAX_DATAGRAM) return;
      const b = new Uint8Array(msg); if (b[4] !== ZALD[0] || b[5] !== ZALD[1] || b[6] !== ZALD[2] || b[7] !== ZALD[3]) return;   // (only the local-play protocol: no open proxy)
      if (!this.allow(me.id, msg.byteLength)) return;
      const to = new DataView(msg).getUint32(0);
      new DataView(msg).setUint32(0, me.id);   // (the same buffer goes out: the sender's id where the destination was)
      for (const m of this.members()) if (m.id !== me.id && (to === BROADCAST || to === m.id)) { try { m.ws.send(msg); } catch { } }
      return;
    }
    let v; try { v = JSON.parse(msg); } catch { return; }
    if (!v || typeof v !== "object" || me.gone) return;
    if (v.t === "hello" && !me.id) return this.hello(ws, v);
    if (!me.id) return;
    if (v.t === "chat") { const text = clean(v.text, 200); if (text && this.allow(me.id, 2000)) this.tell({ t: "chat", id: me.id, name: me.name, text }); }
    else if (v.t === "bye") { ws.serializeAttachment({ ...me, gone: true }); this.tell({ t: "leave", id: me.id }); try { ws.close(1000, "bye"); } catch { } await this.changed(); }
    else if (v.t === "ping") this.send(ws, { t: "pong" });
  }
  allow(id, bytes) {   // per member: RATE_MSGS messages and RATE_BYTES bytes a second
    const now = Date.now(); let r = this.rate.get(id);
    if (!r || now - r.at >= 1000) { r = { at: now, n: 0, b: 0 }; this.rate.set(id, r); }
    r.n++; r.b += bytes; return r.n <= RATE_MSGS && r.b <= RATE_BYTES;
  }
  async hello(ws, v) {
    const meta = await this.meta(), fail = (code, message) => { this.send(ws, { t: "error", code, message }); try { ws.close(4000, code); } catch { } };
    if (!meta) return fail("gone", "This room is closed.");
    if (family(v.game) !== meta.game) return fail("game", "This room is for another game.");
    if (meta.pass && (await sha256(meta.salt + clean(v.password, 64))) !== meta.pass) return fail("password", "Wrong password.");
    const sid = clean(v.sid, 64), name = clean(v.name, 32) || "Player", version = clean(v.version, 24);
    const members = this.members(), away = await this.away();
    let id = 0, resumed = false;
    // the same player again (a phone that changed networks): its id back, and its stale connection, if the server still holds one, closed
    const back = sid && Object.values(away).find(a => a.sid === sid);
    if (back) { id = back.id; resumed = true; delete away[id]; await this.ctx.storage.put("away", away); }
    const old = sid && members.find(m => m.sid === sid);
    if (!id && old) { id = old.id; resumed = true; old.ws.serializeAttachment({ id: old.id, name: old.name, version: old.version, sid: old.sid, at: old.at, gone: true }); try { old.ws.close(4001, "replaced"); } catch { } }
    if (!id) {
      if (members.length + Object.keys(away).length >= MAX_PLAYERS) return fail("full", "The room is full.");
      id = meta.nextId++; await this.ctx.storage.put("meta", meta);
    }
    const mine = { id, name, version, sid, at: Date.now() };
    ws.serializeAttachment(mine);
    const mem = this.members(), aw = await this.away();
    this.send(ws, { t: "welcome", id, resumed, room: this.info(meta, mem, aw), members: this.roster(mem, aw) });
    if (resumed) this.tell({ t: "state", id, away: false }, id);
    else this.tell({ t: "join", member: { id, name, version, away: false } }, id);
    await this.changed();
  }
  async webSocketClose(ws, code, reason) { await this.dropped(ws); try { ws.close(code === 1005 || code === 1006 ? 1000 : code, "closed"); } catch { } }
  async webSocketError(ws) { await this.dropped(ws); }
  async dropped(ws) {   // a connection gone without "bye": away for GRACE_MS, then gone
    const a = ws.deserializeAttachment();
    if (!a || !a.id || a.gone) return;
    ws.serializeAttachment({ ...a, gone: true });
    const away = await this.away(); away[a.id] = { id: a.id, name: a.name, version: a.version, sid: a.sid, until: Date.now() + GRACE_MS };
    await this.ctx.storage.put("away", away);
    this.tell({ t: "state", id: a.id, away: true });
    await this.changed();
  }
  async alarm() {
    const meta = await this.meta(); if (!meta) return;
    const now = Date.now(), away = await this.away(); let left = false;
    for (const [k, a] of Object.entries(away)) if (a.until <= now) { delete away[k]; this.tell({ t: "leave", id: a.id }); left = true; }
    if (left) await this.ctx.storage.put("away", away);
    for (const ws of this.ctx.getWebSockets()) { const a = ws.deserializeAttachment(); if (a && !a.id && now - a.at > 10000) try { ws.close(4000, "no hello"); } catch { } }
    await this.changed(true);
  }
  // after any change: the lobby told, an empty room forgotten, the next alarm set (the earliest of: an away player's grace, the lobby refresh, an unused room's end)
  async changed(refresh = false) {
    const meta = await this.meta(); if (!meta) return;
    const members = this.members(), away = await this.away(), n = members.length + Object.keys(away).length;
    const lobby = this.env.LOBBY.get(this.env.LOBBY.idFromName("lobby"));
    if (n === 0 && (meta.used || Date.now() - meta.created > EMPTY_ROOM_MS)) {   // empty after play (or never used): the room expires
      await lobby.fetch("https://lobby/del", { method: "POST", body: JSON.stringify({ code: meta.code }) });
      await this.ctx.storage.deleteAll(); await this.ctx.storage.deleteAlarm(); return;
    }
    if (n > 0 && !meta.used) { meta.used = true; await this.ctx.storage.put("meta", meta); }
    const key = JSON.stringify([n, refresh ? Date.now() : 0]);
    if (meta.public && n > 0 && (refresh || key !== this.lastLobby)) {
      this.lastLobby = key;
      await lobby.fetch("https://lobby/put", { method: "POST", body: JSON.stringify(this.info(meta, members, away)) });
    }
    await this.schedule();
  }
  async schedule() {
    const meta = await this.meta(); if (!meta) return;
    const away = await this.away(), n = this.members().length + Object.keys(away).length;
    let next = n ? Date.now() + LOBBY_REFRESH_MS : meta.created + EMPTY_ROOM_MS;
    for (const a of Object.values(away)) next = Math.min(next, a.until);
    if (this.ctx.getWebSockets().some(ws => !ws.deserializeAttachment()?.id)) next = Math.min(next, Date.now() + 11000);
    await this.ctx.storage.setAlarm(Math.max(next, Date.now() + 1000));
  }
}

// ---------- the lobby: one object holding the public rooms' entries (each room keeps its own up to date) ----------
export class Lobby extends DurableObject {
  async fetch(req) {
    const url = new URL(req.url);
    if (url.pathname === "/put") { const e = await req.json(); e.updated = Date.now(); await this.ctx.storage.put("room:" + e.code, e); return new Response("ok"); }
    if (url.pathname === "/del") { const e = await req.json(); await this.ctx.storage.delete("room:" + e.code); return new Response("ok"); }
    if (url.pathname === "/list") {
      const game = url.searchParams.get("game"), now = Date.now(), out = [], stale = [];
      for (const [k, e] of await this.ctx.storage.list({ prefix: "room:" })) {
        if (now - e.updated > LOBBY_STALE_MS) { stale.push(k); continue; }   // (a room that stopped refreshing: gone without telling)
        if ((!game || e.game === game) && e.players < e.max) out.push({ code: e.code, name: e.name, game: e.game, version: e.version, players: e.players, max: e.max, created: e.created, password: e.password });
      }
      if (stale.length) await this.ctx.storage.delete(stale);
      out.sort((a, b) => b.created - a.created);
      return json(out.slice(0, 100));
    }
    return new Response("not found", { status: 404 });
  }
}
