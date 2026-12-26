# River Room poker demo

Texas Hold'em built with universal Reason React. Play solo against five computers or invite one to five friends to a human-only table. The native Dream server renders a deterministic lobby; the native engine shuffles and deals the first hand only after the player presses **Deal first hand**. In solo mode later hands deal automatically after a server-side 2.8-second result pause when the human and at least one opponent still have chips.

## Realtime poker

The bridge and `/_events` share a single Dream process, game owner and journal. Use just one transport per seat. Resolve `./_events` (WebSocket) and `./readyz` (HTTP) relative to the page directory, e.g. `/tables/_events` for `/tables/`. Set `RESYNC_BASE_PATH` to the mount prefix. Forward both to Dream with the mount prefix stripped and preserve Host and Origin. Both poker sockets reject foreign origins. Do not let a proxy answer pings.

- Send `select` with `subscription` set to a fresh `poker.` plus 32 lowercase hex digits and `updatedAt:0`, then `attach` with that `channel` and a v1 `payload`: `solo`, `host`, `join` with `code`, or `restore` with `token`. Ping every five seconds. An active select refreshes the view; unsubscribe releases the viewer without leaving the seat.
- First success is a full `snapshot`: `lastProcessed`, optional `credential` (absent: keep, null: clear, string: replace), and `payload:{revision,status,state}`. Send `command` with channel, UUID actionId, next sequence and `action:{revision,hand,turn,intent}` from that view (null turn for observers). Both ok and business-error acks consume the position. The sender receives any queued view and events before `ack ok`, except when the command ends its own binding (leave or persisted restart), in which case the ack precedes any closing snapshot and the terminal error. If the outcome is unknown, reattach on a fresh channel; never automatically retry.
- Clock, thinking, Jev decisions, archive, replay and notices arrive as targeted v1 `custom` payloads. No private patches, v1 session messages, checkpoints, actual deck or RNG state, digests or other players’ credentials. Keep credentials tab-local, out of URLs, logs and store data.
- A scoped `error` ends only that binding: `invalid_attach`, `denied`, `busy`, `revoked`, `idle`, `left`, `replaced` or `resync`. Forget the credential on revoked or left. A replacement snapshot carries the new credential **before** replaced; restore it on a new binding.
- Ordinary read-only `poker-status` can share the socket. Its snapshot is an array containing just the HTTP status object (`available`, `model`), never a seat or game.

### Transport cutover

1. **First deploy a server built with the `httpun-ws` pin in `dune-project`.** Stock 0.2.0 can deliver frames one message late. Keep the new transport off until every server is rebuilt. Then verify the dual server serves both `/api/poker/stream` and `/_events` before shipping opt-in clients. Keep the default `bridge`.
2. Check root and mounted routes and [test pong origin through the actual Worker](../../docs/cloudflare-containers.md#poker-websockets). The HTML publishes the prefix in `#resync-mount` (absent at root), not a literal event URL. `ui/src/PokerClientStore.re` uses `UniversalRouter.publicPath(UniversalRouter.Realtime.events.path)`. In `packages/universal-reason-react/store/js/RealtimeClient.re`, the socket uses the page host and ws/wss scheme; `readyUrlOfHref` resolves `./readyz` against that URL and switches to HTTP(S). The bridge opens directly. Local Chromium checks mounted requests and a confirmed deal through a prefix-stripping proxy, plus idle heartbeat loss and manual recovery on both transports. Repeat through the deployed Worker before enabling cohorts.
3. Set the tab's sessionStorage key `poker.transport` to `resync` or `bridge` and reload; remove it and reload to inherit the default. The choice is fixed for the document, with no automatic fallback. Expand from opt-in tabs to small cohorts, then set `POKER_TRANSPORT=resync` at server startup (`server/src/server.ml`; `EntryServer.re` emits the `poker-transport` meta tag). Drain in-memory rooms before restarting.
4. At each step compare aggregate counts and rates by version, mount and transport: attach failures by safe reason, successful vs attempted restores, heartbeat vs ack timeouts, unknown outcomes, duplicate and conflicting commands. Compare journal effects on the bridge, which has no command acks. Never log private frames, cards, credentials, IDs or seat labels.
5. **Rollback clients first:** restore `POKER_TRANSPORT=bridge` for new documents, draining the instance before restarting it. In each opted-in tab, remove `poker.transport` from sessionStorage **before** reloading. Reload alone preserves the override, which wins over the server default. Never switch mid-command or remove an active route. Keep both endpoints for existing tabs. Retire the bridge only after parity (no leaks, duplicate effects, retries of unknown commands or unexplained restore/timeout regressions), the supported old-client/cache window has elapsed and legacy traffic has drained.

## Play with friends

Choose **Play with friends**, copy the invite link, and open it in another browser on the same site. Each person needs their own connection, not an account. The host deals the first hand with two to six players. After each result, the table deals again automatically after 2.8 seconds as long as two funded players are available. The host can reopen the lobby between hands to cancel the pending deal, reset stacks and admit new players. Empty seats stay empty. A remaining player takes over when the host disconnects. Explicit departures fold on their turn unless already all-in. The last remaining player returns to the lobby. In memory-only mode a disconnect leaves the seat. PostgreSQL reserves the seat from the moment the host creates a table or a guest sits down. While another player is connected, a refreshing guest has a 15-second lobby grace period before their empty seat is released. Dealing waits until everyone is present. Closing the final socket evicts the room and timers from memory, not from PostgreSQL.

The server generates 144-bit random invitations. Treat the link as private: anyone with it can take a free lobby seat. The fragment is read by the client, removed from the address bar and sent through the existing same-origin socket, not in an HTTP request URL. Version 1 adds `host`, `join` (with `code`) and `leave`. Private `state` messages include `room` metadata. The server binds the seat to the connection and rotates the board positions into each viewer’s perspective before redacting all other private cards. No computer scheduler or Jev request runs at a private table. All players must reach the same Dream process.

## Turn clock and inactivity

The server gives a human player 30 seconds per turn. In the final 10 seconds the player can add up to 10 seconds at a time from a 30-second bank. Only time used past the normal deadline is debited. Refilling pauses for 60 seconds after a debit, then restores one second per 15 seconds of active play. The bank belongs to the connection and carries across hands. The server uses a monotonic clock, never a time or amount supplied by a client.

Everyone sees the remaining time and a warning in the final five seconds. Only the acting player receives the turn ID and bank balance. After a browser gesture, **Alerts on** plays a two-note warning for that player alone. Reduced motion keeps the countdown and color change without the pulse. The version 1 `time` intent takes the current `turn`; an accepted request broadcasts a `clock` event without replaying the deal.

Timeout folds the hand and sits the player out. Solo play pauses. At a private table the other players can continue: an absent player receives no cards, pays nothing and does not refill the bank. **I'm back** sends `resume` only when nothing is owed. After missing a blind choose **Wait for big blind** or **Post**. The server tracks at most one missed small and one missed big blind. It charges only at an eligible deal, never between button and big blind. Waiting until the natural big blind costs one regular big blind. When posting both, 20 is live with the option to raise; the extra 10 is dead money in the main pot. See [Robert's Rules of Poker, Button and Blind Use, rules 7–9](https://www.pagat.com/docs/RobsPkrRulesHome.pdf#page=15). The `return` intent accepts only `choice: "wait"` or `choice: "post"`, never a seat or amount. After 10 minutes without accepted player input Dream closes the socket with code 4001. Automatic deals, replays, notices and pings do not renew the lease.

## Solo play

Each connection to `GET /api/poker/stream` starts at an independent WebSocket table with its own engine state, shuffled deck, RNG cursor, opponent mode, pending decision, and next-hand timer. A fresh table uses a new seed. Reconnecting to a saved table restores its existing deal. Solo players do not share state. The socket opens with `status` and `state` events. Version 1 browser intents are `deal`, `restart`, `mode` (`jev` or `local`), and `action` (`fold`, `check`, `call`, `bet`, `raise`, or `all_in`); server events are `status`, `state`, `thinking`, `jevDecision`, and `error`. All gameplay intents and transitions use this one socket. There is no per-decision HTTP endpoint and the browser never applies an engine transition locally.

The server paces Jev and local opponents independently on each turn. Routine preflop targets are 0.9–1.65 seconds, the flop 1.25–2.15 seconds, and later streets 1.55–2.65 seconds. Large bets and decisions for the rest of a stack target 1.9–3.45 seconds. The decision log separates the measured Jev request (including network time) from the extra server delay; neither includes delivery to the browser. Only public betting information affects these targets. A Jev `thinking` event precedes its upstream request. Inference time counts toward the target, so slow responses and local fallbacks never add a second delay. The human turn clock starts only when the human can act. Restart and mode changes invalidate pending work, and closing the socket leaves a visible disconnected state—reload to reconnect rather than silently falling back to browser-owned play.

The table supports preflop, flop, turn, and river betting; fold, check, call, bet, raise, and all-in actions; short and full all-ins; side pots; seven-card hand evaluation; split pots and odd chips; dealer and blind rotation; busted seats; repeated hands; and a full table restart. All five opponents can use TypeSafe Jev decision models through the native server, with deterministic local rules in `shared/js/PokerComputer.re` always available as a selectable mode and a transparent fallback. Jev is selected by default whenever the server reports it configured.

## Hand history, replay and all-ins

Preflop opponents estimate showdown share against one random hand and against all remaining opponents using 4,096 deterministic deals per starting-hand class and field size. The estimates never use other players’ cards or the actual deck. Local play adjusts for position, suited connectivity, price and raise size. Jev receives the estimates and a suggested line, not an assumption that all opponents will call. A bounded policy can replace a premium-hand fold with a legal value raise; the original answer remains in the decision log.

**Hand history** is available beside or below the live controls at private, Jev and local tables. Select a completed hand to step through its actions, jump to a street, scrub, or play it back. If the Jev panel is enabled, replay also shows the original model choice and any policy adjustment alongside the action. Local moves and fallbacks have no Jev annotation. The live table and turn timer continue. **Return to live table** jumps back to the controls on your turn. After losing your stack, choose **Review hands** before restarting.

Without a database, the browser keeps completed hands in memory until restart, leave or reload. With persistence, the current seat can request completed hands after a reload and copy the hand UUID for a support report. Only cards shown to that viewer at the end of a hand can appear in its replay. An opponent who folded remains hidden on every street, including after face-up testing.

When nobody can bet again, the server exposes the remaining contenders and deals one street every 2.8 seconds before settlement. This includes a covering stack that has matched the final all-in. Open calls or possible side-pot betting keep hands private. No human clock runs during the runout.

Percentages are showdown equity (ties split equally, not side-pot payout estimates). Known heads-up hands use exact enumeration on every street. Known multiway hands are exact from the flop onward. Multiway preflop and hidden-hand estimates use 4,096 deterministic samples. Displayed shares are rounded together to total 100.0%. Replays use only the board up to that step and the hands eventually shown. Unknown active hands are sampled as random hands and labeled as estimates, not inferred from future cards or Jev confidence. Folded cards are excluded from the calculation.

### PostgreSQL game state

From the first deal, PostgreSQL stores the **current hand**, not just completed hands. The checkpoint includes the private deck and cursor, board, stacks, commitments, player to act, remaining turn deadline, time banks, missed blinds and pending deals. Recover by reloading the same tab. A server restart does not restart the turn clock. The private lobby, invite and seated players are saved even before the first deal. When the Jev rail is enabled, new checkpoints also retain its eight most recent public decisions. Restoring the rail does not issue model requests.

Docker Compose sets `DB_URL` to local PostgreSQL automatically. A standalone native server without `DB_URL` runs memory-only tables. For development use only a local PostgreSQL database. Reserve PlanetScale for the deployed Cloudflare app; keep its runtime URL in the `POKER_DB_URL` Worker secret, not in local files. Use the direct primary on 5432 with TLS verification. The Worker passes it as `DB_URL` to the native container. A configured database must pass the startup probe; there is no silent fallback.

In a dedicated database, apply [poker.sql](server/sql/poker.sql) as the permanent owner. Grant the separate runtime login only schema usage and the four functions listed in the migration header. Do not grant table access. Keep parameter logging disabled. The application never runs DDL. For the opt-in integration test set `POKER_TEST_DB_URL` to a disposable local database with these grants (explicit loopback address or absolute Unix socket directory; no service or host overrides), then run `dune exec demos/poker/tests/native/persistence/session_test.exe`. No real model calls are made.

For guarded commands and the persistence suite, also install the [scoped ledger](../../packages/reason-realtime/dream-middleware/sql/README.md) offline as owner **in that same database**. For a fresh database, from the repository root:

```sh
psql -X -v ON_ERROR_STOP=1 "$OWNER_DB_URL" \
  -c 'CREATE SCHEMA ledger; SET search_path TO ledger' \
  -f packages/reason-realtime/dream-middleware/sql/scoped_actions.sql \
  -c 'GRANT USAGE ON SCHEMA ledger TO poker_app;
      GRANT SELECT, INSERT, UPDATE ON ledger._resync_actions, ledger._resync_command_cursors TO poker_app;
      ALTER ROLE poker_app SET search_path TO ledger;'
```

Use a trusted schema where the runtime cannot create objects. Verify the new login's search path and access to `txid_current()` and `txid_status(bigint)`. These grants are for the two ledger tables only, **never** the private `river_room` tables. Keep command cursors until the corresponding occupancy is permanently retired, even if receipts expire. The server checks the ledger grants at startup when `DB_URL` is set.

Persisted non-bridge commands must run through the viewer’s guarded execution, not direct `apply`. A disconnect before the engine starts rolls back the pending claim without retiring other seats. An uncertain write retires the game and requires a fresh restore. On a private lobby reopen, the retiring viewer receives the new credential followed immediately by `End Replaced`, without an intervening clear. Deliver the credential on a snapshot of the last confirmed view, then end that binding. Restore with the new credential to start the new journal’s revision and command cursor. The v1 bridge retains its session-clear, session-issue and lobby-state sequence.

Dream owns the live table. The journal commits the private checkpoint, clocks, memberships and redacted per-seat frames in one revision-checked transaction before publishing the state over the existing WebSocket. Retry uses the same operation ID. No transaction stays open while waiting for a player or Jev. Native `NOTIFY river_room` contains only game ID and revision. Keep a single active instance for live private tables: notifications are not a distributed room coordinator.

A random credential in tab-local session storage resumes the seat. If the browser blocks those writes, the current navigation entry is the fallback. Neither the URL nor shared local storage contains a resume credential. PostgreSQL keeps its digest only. Invite links do not authorize replays. A seat cannot be attached twice. Explicit leave, reopening the lobby or restarting revokes access. On reconnect the server restores deadlines and resumes pending runouts and deals. The `archive` message lists only settled hands for this seat; `replay` reads one by hand number. Neither exposes the native deck or credentials.

The owner can run `psql -X -v hand_uuid=... -f demos/poker/server/sql/diagnose.sql` against the appropriate database. It lists the applied bet or raise-to total, sizes available, policy adjustment, decision source and timing without private cards. A UUID is a reference, not an access credential. Closing a table revokes browser access but does not purge its event history.

## Presentation, decision log, and sound

The SVG deck uses mirrored indices, conventional pip layouts and two-way illustrated courts. The full card name is available to assistive technology. The browser deals two clockwise passes from the pack starting left of the dealer, then turns up the player's cards. Seat numbers increase clockwise from the human at the bottom, so seat 1 sits at the lower left on both desktop and mobile. Each flip rotates a single clipped sheet, swapping the suit-free back for the printed face only when edge-on. The stock sinks by one sheet per pitch, including the community cards. Folded cards turn down and slide into a separate, loose muck pile. Each back appears as its sheet lands; the stock never grows on a fold. Both piles reset on the next deal and use only public counts, not the hidden deck or opponents' card values. Folding before a reveal cancels it; folding mid-turn reverses the same sheet from its current angle, without flashing the full face. Opponent faces are not rendered until the server reveals them. Even an immediate all-in waits for both cards in that hand to land before turning them over. The board waits for the private deal, then pitches only new cards in street order. These delays use the actual animations, not a timer that can drift from the display or slow down betting. The layout reserves space for betting below the felt or beside it in short landscape windows. `prefers-reduced-motion` skips card movement and shows the settled piles immediately. For a mounted deployment, see [Cloudflare Containers](../../docs/cloudflare-containers.md).

Street bets use stacked inline SVG poker chips with accessible **Bet N chips** labels and a numeric amount beneath the stack. The artwork is adapted from [Casino Chip.svg](https://upload.wikimedia.org/wikipedia/commons/a/a6/Casino_Chip.svg) by **CellarDoor85**, licensed under [Creative Commons Attribution-ShareAlike 4.0](https://creativecommons.org/licenses/by-sa/4.0/). The local adaptations add current-color theming, light cutouts, bet-size colors, and overlapping static stacks; see `ui/src/ChipLicense.txt` for attribution and modification notes. No external image URLs or raster chip assets are used at runtime.

If the server has no Jev key, the opponent panel explains local play and hides the empty log. With a key configured and the panel enabled, the **Jev decision log** keeps the eight latest actual model responses, newest first, across hand boundaries. Each entry records the opponent and seat, hand and street, concrete action and sizing, returned model, confidence, and action probabilities with accessible bars. Local-rule and fallback decisions are never logged as Jev. Switching opponent modes or starting another hand preserves the log; **Restart table** clears it.

Card and chip effects are **off by default**. The **Cards off / Cards on** toggle is independent of turn alerts. Audio objects are created lazily in the browser for deals, folds, chip actions, board cards, and wins; turning sound off pauses loaded clips. The five OGG files and their license are served locally from `ui/src/static/sounds` through the native `Dream.static` route.

The clips come from **Kenney Casino Audio 1.1** by Kenney Vleugels, released under **Creative Commons Zero (CC0)**. See `ui/src/static/sounds/License.txt`, https://kenney.nl/assets/casino-audio, and https://opengameart.org/content/54-casino-sound-effects-cards-dice-chips. No audio is hosted externally.

When a hand leaves the human at zero chips, an accessible **You are felted** dialog appears. Its autofocused **Restart table** button resets the game and dismisses the dialog. Restarting also cancels pending hand timers and clears the decision log.

## Run locally

From the repository root, install JavaScript dependencies and configure the document root:

```bash
pnpm install
export POKER_DOC_ROOT="./_build/default/demos/poker/ui/src"
export POKER_SERVER_PORT="8090"
# Optional Jev opponents: uncomment only to allow model requests.
# export TYPESAFE_API_KEY="your-local-typesafe-key"
# export JEV_MODEL="jev-latest"
# Optional server display settings (defaults shown):
export POKER_CARDS_FACE_UP="false"
export POKER_SHOW_JEV_DECISIONS="true"
# Export these in each terminal, or add them to the repository-root .envrc.
```

The same variables are listed in `demos/poker/.envrc.example`; merge them into an existing `.envrc` rather than replacing settings for other demos.

Build once and start the server:

```bash
pnpm poker:build
pnpm poker:serve
```

For development, use two terminals instead:

```bash
# Terminal 1: build the Melange client and native server on changes
pnpm poker:dune:watch

# Terminal 2: restart the native server when client assets change
pnpm poker:watch
```

Open http://localhost:8090. The server requires `POKER_DOC_ROOT`; it listens on `127.0.0.1:8090` by default. Set `POKER_SERVER_PORT` to change the port and `SERVER_INTERFACE=0.0.0.0` to listen on all interfaces.

The Linux launcher also provisions the opam/pnpm toolchain and starts both watchers:

```bash
./run-linux-demos.sh poker
```

## Jev opponents, privacy, and fallback

`TYPESAFE_API_KEY` is read only by the native Dream server. `JEV_MODEL` defaults to `jev-latest`. Stream `status` events include availability, model, opponent mode and `showJevDecisions`. `GET /api/poker/jev/status` remains as a small health/diagnostic endpoint with the same availability and model fields; it carries no gameplay. Neither endpoint, browser code, error events, or logs contain the API key. Do not put the key in committed files or expose it through a client-side environment variable.

For each computer turn, the native stream adapter constructs `JevDecision.snapshot` and `JevDecision.request` directly from the authoritative `PokerTypes.game` and `PokerEngine.legalOptions`. The browser sends only an opponent-mode intent, never a game snapshot or arbitrary TypeSafe payload. The upstream state contains exactly:

- the acting opponent's two hole cards and its cautious/balanced/assertive personality;
- public board and street, pot and betting limits, public stacks and commitments, dealer/blind position, player status, and public action history;
- price in big blinds, stack at risk, and break-even equity for the pot the actor can actually win (legal actions and exact chip targets are the Choice criteria);
- starting hand, current made hand and distinct unseen cards that would complete a straight or flush on the next street. Those cards are not guaranteed winners. No draw remains on the river.

The deck, undealt/future cards, the human's hole cards, every other opponent's hole cards, RNG state, and arbitrary client-supplied TypeSafe state are never accepted or transmitted upstream. The server evaluates the visible cards with `PokerHand`, never the actual runout.

One [TypeSafe request](https://docs.typesafe.ai/patterns/fan-out) asks independent questions against the same state. It requests an action Choice, a [Noul](https://docs.typesafe.ai/primitives/noul) on whether to fold when facing a price, and separate value and bluff Nouls when aggression is possible. Only multiple distinct non-shove targets need a sizing Choice. Opening bets consider one-third, half, three-quarters and full pot. With 40 in the pot and a 20 minimum, both engines choose from 30 and 40 rather than clamping to 20. Jev and local raises use half, three-quarters and full pot after calling, excluding sizes that collapse to the minimum or a shove. With little room left, the non-shove alternative splits the gap between minimum and all-in. A raise first calls, then adds the fraction of the resulting pot to the current wager. For example, facing 100 into a pot now containing 300, a half-pot raise goes to 300. An all-in is a separate action, not an accidental result of clamping.

`server/src/jev/JevPolicy.re` combines the answers. It can decline a poor price, or decline aggression unsupported by either value or bluff indications. Two local price limits protect low offsuit non-pairs against large preflop commitments and high-card calls without a direct straight/flush draw against pot-sized or larger bets. These cutoffs are heuristics, not a solver. A free check is never folded. The native engine validates the final action before applying it.

Two independent server environment variables control solo diagnostics. They are read at startup, not from the browser. Neither enables inference or changes what Jev sees.

- `POKER_CARDS_FACE_UP=true` reveals the live computer hands to **every solo player on that server** for testing. Leave it unset or `false` for normal play. Folded hands disappear from subsequent snapshots. Private tables always conceal opponents until an eligible showdown.
- `POKER_SHOW_JEV_DECISIONS=false` hides the decision log and suppresses `jevDecision` messages, without changing the selected engine. By default (`true`), the log is shown for solo play when a Jev key is configured.

The viewer's own cards are always included. Hidden hands carry just an empty `holeCards` array and a `holeCardCount` for the backs. All browser states have `deck: []`, `nextCard: 0`, and `rngSeed: 0`. The private native snapshot used to reject stale work never leaves the server.

The **Jev / Local** control is always available for local play, while Jev is disabled when not configured. A missing key, network/upstream error, malformed answer, or rejected illegal action produces one clearly identified local-rule decision after the visible thinking interval. Failed paid calls are not silently retried. Responses are accepted only while the hand number, acting seat, mode/transition epoch, and exact native snapshot still match; restart, mode changes, newer actions, and socket close make late work inert. When enabled, the rail shows the play separately from Jev's original action Choice, returned model, confidence and action probabilities. If policy changes the action, the event has `source: "policy"` and the rail identifies the adjustment. Neither hand assessments nor private cards enter that event. Confidence describes the Choice, not the probability of winning. Fallback decisions do not display fabricated Jev metadata or enter the Jev log. All chips are play chips only: there are no accounts, wagers, or cash value.

## Run with Docker

From the repository root:

```bash
# Optional: set these only if you intend to use Jev.
# export TYPESAFE_API_KEY="your-local-typesafe-key"
# export JEV_MODEL="jev-latest"
docker compose up poker-demo
```

Open http://localhost:8090. Compose starts a dedicated PostgreSQL 16 service, `poker-db`, on a private Unix socket without a network or published port. The game connects as `poker_app`, not the owner. No database password or hosted URL is needed. Jev settings are optional and come from the shell.

The named `poker-data` volume survives container replacement and ordinary `docker compose down`. Removing the volume deletes the games. The schema and runtime grants are initialized only on a fresh volume. To apply a later version of the schema to an existing local volume:

```bash
docker compose exec -T -u postgres poker-db psql -X -v ON_ERROR_STOP=1 -d poker < demos/poker/server/sql/poker.sql
```

## Test and build targets

```bash
# Native engine, Jev and WebSocket protocol suites
pnpm poker:test:unit

# Equivalent Dune targets
dune build @poker-app @poker-server
dune exec demos/poker/tests/native/poker_engine_test.exe
dune exec demos/poker/tests/native/jev_decision_test.exe
dune exec demos/poker/tests/native/poker_protocol_test.exe
```

The engine tests cover deck integrity, seven-card evaluation and ties, deterministic SSR/deal behavior, betting contributions, illegal under-raises, short all-ins, fold wins, automatic and paced all-in runouts, side pots, odd chips, chip conservation, equity against the seven-card evaluator, replay accuracy and folded-hand redaction. The separate Jev suite uses offline response fixtures to test privacy, legal choices, sizing, short calls, 75o facing a large raise, postflop folds, draws, decision attribution and malformed answers. It does not measure live Jev performance. The stream protocol suite checks public-state privacy, showdown eligibility, exact native snapshots, versioned action intents, direct native-to-Jev request construction, private seating, per-viewer redaction, host transfer and disconnects.

## Structure

```text
demos/poker/
  shared/js/          Poker types, evaluator, engine, and local decision rules
  shared/native/      Native copies of the same shared sources for Dream/tests
  ui/src/             Universal room, streamed client, cards, seats, controls, and responsive CSS
  server/src/         Dream SSR, solo and private WebSocket tables, and native Jev scheduling
  tests/native/       Dune/Alcotest engine, Jev validation, and stream protocol regressions
```

`PokerEngine` owns all state transitions on the native server and exposes `legalOptions`; human stream intents, Jev answers, and local computer decisions all go through the same `applyAction` validation. `server/src/protocol/PokerProtocol.ml` owns the versioned wire format, public privacy projection, exact native snapshots, and direct native-to-Jev adapter. `server/src/jev/JevDecision.ml` owns upstream question construction, answer validation, and chip sizing without duplicating betting or settlement rules. `server/src/PokerOwner.ml` owns admissions, viewer events, scheduling, cancellation, fallback, and next-hand timers. `server/src/PokerStream.ml` adapts the v1 socket and its transport lease. `server/src/PokerRealtime.ml` binds Dream participants to the same owner.
