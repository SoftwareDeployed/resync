# River Room poker demo

Texas Hold'em built with universal Reason React. Play solo against five computers or invite one to five friends to a human-only table. The native Dream server renders a deterministic lobby; the native engine shuffles and deals the first hand only after the player presses **Deal first hand**. In solo mode later hands deal automatically after a server-side 2.8-second result pause when the human and at least one opponent still have chips.

## Play with friends

Choose **Play with friends**, copy the invite link, and open it in another browser on the same site. Each person needs their own connection, not an account. The host deals the first hand with two to six players. After each result, the table deals again automatically after 2.8 seconds as long as two seated players have chips. The host can reopen the lobby between hands to cancel the pending deal, reset stacks and admit new players. Empty seats stay empty. The host passes to a remaining player on disconnect; departed seats fold on their turn unless already all-in. The last player returns to the lobby. Closing the final socket discards the table. A reload leaves the seat; these are not resumable sessions.

The server generates 144-bit random invitations. Treat the link as private: anyone with it can take a free lobby seat. The fragment is read by the client, removed from the address bar and sent through the existing same-origin socket, not in an HTTP request URL. Version 1 adds `host`, `join` (with `code`) and `leave`. Private `state` messages include `room` metadata. The server binds the seat to the connection and rotates the board positions into each viewer’s perspective before redacting all other private cards. No computer scheduler or Jev request runs at a private table. All players must reach the same Dream process.

## Turn clock and inactivity

The server gives a human player 30 seconds per turn. In the final 10 seconds the player can add up to 10 seconds at a time from a 30-second bank. Only time used past the normal deadline is debited. Refilling pauses for 60 seconds after a debit, then restores one second per 15 seconds of active play. The bank belongs to the connection and carries across hands. The server uses a monotonic clock, never a time or amount supplied by a client.

Everyone sees the remaining time and a warning in the final five seconds. Only the acting player receives the turn ID and bank balance. After a browser gesture, **Alerts on** plays a two-note warning for that player alone. Reduced motion keeps the countdown and color change without the pulse. The version 1 `time` intent takes the current `turn`; an accepted request broadcasts a `clock` event without replaying the deal.

Timeout folds the hand and marks the player as sitting out. Their future turns fold immediately. Solo play pauses, as does a private table with nobody active. **I’m back** sends `resume` without restoring folded cards. After 10 minutes without accepted player input, even in a lobby, Dream removes the seat and closes the socket with code 4001. Automatic deals, bot decisions, notices from other players and transport pings cannot keep it alive. Reloading opens a new session.

## Solo play

Each connection to `GET /api/poker/stream` starts at an independent WebSocket table with its own engine state, shuffled deck, RNG cursor, opponent mode, pending decision, and next-hand timer. A fresh random seed is selected for each connection, so the first hand is not repeated across reloads. There is no database. Solo players do not share state. The socket opens with `status` and `state` events. Version 1 browser intents are `deal`, `restart`, `mode` (`jev` or `local`), and `action` (`fold`, `check`, `call`, `bet`, `raise`, or `all_in`); server events are `status`, `state`, `thinking`, `jevDecision`, and `error`. All gameplay intents and transitions use this one socket. There is no per-decision HTTP endpoint and the browser never applies an engine transition locally.

The server paces Jev and local opponents independently on each turn. Routine preflop decisions take 1.85–3.45 seconds, the flop 2.3–4.2 seconds, and later streets 2.7–4.8 seconds. Large bets and decisions for the rest of a stack take 3.3–6.2 seconds. Only public betting information affects these targets. A Jev `thinking` event precedes its upstream request. Inference time counts toward the target, so slow responses and local fallbacks never add a second delay. The human turn clock starts only when the human can act. Restart and mode changes invalidate pending work, and closing the socket leaves a visible disconnected state—reload to connect a fresh table rather than silently falling back to browser-owned play.

The table supports preflop, flop, turn, and river betting; fold, check, call, bet, raise, and all-in actions; short and full all-ins; side pots; seven-card hand evaluation; split pots and odd chips; dealer and blind rotation; busted seats; repeated hands; and a full table restart. All five opponents can use TypeSafe Jev decision models through the native server, with deterministic local rules in `shared/js/PokerComputer.re` always available as a selectable mode and a transparent fallback. Jev is selected by default whenever the server reports it configured.

## Hand history, replay and all-ins

**Hand history** is available beside or below the live controls at private, Jev and local tables. Select a completed hand to step through its actions, jump to a street, scrub, or play it back. If the Jev panel is enabled, replay also shows the original model choice and any policy adjustment alongside the action. Local moves and fallbacks have no Jev annotation. The live table and turn timer continue. **Return to live table** jumps back to the controls on your turn. After losing your stack, choose **Review hands** before restarting.

The browser keeps completed hands only for the current table in memory. Restarting, leaving, or reloading clears them. There is no history API or shared archive. Only cards shown to that viewer at the end of a hand can appear in its replay. An opponent who folded remains hidden on every street, including after face-up testing.

When nobody can bet again, the server exposes the remaining contenders and deals one street every 2.8 seconds before settlement. This includes a covering stack that has matched the final all-in. Open calls or possible side-pot betting keep hands private. No human clock runs during the runout.

Percentages are showdown equity (ties split equally, not side-pot payout estimates). Known hands use exact enumeration from the flop onward. Preflop estimates use 4,096 deterministic samples. Replays use only the board up to that step and the hands eventually shown. Unknown active hands are sampled as random hands and labeled as estimates, not inferred from future cards or Jev confidence. Folded cards are excluded from the calculation.

### Storage boundary and future PostgreSQL backing

`PokerArchive.source` supplies a viewer's newest-first summaries and a cancellable read for a selected hand. `PokerReplay` consumes that interface, not live engine snapshots. The current `PokerHistory` recorder uses the authorized stream and `PokerArchive.memory`. Replay frames contain only the board through that step, public seat information, the action, pot and optional Jev attribution. Allowed pocket pairs appear once per hand, separate from the frames. The types contain no deck, seed, invite, or credentials.

For the future PostgreSQL implementation:

- Have the **native server** own game state and ordered actions. Use a durable game ID, hand number within that game and monotonic revision; a restart creates a new game. An invite is not a reader credential. Authenticate a reconnecting player and check their original seat membership on both list and detail reads.
- Commit each accepted transition, its private server checkpoint, and any settlement atomically with a revision guard and idempotency key. Persist pending deadlines so a new process can resume a runout or deal once. Do not keep a transaction open during Jev inference or while waiting on a player. Never restore authoritative state from browser history.
- Keep private cards and stock server-only. Project the permitted seats and cards for each viewer **before** serialization, including on historical reads. Query summaries separately from ordered detail; never grant the browser direct SQL access. Preserve native WebSockets and PostgreSQL `LISTEN`/`NOTIFY` for changes. Notifications should carry identifiers and revisions, not hands; catch up from committed rows after reconnecting.

This is an integration contract, not an active database or migration. No PostgreSQL connection is required for this version.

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

One [TypeSafe request](https://docs.typesafe.ai/patterns/fan-out) asks independent questions against the same state. It requests an action Choice, a [Noul](https://docs.typesafe.ai/primitives/noul) on whether to fold when facing a price, and separate value and bluff Nouls when aggression is possible. Only multiple distinct non-shove targets need a sizing Choice. Postflop targets are one-third, half, three-quarters and full pot, clamped to legal limits and deduplicated. A raise first calls, then adds the fraction of the resulting pot to the current wager. For example, facing 100 into a pot now containing 300, a half-pot raise goes to 300. An all-in is a separate action, not an accidental result of clamping.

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

Open http://localhost:8090. The service exports `POKER_DOC_ROOT=/workspace/_build/default/demos/poker/ui/src`, binds the server to `0.0.0.0`, and passes through `TYPESAFE_API_KEY` and `JEV_MODEL` from your shell without storing their values in Compose. No database is required.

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

`PokerEngine` owns all state transitions on the native server and exposes `legalOptions`; human stream intents, Jev answers, and local computer decisions all go through the same `applyAction` validation. `server/src/protocol/PokerProtocol.ml` owns the versioned wire format, public privacy projection, exact native snapshots, and direct native-to-Jev adapter. `server/src/jev/JevDecision.ml` owns upstream question construction, answer validation, and chip sizing without duplicating betting or settlement rules. `server/src/PokerStream.ml` owns per-connection scheduling, cancellation, fallback, and next-hand timers.
