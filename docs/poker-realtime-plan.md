# River Room: from heartbeat recovery to a shared Resync store

Goal: a lost connection must stop play and offer recovery. The longer-term target is one authenticated, server-authoritative poker subscription on the same Resync transport as other subscriptions in the app. No automatic resubmission of bets, no private table state in shared browser storage, and no changes to existing offline-first defaults.

**How to review:** A–D fix recovery on the bridge. E–F provide the shared lifecycle and private store policy. The framework work builds on [#22](https://github.com/SoftwareDeployed/resync/pull/22): **R1 (action identity) → Dream middleware split → R2 (execution guards) → R3 (event delivery) → G (Dream sessions) → H (poker server) → I (poker UI) → J (cutover)**. Checkboxes mark implemented tasks, not merged releases. The bridge that A–D built stayed in place until the cutover checks passed; J removes it.

## Review of the recommendation

- **Reuse the transport, not two socket owners.** `RealtimeClient.Socket` handles standalone queries. `StoreOffline.Synced` creates a `RealtimeClientMultiplexed.Multiplexed` handle; `QueryCache` supports either. A `make()` call creates a new owner, not a global singleton. The A–C `openStream` bridge was exclusive per endpoint and used the existing frame router, but it did not multiplex poker with store queries; J removes it. Share a handle explicitly within an authenticated scope. Do not pool connections by URL across identities.
- **A heartbeat is not room presence.** A browser can detect lost pongs before its WebSocket closes. That does not release a server seat. Dream's `handle_disconnect` runs on last-channel unsubscribe, not every departing socket. The video-chat demo uses per-peer channels. Reuse that pattern where appropriate, but guard replacement sockets and verify every cleanup path. The ten-minute player idle deadline, turn deadline, lobby grace period and connection lease are different clocks.
- **No persistence is not the same as no replay.** `StoreBuilder.buildSynced` selects IndexedDB; `StoreOffline` also tracks pending actions in memory and broadcasts across tabs. `RealtimeClientMultiplexed.sendAction` independently queues during disconnection and drains on open. `sendFrame` can already fail without queueing. A private online-only policy must cover all paths, not just the cache adapter. An absent ack means the outcome is unknown, not that the bet failed.
- **Reuse application hooks, not blind broadcasts.** Dream already has `resolve_subscription`, `load_snapshot`, mutation validation, `handle_mutation_without_db` and targeted broadcasts. R1 routes acks by the originating subscription and UUID. Only legacy mutations without a channel use the last selection. Explicitly bind session commands and replies to their authorized subscription. Do not put credentials into selection strings, channel names or request URLs. Only send viewer-projected data, including on initial load, reattach and replay.
- **Resync owns duplicate handling.** `StoreOffline` already generates UUIDs and retries ledger entries with the same `actionId`. Dream has SQL and in-memory mutation guards, but private commands and incoming events need the same framework guarantees. One bet may emit several different events. Retrying the bet must not apply it twice, and receiving a duplicate event must not hide the other events.
- **Keep game logic in poker.** `PokerRoom`, `PokerClock`, `PokerJournal`, `PokerSavedRoom`, `PokerSolo` and `PokerProtocol` own legal play, host transfer, idle policy, visibility, persistence and hand history. Do not generalize poker timers, implement a second game reducer or replace the journal with generic CRUD. Prefer a small opt-in `buildSynced` policy over another store runtime.

## Current stack

Merge in dependency order: [#13](https://github.com/SoftwareDeployed/resync/pull/13) → [#14](https://github.com/SoftwareDeployed/resync/pull/14) → [#16](https://github.com/SoftwareDeployed/resync/pull/16) → [#17](https://github.com/SoftwareDeployed/resync/pull/17) → [#18](https://github.com/SoftwareDeployed/resync/pull/18) → [#19](https://github.com/SoftwareDeployed/resync/pull/19) → [#20](https://github.com/SoftwareDeployed/resync/pull/20) → [#22](https://github.com/SoftwareDeployed/resync/pull/22) → [#25](https://github.com/SoftwareDeployed/resync/pull/25) → [#26](https://github.com/SoftwareDeployed/resync/pull/26) → [#27](https://github.com/SoftwareDeployed/resync/pull/27) → [#28](https://github.com/SoftwareDeployed/resync/pull/28) → [#29](https://github.com/SoftwareDeployed/resync/pull/29) → [#31](https://github.com/SoftwareDeployed/resync/pull/31) → [#32](https://github.com/SoftwareDeployed/resync/pull/32) → [#33](https://github.com/SoftwareDeployed/resync/pull/33) → [#34](https://github.com/SoftwareDeployed/resync/pull/34) → [#35](https://github.com/SoftwareDeployed/resync/pull/35) → [#36](https://github.com/SoftwareDeployed/resync/pull/36) → [#37](https://github.com/SoftwareDeployed/resync/pull/37) → [#38](https://github.com/SoftwareDeployed/resync/pull/38) → [#39](https://github.com/SoftwareDeployed/resync/pull/39) → [#40](https://github.com/SoftwareDeployed/resync/pull/40) → [#41](https://github.com/SoftwareDeployed/resync/pull/41) → `poker/retire-bridge` (draft). #13 supplies the generated `RouteHandles.Stream.href()` and Dream binding for poker as part of the six-demo router stack. #14 adds the corresponding edge transport inventory. Review A–D against #14, not against `main`, to exclude the earlier stack from the poker diff.

Do not replay [#7](https://github.com/SoftwareDeployed/resync/pull/7): its equity commit `82f8a2c` has the same stable patch ID as `800fcfb`, already merged through [#15](https://github.com/SoftwareDeployed/resync/pull/15). The older PR branch also carries unrelated pre-rebase history. No branch needs to be deleted or rewritten.

### A — `poker/realtime-session` → `feat/edge-transport-paths` · reusable transport bridge

- [x] Add `RealtimeClient.Socket.openStream` for an exclusive ordered session. Reuse URL construction, the current-socket guard, heartbeat, JSON decoder, `routeMessage` and cleanup. Do not send store selects or run the query readiness probe on this path.
- [x] Ping on open, then every five seconds. Count decoded pongs, not game traffic, as heartbeat responses on the session path. Notify the owner once on timeout, error or close, preserving close codes. Explicit disposal must not reconnect.
- [x] Add a store test for JSON whitespace, non-pong frames, timeout boundaries, one disconnect callback and state removal. Preserve existing query behavior.

### B — `poker/heartbeat-server` → A · backwards-compatible server

- [x] In `PokerProtocol.parse_frame`, distinguish transport ping from bounded versioned game intents. Reject extra ping fields. Preserve `parse_intent` for game-only callers.
- [x] Send pong through the ordered `PokerStream` writer without invoking the game engine, journal or `PokerClock.activity`. Test parsing in `poker_protocol_test.ml`.
- [x] Start a separate 15-second server lease only after the first ping. Expire a silent writer even without a close frame. Check the deadline before processing buffered input. Verify a replacement can reclaim the same host seat and a live duplicate is still refused (`persistence/session_test.ml`). Older non-pinging clients retain the original idle policy.
- [x] Before rollout, verify the full ten-minute player idle close with heartbeats running. Deploy B before clients that require pongs. The Chromium suite's slow check (`POKER_BROWSER_SLOW=1`) saw code 4001 after 602 s on one socket, with 121 pongs and no gap above 5.1 s.

### C — `poker/reconnect-ui` → B · consume the bridge

- [x] Add the Melange store dependency. Replace poker-owned WebSocket bindings with `openStream`; retain mount-aware `/api/poker/stream`, invite handling, restore-before-play, archive cleanup and the native SSR stub.
- [x] Keep the existing manual Reconnect action accessible when disconnected, including when the empty-stack dialog previously covered the controls. Preserve the idle-specific message for code 4001.
- [x] Pause the local server without closing the socket. Verify one Reconnect action, then resume and reconnect. Confirm the same private lobby invite, explicit leave across reload and the same hand and hole cards in a persisted solo game. Also check a fresh deal after reconnect in memory-only mode.
- [x] Exercise idle code 4001 and background-tab throttling in the browser. A 5 s tick with a strict >15 s threshold is not an exact 15 s deadline. Confirm no command is replayed after a lost acknowledgement. `demos/poker/tests/browser` pauses the server with an action in flight, freezes the tab past the threshold, and counts the frames sent after Reconnect, through the next deal.

### D — `poker/realtime-plan` → C · migration review and acceptance criteria

- [x] Document the differences between query, store and session transports, the two replay paths, and safe rollout boundaries.
- [x] Split the migration below into testable PRs. Keep independent equity/preflop changes, chat and router work out of this diff.

## Proposed migration (not part of the heartbeat fix)

### E — Unify socket lifecycle without changing the wire protocol · after D

- [x] Inventory `RealtimeClient.Socket`, `RealtimeClientMultiplexed`, `QueryCache` and `StoreOffline` callers. Extract one lifecycle owner used by both APIs; keep current public handles as adapters. Preserve `batch`, select deduplication, `custom`, `media`, ack/patch/snapshot routing and scoped `/readyz` behavior.
- [x] Expose one shared handle per app/session scope. Define who disposes it and when. Cancel readiness retries, listeners and timers on final release. Notify subscribers on timeout without waiting for close; ignore late events from replaced sockets. Distinguish manual recovery from automatic resubscription. This is `RealtimeClientMultiplexed.Owner` with `~owner` on `buildSynced`, `buildCrud` and the query cache ([#21](https://github.com/SoftwareDeployed/resync/issues/21)); recovery is a property of each subscription, and without an owner nothing changes.
- [x] Test two channels on one physical socket, one unsubscribe leaving its peer usable, last release, two isolated scopes, malformed input, stalled opening, background wake and reconnect without duplicate callbacks. Run store, query and video-chat regressions. The wake check is driven by a dispatched `visibilitychange` and verified listener counts, not by a real operating-system suspension.

### F — Add a private, online-only store policy · after E

- [x] Add an opt-in policy to `StoreBuilder.buildSynced` and its native interface. Keep existing defaults for `buildLocal`, `buildCrud` and offline-first `buildSynced`. Document valid combinations of authority, replay, storage and cross-tab behavior.
- [x] In `StoreOffline.Synced`, skip optimistic state changes, durable ledger, persisted snapshots, boot replay and BroadcastChannel for private sessions. Retain the last confirmed projection in memory. Never include private state in SSR hydration.
- [x] Reject sends until the session is attached. Use a non-queueing send, correlate acks by scope and action ID, and resolve pending callers once on ack, rejection, disconnect, timeout or disposal. Treat uncertain results as requiring a fresh snapshot, never a resend.
- [x] Test disconnect before send and after commit but before ack. Verify zero resends, zero IndexedDB writes, no tab broadcasts and no premature chip changes. Assert a normal todo store still persists and replays offline actions.

## Framework idempotency — before the poker migration

| Field | Created by | Purpose |
| --- | --- | --- |
| `actionId` | Resync store, once per logical dispatch | Idempotency key for a mutation or command. Retries keep it; a second deliberate dispatch gets a new key. |
| `eventId` | Event producer, once per emitted change | Identify a patch or custom event across fan-out, batching and redelivery. One action can produce many event IDs. |
| `sequence` / revision | Ordered session / authoritative state owner | Detect gaps and stale actions. Do not encode order into either ID or use arrival time as identity. |

The target is **one committed effect per authenticated key within the ledger's retention period**, not exactly-once WebSocket delivery. A missing acknowledgement is still an unknown outcome. An idempotency key is not authorization and does not make a stale bet safe to retry.

### R1 — Give all synced writes one identity contract · after F

- [x] In `StoreOffline.re` and `RealtimeClient.re`, reuse the existing opaque UUID `actionId` for both `mutation` and `command`. No new required builder option, second key, `UUID:sequence` suffix or application-generated IDs. Local-only stores stay local.
- [x] Validate supplied `actionId` values with one shared UUID parser on the client, at the edge and again in Dream. Require the exact 8-4-4-4-12 hex form, an assigned version (1–8) and the RFC 9562 variant. Reject malformed or missing keys before dispatch or ledger access. Never generate a replacement on retry. Compare UUIDs case-insensitively and echo the original spelling in acks.
- [x] Cover UUIDv4 and UUIDv7, case-only retries, non-strings, bad separators, version/variant errors, nil, whitespace and `UUID:sequence`. Assert rejected writes do not invoke handlers, enqueue retries or touch the database.
- [x] Preserve the ID through the offline-first ledger, retry, tab handoff and reconnect. Keep `PrivateOnline` memory-only and non-retrying, including the socket queue. Correlate acks with the originating subscription and pending ID; settle each caller once.
- [x] Document the wire contract in the store and Dream guides. Test two identical intentional dispatches, redelivery of one dispatch, duplicate and wrong-channel acks, and an uncertain private command followed by reconnect. Verify existing mutation frames and persisted UUIDs still work.

### Dream middleware split · [#26](https://github.com/SoftwareDeployed/resync/pull/26)

- [x] Separate frame decoding, dispatch, action execution, delivery, membership and connection lifetime. Characterize edge and WebSocket behavior before changing replay semantics.

### R2a — Share in-memory execution and replay · after the split

- [x] Use `In_memory_action_store` for no-DB handlers with one receipt table per middleware runtime. Give only the original caller the after-commit callback, including when an edge request races the socket. Cover cancellation, failed outcomes, `NoAck` and independent runtimes.

### R2b — Scope and persist execution guards · stacked on [#28](https://github.com/SoftwareDeployed/resync/pull/28)

- [x] Extend `Action_store` rather than adding a second ledger. Route Dream mutations, edge-forwarded mutations and authorized session commands through one claim/result contract. Retain the `Sql_action_store` transaction path and support existing custom stores.
- [x] Authenticate and authorize before looking up a result. Scope the key by server-resolved principal and resource, not socket ID or channel alone. Bind the operation kind and canonical payload fingerprint to that key. Reject a different request under the same key without exposing a prior result or retaining private payloads.
- [x] Concurrent duplicates share one execution. Return the original success or business rejection without repeating after-commit hooks or broadcasts. Define when a rolled-back claim may retry; never report an ambiguous commit as a known failure or success.
- [x] For PostgreSQL, atomically claim the key, apply the write and save its outcome in one transaction. Provide a migration and rollback path for generic and per-mutation ledgers, legacy rows and restricted runtime roles. Test with two connections, a dropped ack and a process restart on disposable local PostgreSQL.
- [x] Bound in-memory receipts and document retention for both backends. Keep the ordered session's last processed sequence independent of reply eviction. Persist it even for business rejections in PostgreSQL. Reject stale positions after eviction or restart; resync if the outcome is unavailable. Do not promise restart protection for memory-only stores.
- [x] Run the same duplicate, conflict, concurrent delivery, failure, scope-isolation and expiry cases against both backends. Verify `NoAck`, cancellation and late failures cannot repeat a committed effect or overwrite a successful receipt.

### R3 — Deduplicate inbound events per subscriber · stacked on [#29](https://github.com/SoftwareDeployed/resync/pull/29)

- [x] Assign `eventId` at the source of a change, including generated PostgreSQL notifications and Dream custom events. Preserve the ID through adapters, edge forwarding, batches and retransmission. Do not derive it from a row ID, payload, timestamp or `actionId`.
- [x] In `RealtimeClient.Socket.routeMessage`, deliver each identified patch/custom event once per active subscription within a bounded window. Isolate viewers and channels; preserve every legitimate listener on a shared socket. Keep snapshots, acks, heartbeats and legacy frames without IDs on their existing paths.
- [x] Retain deduplication state across transport reconnects for a live subscription, release it on disposal or identity change, and use an authoritative snapshot when a revision gap cannot be repaired. Document the limits for unversioned sources. Deploy compatible readers before requiring IDs from producers.
- [x] Test duplicate events within and across batches, two different events from one action, identical payloads with distinct IDs, two listeners on one channel, reconnect, disposal, scope replacement and legacy frames. Run schema codegen, store, query and video-chat regressions.

## Review follow-up — before G

CodeRabbit reviewed each PR from #13 to #31 against its own base. The answers land once, on top of [#31](https://github.com/SoftwareDeployed/resync/pull/31), so no reviewed branch is rewritten. Each commit names the PR it answers and can be cherry-picked into that PR if it has to merge alone. Verify a finding against the stack tip before changing code; a declined finding gets its reason on the review thread.

### RF — `resync/review-followup` → [#31](https://github.com/SoftwareDeployed/resync/pull/31)

- [x] Router and demos: non-root storefront routing and the video-chat room fallback (#13); the poker transport deadline, journal waits and on-time pings (#17); focus after the overlay unmounts (#18); attach credentials in frame-preview logs (#19).
- [x] Store client: page-hide listeners (#16, already fixed by #20); batch routing after close and disposed callbacks in acknowledgement fan-out (#20, the fan-out was already replaced by #28); side-effect ownership after a command settles (#22); canonical channel form and pruned versus never-persisted actions (#28); recovery order before command-ready observers (#31).
- [x] Dream middleware: legacy text-ledger receipts and the rejection acknowledgement before close (#25); cancellation of the original caller (#27); the channel on malformed-action rejections (#28); bounded no-DB replay as a documented, configurable compatibility change and a restored cursor after a replayed acknowledgement (#29).
- [x] Rerun the framework, poker, PostgreSQL and Chromium checks on the combined branch. The router Chromium suite needs a running ecommerce server and database and was not part of this run.

## Poker integration

### G — Bind Dream subscriptions to participants · stacked on [#34](https://github.com/SoftwareDeployed/resync/pull/34)

- [x] Add opt-in attach/detach lifecycle in `Realtime_membership` and `Realtime_connection`, wired through `Middleware.create`. Bind a server-assigned session generation to connection and subscription. Keep `handle_disconnect` last-channel semantics for existing callers.
- [x] Route authorized commands and replies by explicit subscription, not list order. Preserve old single-channel clients. Keep credentials out of `select`. Before enabling private attach, skip or redact credential-bearing frame previews before dispatch and verify that a test credential is absent from captured Dream middleware logs for both accepted and rejected attach frames. Deliver targeted snapshots and use R3 for private events.
- [x] Apply R1 UUID validation to incoming commands before invoking the shared R2 guard. Keep attachment generation and sequence checks separate. Return the authorized scope's last processed position on attach so a replacement client can continue from it. Test lost acks, duplicate success and rejection, conflicting payloads and more than 4,096 commands without disconnecting sibling subscriptions.
- [x] Expire dead connections with a server-side lease independent of player actions. Handle unsubscribe, receive EOF, failed send and expiry idempotently. A late disconnect must not evict a newer attachment. Do not silently drop session-control messages under backpressure; require resync on loss.
- [x] Test two participants in one room, two channels on one socket, one leaving, a delayed old close, a failed attach, lease expiry and a surviving sibling subscription. Verify last-channel callbacks still fire once.

The application opts in with `~participants` on `Middleware.create` or `Server_builder.with_middleware`; the API and its guarantees are in the [Dream guide](reason-realtime.dream-middleware.md#private-subscriptions). The PostgreSQL cases exercise the shared guard; participant delivery over a socket backed by PostgreSQL is covered with the poker server in H.

### G follow-up — Read heartbeats while a command runs · stacked on [#41](https://github.com/SoftwareDeployed/resync/pull/41)

Found by the review of [#35](https://github.com/SoftwareDeployed/resync/pull/35): a participant socket did not read the next frame until the current handler had finished. A command that outlasted the lease left the client's pings unread, and the server closed a live client with 4000.

- [x] Read without waiting for the running handler. Answer a ping at once while other work is unfinished. Keep every other input, and the end of input, in arrival order.
- [x] Bound the waiting inputs: stop reading at 32 inputs or 1 MiB, and end the reader as soon as the socket stops.
- [x] Test through the real handler: every accepted spelling of a ping during a command longer than three lease periods, input order, both marks, and lease expiry with a full buffer.

Not changed: a socket without participants still reads one input at a time. It has no lease, but its client waits for a pong behind a slow mutation and gives up after 15 s.

### H — Adapt the poker server to `/_events` · stacked on [#35](https://github.com/SoftwareDeployed/resync/pull/35)

- [x] Extract transport-independent session operations from `PokerStream.handler`. Mount Dream realtime and readiness routes alongside the existing endpoint with the same origin and mount-path rules. Use a single game owner and journal across both entry points; no dual application of commands.
- [x] Authenticate restore/join before returning a playable snapshot. Bind commands to the server-resolved seat, hand and turn/revision; reject stale, duplicate and out-of-order actions. Validate legal moves even if controls are disabled. Acknowledge durable effects only after the journal confirms them.
- [x] Supply R2 with the game and authenticated seat occupancy (not just the seat number). Integrate the receipt into the same transaction as `river_room.save`; do not commit a separate middleware receipt before the journal write. Keep the journal operation ID for retries of one database write. Test a lost ack, reattach, restart and replacement occupant: one bet, one debit, no prior occupant's result.
- [x] Reuse `PokerRoom.broadcast` and `PokerProtocol` projections per viewer. Deliver clock, AI, archive and replay events only to eligible attachments. Never send the native checkpoint, hidden cards, deck, RNG or another participant's credentials. Keep solo mode and memory-only tables working.
- [x] Test two private seats, reconnect/host handoff, action races, timeout vs. bet, guest grace, failed commit, restart, explicit leave and seat replacement. Compare projected frames across both transports. Run persistence tests against disposable **local** PostgreSQL only.

`PokerOwner` holds the session operations. Until J, `PokerStream` (bridge) and `PokerRealtime` (`/_events`) were both adapters over it; J leaves `PokerRealtime` as the only one. The frames, reasons and provisioning are in the [poker README](../demos/poker/README.md#realtime-poker). The tests drive the real Dream handlers over in-process WebSocket pairs; a real network upgrade through the production server is exercised by the Chromium suite in I, and the mount prefix in J.

### CS — Attach private stores to server sessions · stacked on [#36](https://github.com/SoftwareDeployed/resync/pull/36)

The client half of G. Framework only; poker uses it in I. The API is in the [store guide](universal-reason-react.store.md#attaching-a-private-binding).

- [x] Add an optional `session` to `PrivateOnline` stores built with `buildSynced`. After `select`, send exactly one `attach` with the application's payload; never queue, retry or reattach automatically. Without a session the select-only protocol is unchanged.
- [x] Gate the binding on the first accepted snapshot: until then nothing is confirmed, no command is accepted and no custom event is delivered. Seed the command position from the envelope's `lastProcessed` and never lower it.
- [x] Hand an envelope credential to `onCredential` before the view is tested, also when the view is stale or rejected, so a replacement credential sent just before `replaced` is not lost. Keep it out of store state, events, serialized snapshots and logs.
- [x] End a binding once, with its own reason: the server's scoped error, `transport`, `timeout` (no ack, or no accepted view within 15 s of attach, even with pongs) or `disposed`. Settle outstanding commands as unknown and never resend them. Leave sibling stores and queries on the same owner working.
- [x] Test frame order and count on already-open and newly opened sockets, positions up to 2^53 − 1, credential rotation before `replaced`, every ending with a command outstanding, disposal from inside status and end callbacks, and a sibling store and query surviving each ending.

### AV — Show the sender its view before the `ok` ack · stacked on [#37](https://github.com/SoftwareDeployed/resync/pull/37)

Found when a browser first drove the poker server on `/_events`: the participant runtime acked a command and only then sent the sender's refreshed snapshot. A client that acted on the ack still held the old revision, and its next command was rejected as stale.

- [x] For the sending binding, deliver the output a command queued (refreshed snapshot, events) before its `ok` ack. Keep `ack ok` before the terminal when a command ends its own binding, leave error acks as they are, and still send `ack ok` before `resync` when publication fails after the commit.
- [x] Assert the order in the participant tests and in the poker server's native and PostgreSQL suites, including two commands sent back to back.

### WS — Pin the WebSocket frame-queue fix · stacked on [#38](https://github.com/SoftwareDeployed/resync/pull/38)

Found by the first browser runs on `/_events`: the server acted on a command only when the client's next frame arrived. The cause is in `httpun-ws` 0.2.0, which Dream uses to read WebSocket frames. Only the first two frames of one socket read reach the application, and the connection then stays one frame behind. Every Dream WebSocket endpoint is exposed, the bridge included. `/_events` hits it at almost every attach, because the client sends `ping`, `select` and `attach` together. The native suites use in-process streams and cannot see it.

- [x] Pin `httpun-ws` in `dune-project` to upstream `master` plus the fix proposed in [anmonteiro/httpun-ws#83](https://github.com/anmonteiro/httpun-ws/pull/83). Remove the pin when a release contains the fix.
- [x] Add a test that feeds several frames in one read and fails on the unpinned library.
- [x] Document the symptom and how to apply the pin to an existing switch.

Servers must be rebuilt with the pinned library before any client uses `/_events`. Results for I and J hold only with it.

### I — Move the UI to the shared store · stacked on [#39](https://github.com/SoftwareDeployed/resync/pull/39)

This section records the rollout stage. J removed the bridge, the rollout flag and the per-transport scenarios it mentions.

- [x] Define `PokerStore` with `buildSynced` and the private policy. Map authoritative snapshots to visible state, typed commands to mutations, and clocks/AI/replay to scoped events. Drive `HomePage` connectivity from the store. Keep presentation state local. The module is `PokerClientStore` (the server already has a `PokerStore`); `PokerDriver` picks the bridge or the store for the page.
- [x] Use normal store dispatch and subscriptions. Initialize the shared store's command sequence from the authorized attachment. No poker-owned ID generator, retry loop or seen-event cache. Verify a duplicated frame cannot apply chips twice, two legitimate events from one hand both render, and a second click on an expired turn is rejected even with a fresh ID.
- [x] Distinguish connecting, restoring, playable, disconnected and expired. Suppress placeholder lobby data and controls until authenticated. Keep the resume secret tab-local, clear it on revocation, and do not retry rejected restores indefinitely. Never replay a bet.
- [x] Switch one client at a time behind a rollout flag. Test independent browsers and same-origin tabs, SSR hydration, loss while acting, temporary network loss, return from sleep, manual reconnect, archive ownership and an unrelated query sharing the connection. Assert one socket and no private state leakage. The flag is `POKER_TRANSPORT=resync` on the server and `sessionStorage["poker.transport"]` per tab; the default stays `bridge`. Archive ownership is asserted in the server suites of H; the browser checks that the action history survives a restore.

Not covered: the order of thinking events from a model-backed opponent (the suite's local opponent emits none, so only a synthetic check exists); a real operating-system suspension; a real Worker in front of the server. Two visible differences from the bridge remain. A denied invite from an ordinary lobby ends in the recovery shell with Reconnect, where the bridge shows a notice and stays. An invite at page load keeps a saved seat when the join is denied, where the bridge discards it. A rejection is not shown while the player is sitting out, on either transport; that was already the case on the bridge.

### J — Cut over and retire the bridge · stacked on [#40](https://github.com/SoftwareDeployed/resync/pull/40)

The proofs and the runbook are [#41](https://github.com/SoftwareDeployed/resync/pull/41). The removal is the draft pull request on top of it.

- [x] Verify root and mounted deployments. Coordinate router manifest and Worker path changes with the router stack. Check that a pong comes from the intended endpoint; an edge-only auto-response does not establish origin or game-session health. Done locally: a native test starts the real server at the root and under `/demos/poker`, the Chromium suite loads the page through a prefix-stripping proxy on both transports, the generated inventory lists `/_events` as a WebSocket route, and on an idle socket the pongs stop and the client reports its ping timeout while the server is paused.
- [ ] Repeat the pong check in staging behind the real Worker, with the Worker running and only Dream paused. The steps are in [`cloudflare-containers.md`](cloudflare-containers.md#poker-websockets). Nothing in this repository can run it.
- [ ] Compare attach failures, timeouts, duplicate commands and successful restores without logging private frames. Keep the old server route through the supported old-client window. Roll back by switching clients back first, not by dropping an active server route. This happens during the rollout, before the removal below merges. The order, the comparisons and the rollback are in the cutover runbook of the poker README as of #41; the removal shortens it to [Cutover history](../demos/poker/README.md#cutover-history). Deploy a server built with the `httpun-ws` pin (WS) before any tab opts in.
- [x] After parity and the compatibility window, remove `/api/poker/stream`, unused `openStream` code and redundant socket handlers. Preserve game rules, credentials, journal format and replay history. Update demo and framework guides and rerun the full matrix. This change does the removal: the route and `PokerStream`, the page's bridge driver and `PokerStreamClient`, the rollout flag, and `RealtimeClient.Socket.openStream`, which was a public function (see the [store guide](universal-reason-react.store.md)). The bridge-only assertions that still matter were ported to `/_events` first. **Do not merge it until the two boxes above are ticked.**

## Verification commands

Run from the repository root with the project toolchain. Building a browser target is **not** executing it.

```sh
# R1–R3 and G: framework regressions
dune exec packages/universal-reason-react/store/test/store_runtime_test.exe
dune exec packages/reason-realtime/dream-middleware/test/dream_middleware_test.exe
dune runtest packages/reason-realtime/cloudflare/test
dune exec packages/realtime-schema/test/realtime_schema_codegen_test.exe
# Only with DB_URL pointing to a disposable local PostgreSQL database:
dune exec packages/reason-realtime/pgnotify-adapter/test/pgnotify_adapter_test.exe
pnpm run store:test:browser
pnpm run video-chat:test:browser

# R2b: private disposable PostgreSQL, no DB_URL or application schema needed.
# Run as non-root with initdb, pg_ctl and psql on PATH.
testdir=packages/reason-realtime/dream-middleware/test
dune build "$testdir/scoped_postgres_test.exe"
bash "$testdir/postgres/run.sh" "_build/default/$testdir/scoped_postgres_test.exe"

# H–J: poker parity and cutover
dune build @poker-app @poker-server
dune runtest demos/poker/tests/native
# Only with POKER_TEST_DB_URL pointing to an initialized disposable local DB
# (poker.sql plus the scoped ledger; see demos/poker/README.md):
dune exec demos/poker/tests/native/persistence/session_test.exe
dune exec demos/poker/tests/native/persistence/owner_test.exe

# C and I: poker in Chromium (fixed loopback port 9865, memory mode, local opponent)
dune build --build-dir _build_browser_tests @poker-browser-tests
node ./_build_browser_tests/default/demos/poker/tests/browser/dist/demos/poker/tests/browser/PokerBrowserTest.mjs
# Add POKER_TEST_DB_URL (same disposable DB) for seat, hand and card restoration.
# Add POKER_BROWSER_SLOW=1 for the real ten-minute idle close.
# The server needs the httpun-ws pin (WS). A POKER_BROWSER_FILTER that matches no scenario fails the run.
```

For C and I also test an actual browser against a local table: stop server processing without closing its socket, observe the timeout, resume the server, reconnect and verify a new playable state. In a persisted private game, check seat ownership and hand history, not merely the presence of an open socket.
