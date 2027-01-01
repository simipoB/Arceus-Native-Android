# Online play server on Cloudflare (free)

This folder is a room server for the app's **☰ → Online → Online play**: players anywhere join the same room, and the game's own local link battles, trades and raids work as if everyone were nearby. It runs on Cloudflare Workers' free plan. You need no credit card and no PC that stays on.

The server only passes the game's local-play packets between the players in a room, and keeps the list of open rooms. It holds no accounts, saves or game files, and it never connects to Nintendo.

## Deploy it (about 5 minutes)

1. Make a free Cloudflare account at [dash.cloudflare.com](https://dash.cloudflare.com/sign-up).
2. Install [Node.js](https://nodejs.org) (the LTS version) on a PC.
3. Open a terminal in this folder (`dm/server/cloudflare`) and run:
   ```sh
   npx wrangler login
   npx wrangler deploy
   ```
   `login` opens the browser so you can allow access to your account. The first deploy asks you to pick a `workers.dev` name if you don't have one yet. At the end it prints your server's address, like `https://nx-online.yourname.workers.dev`.
4. Check it: open that address in a browser. You should see `{"service":"nx-online","protocol":1}`.
5. In the game, open **☰ → Online → Online play**, enter the address, tap **Save** and restart the game once. Give the address to your friends: everyone in a room must use the same server.

To update it later, run `npx wrangler deploy` again. To remove it, delete the `nx-online` Worker in the Cloudflare dashboard.

## What the free plan covers

- 100,000 requests a day. Every 20 messages a phone sends count as one request; messages the server sends are free.
- The app sends only what the game sends, plus at most one "I'm hosting" announcement a second, so a group of friends playing for a few hours a day fits.
- If you go over, the server stops answering until 00:00 UTC. Nothing is charged on the free plan.

## How it works

- Each room is a Durable Object (Cloudflare's small stateful server), with every player's phone connected to it by a WebSocket. A quiet room sleeps, which costs next to nothing.
- The lobby (`GET /rooms`) is another Durable Object. It lists public rooms that have players in them, by game: Sword and Shield share rooms, as do Scarlet and Violet. A Switch 2 Edition shares its Switch 1 game's rooms.
- A room holds up to 8 players. A player whose connection drops keeps their place for 30 seconds, so switching from Wi-Fi to mobile data doesn't end a trade.
- A room closes when the last player leaves. A room nobody joins closes after 10 minutes.
- Only local-play packets pass through, at most 1500 a second per player.

The protocol is described at the top of `worker.js`. `../ws_room_server.py` speaks the same protocol on any PC, and `../test_ws_room_server.py` checks a server against it:

```sh
npx wrangler dev                                       # the Worker on this PC, at http://127.0.0.1:8787
python3 ../test_ws_room_server.py http://127.0.0.1:8787
```
