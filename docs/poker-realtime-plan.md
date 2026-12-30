# River Room: from heartbeat recovery to a shared Resync store

Goal: a lost connection must stop play and offer recovery. The longer-term target is one authenticated, server-authoritative poker subscription on the same Resync transport as other subscriptions in the app. No automatic resubmission of bets, no private table state in shared browser storage, and no changes to existing offline-first defaults.

**How to review:** read A → D bottom-up. These are the current change set, not a claim that the store migration is complete. Checkboxes mark implemented tasks, not merged releases. E → J are proposed follow-up PRs. Each builds on the previous one unless noted. Do not remove the working endpoint until the replacement passes the cutover checks.

## Review of the recommendation

- **Reuse the transport, not two socket owners.** `RealtimeClient.Socket` handles standalone queries. `StoreOffline.Synced` creates a `RealtimeClientMultiplexed.Multiplexed` handle; `QueryCache` supports either. A `make()` call creates a new owner, not a global singleton. The A–C `openStream` bridge is exclusive per endpoint and uses the existing frame router, but it does not multiplex poker with store queries. Share a handle explicitly within an authenticated scope. Do not pool connections by URL across identities.
- **A heartbeat is not room presence.** A browser can detect lost pongs before its WebSocket closes. That does not release a server seat. Dream's `handle_disconnect` runs on last-channel unsubscribe, not every departing socket. The video-chat demo uses per-peer channels. Reuse that pattern where appropriate, but guard replacement sockets and verify every cleanup path. The ten-minute player idle deadline, turn deadline, lobby grace period and connection lease are different clocks.
- **No persistence is not the same as no replay.** `StoreBuilder.buildSynced` selects IndexedDB; `StoreOffline` also tracks pending actions in memory and broadcasts across tabs. `RealtimeClientMultiplexed.sendAction` independently queues during disconnection and drains on open. `sendFrame` can already fail without queueing. A private online-only policy must cover all paths, not just the cache adapter. An absent ack means the outcome is unknown, not that the bet failed.
- **Reuse application hooks, not blind broadcasts.** Dream already has `resolve_subscription`, `load_snapshot`, mutation validation, `handle_mutation_without_db` and targeted broadcasts. Today the middleware uses the most recent channel for some replies, and the multiplexed client fans out acks. Explicitly bind session commands and replies to their authorized subscription. Do not put credentials into selection strings, channel names or request URLs. Only send viewer-projected data, including on initial load, reattach and replay.
- **Keep game logic in poker.** `PokerRoom`, `PokerClock`, `PokerJournal`, `PokerSavedRoom`, `PokerSolo` and `PokerProtocol` own legal play, host transfer, idle policy, visibility, persistence and hand history. Do not generalize poker timers, implement a second game reducer or replace the journal with generic CRUD. Prefer a small opt-in `buildSynced` policy over another store runtime.

## Current stack

Merge in dependency order: [#13](https://github.com/SoftwareDeployed/resync/pull/13) → [#14](https://github.com/SoftwareDeployed/resync/pull/14) → [#16](https://github.com/SoftwareDeployed/resync/pull/16) → [#17](https://github.com/SoftwareDeployed/resync/pull/17) → [#18](https://github.com/SoftwareDeployed/resync/pull/18) → [#19](https://github.com/SoftwareDeployed/resync/pull/19). #13 supplies the generated `RouteHandles.Stream.href()` and Dream binding for poker as part of the six-demo router stack. #14 adds the corresponding edge transport inventory. Review A–D against #14, not against `main`, to exclude the earlier stack from the poker diff.

Do not replay [#7](https://github.com/SoftwareDeployed/resync/pull/7): its equity commit `82f8a2c` has the same stable patch ID as `800fcfb`, already merged through [#15](https://github.com/SoftwareDeployed/resync/pull/15). The older PR branch also carries unrelated pre-rebase history. No branch needs to be deleted or rewritten.

### A — `poker/realtime-session` → `feat/edge-transport-paths` · reusable transport bridge

- [x] Add `RealtimeClient.Socket.openStream` for an exclusive ordered session. Reuse URL construction, the current-socket guard, heartbeat, JSON decoder, `routeMessage` and cleanup. Do not send store selects or run the query readiness probe on this path.
- [x] Ping on open, then every five seconds. Count decoded pongs, not game traffic, as heartbeat responses on the session path. Notify the owner once on timeout, error or close, preserving close codes. Explicit disposal must not reconnect.
- [x] Add a store test for JSON whitespace, non-pong frames, timeout boundaries, one disconnect callback and state removal. Preserve existing query behavior.

### B — `poker/heartbeat-server` → A · backwards-compatible server

- [x] In `PokerProtocol.parse_frame`, distinguish transport ping from bounded versioned game intents. Reject extra ping fields. Preserve `parse_intent` for game-only callers.
- [x] Send pong through the ordered `PokerStream` writer without invoking the game engine, journal or `PokerClock.activity`. Test parsing in `poker_protocol_test.ml`.
- [x] Start a separate 15-second server lease only after the first ping. Expire a silent writer even without a close frame. Check the deadline before processing buffered input. Verify a replacement can reclaim the same host seat and a live duplicate is still refused (`persistence/session_test.ml`). Older non-pinging clients retain the original idle policy.
- [ ] Before rollout, verify the full ten-minute player idle close with heartbeats running. Deploy B before clients that require pongs.

### C — `poker/reconnect-ui` → B · consume the bridge

- [x] Add the Melange store dependency. Replace poker-owned WebSocket bindings with `openStream`; retain mount-aware `/api/poker/stream`, invite handling, restore-before-play, archive cleanup and the native SSR stub.
- [x] Keep the existing manual Reconnect action accessible when disconnected, including when the empty-stack dialog previously covered the controls. Preserve the idle-specific message for code 4001.
- [x] Pause the local server without closing the socket. Verify one Reconnect action, then resume and reconnect. Confirm the same private lobby invite, explicit leave across reload and the same hand and hole cards in a persisted solo game. Also check a fresh deal after reconnect in memory-only mode.
- [ ] Exercise idle code 4001 and background-tab throttling in the browser. A 5 s tick with a strict >15 s threshold is not an exact 15 s deadline. Confirm no command is replayed after a lost acknowledgement.

### D — `poker/realtime-plan` → C · migration review and acceptance criteria

- [x] Document the differences between query, store and session transports, the two replay paths, and safe rollout boundaries.
- [x] Split the migration below into testable PRs. Keep independent equity/preflop changes, chat and router work out of this diff.

## Proposed migration (not part of the heartbeat fix)

### E — Unify socket lifecycle without changing the wire protocol · after D

- [ ] Inventory `RealtimeClient.Socket`, `RealtimeClientMultiplexed`, `QueryCache` and `StoreOffline` callers. Extract one lifecycle owner used by both APIs; keep current public handles as adapters. Preserve `batch`, select deduplication, `custom`, `media`, ack/patch/snapshot routing and scoped `/readyz` behavior.
- [ ] Expose one shared handle per app/session scope. Define who disposes it and when. Cancel readiness retries, listeners and timers on final release. Notify subscribers on timeout without waiting for close; ignore late events from replaced sockets. Distinguish manual recovery from automatic resubscription.
- [ ] Test two channels on one physical socket, one unsubscribe leaving its peer usable, last release, two isolated scopes, malformed input, stalled opening, background wake and reconnect without duplicate callbacks. Run store, query and video-chat regressions.

### F — Add a private, online-only store policy · after E

- [ ] Add an opt-in policy to `StoreBuilder.buildSynced` and its native interface. Keep existing defaults for `buildLocal`, `buildCrud` and offline-first `buildSynced`. Document valid combinations of authority, replay, storage and cross-tab behavior.
- [ ] In `StoreOffline.Synced`, skip optimistic state changes, durable ledger, persisted snapshots, boot replay and BroadcastChannel for private sessions. Retain the last confirmed projection in memory. Never include private state in SSR hydration.
- [ ] Reject sends until the session is attached. Use a non-queueing send, correlate acks by scope and action ID, and resolve pending callers once on ack, rejection, disconnect, timeout or disposal. Treat uncertain results as requiring a fresh snapshot, never a resend.
- [ ] Test disconnect before send and after commit but before ack. Verify zero resends, zero IndexedDB writes, no tab broadcasts and no premature chip changes. Assert a normal todo store still persists and replays offline actions.

### G — Bind Dream subscriptions to participants · after E, before H

- [ ] Add opt-in attach/detach lifecycle in `packages/reason-realtime/dream-middleware/src/middleware.ml`. Bind a server-assigned session generation to connection and subscription. Keep `handle_disconnect` last-channel semantics for existing callers.
- [ ] Route authorized commands and replies by explicit subscription, not list order. Preserve old single-channel clients. Scope deduplication and ack delivery to the caller; support targeted initial snapshots and custom events. Use private attach frames rather than logging credentials in `select`.
- [ ] Expire dead connections with a server-side lease independent of player actions. Handle unsubscribe, receive EOF, failed send and expiry idempotently. A late disconnect must not evict a newer attachment. Do not silently drop session-control messages under backpressure; require resync on loss.
- [ ] Test two participants in one room, two channels on one socket, one leaving, a delayed old close, a failed attach, lease expiry and a surviving sibling subscription. Verify last-channel callbacks still fire once.

### H — Adapt the poker server to `/_events` · after F and G

- [ ] Extract transport-independent session operations from `PokerStream.handler`. Mount Dream realtime and readiness routes alongside the existing endpoint with the same origin and mount-path rules. Use a single game owner and journal across both entry points; no dual application of commands.
- [ ] Authenticate restore/join before returning a playable snapshot. Bind commands to the server-resolved seat, hand and turn/revision; reject stale, duplicate and out-of-order actions. Validate legal moves even if controls are disabled. Acknowledge durable effects only after the journal confirms them.
- [ ] Reuse `PokerRoom.broadcast` and `PokerProtocol` projections per viewer. Deliver clock, AI, archive and replay events only to eligible attachments. Never send the native checkpoint, hidden cards, deck, RNG or another participant's credentials. Keep solo mode and memory-only tables working.
- [ ] Test two private seats, reconnect/host handoff, action races, timeout vs. bet, guest grace, failed commit, restart, explicit leave and seat replacement. Compare projected frames across both transports. Run persistence tests against disposable **local** PostgreSQL only.

### I — Move the UI to the shared store · after H

- [ ] Define `PokerStore` with `buildSynced` and the private policy. Map authoritative snapshots to visible state, typed commands to mutations, and clocks/AI/replay to scoped events. Drive `HomePage` connectivity from the store. Keep presentation state local.
- [ ] Distinguish connecting, restoring, playable, disconnected and expired. Suppress placeholder lobby data and controls until authenticated. Keep the resume secret tab-local, clear it on revocation, and do not retry rejected restores indefinitely. Never replay a bet.
- [ ] Switch one client at a time behind a rollout flag. Test independent browsers and same-origin tabs, SSR hydration, loss while acting, temporary network loss, return from sleep, manual reconnect, archive ownership and an unrelated query sharing the connection. Assert one socket and no private state leakage.

### J — Cut over and retire the bridge · after I

- [ ] Verify root and mounted deployments. Coordinate router manifest and Worker path changes with the router stack. Check that a pong comes from the intended endpoint; an edge-only auto-response does not establish origin or game-session health.
- [ ] Compare attach failures, timeouts, duplicate commands and successful restores without logging private frames. Keep the old server route through the supported old-client window. Roll back by switching clients back first, not by dropping an active server route.
- [ ] After parity and the compatibility window, remove `/api/poker/stream`, unused `openStream` code and redundant socket handlers. Preserve game rules, credentials, journal format and replay history. Update demo and framework guides and rerun the full matrix.

## Verification commands

Run from the repository root with the project toolchain. Building a browser target is **not** executing it.

```sh
dune build @poker-app @poker-server @store-browser-tests
dune runtest demos/poker/tests/native
dune exec packages/reason-realtime/dream-middleware/test/dream_middleware_test.exe
pnpm run store:test:browser
pnpm run video-chat:test:browser
# Only with POKER_TEST_DB_URL pointing to an initialized disposable local DB:
dune exec demos/poker/tests/native/persistence/session_test.exe
```

For C and I also test an actual browser against a local table: stop server processing without closing its socket, observe the timeout, resume the server, reconnect and verify a new playable state. In a persisted private game, check seat ownership and hand history, not merely the presence of an open socket.
