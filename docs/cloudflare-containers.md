# Running Resync behind a path-based Cloudflare Worker

Use the same OCaml executable on ordinary hosts and in Cloudflare Containers.
`RESYNC_CLOUDFLARE` is a server startup setting, not a browser toggle.

| Server environment | Behaviour |
| --- | --- |
| Unset or `false` | Native Dream routes, including normal redirects. Ignore any leftover edge token. |
| `true` | Handle the SDK's internal startup probe without running the homepage and close the proxy connection after a 303. Direct realtime remains the default. |

Other values are configuration errors. Export the setting in the server process
or set it in the container environment. Restart the affected app after changing it;
no rebuild is required. Drain in-memory poker/video rooms first. The flag does not
publish routes, enable a paid service, or change database settings.

Set the existing document root, bind interface and port variables as usual.
For example, River Room uses:

```sh
SERVER_INTERFACE=0.0.0.0
POKER_SERVER_PORT=8080
POKER_DOC_ROOT=/app/demos/poker/ui/src
RESYNC_CLOUDFLARE=true
RESYNC_BASE_PATH=/demos/poker
```

By default the edge routes the mount and its descendants to the same named
container. Remove **only** the mount segment before forwarding. Preserve the
public Host and Origin, request body, query string and WebSocket upgrade.
For example, `/demos/poker/_events` reaches Dream at
`/_events`. No change to Dream's route definitions is required.
Do not forward arbitrary ports, cross-origin WebSockets or test-only endpoints.
Private poker tables live in the Dream process, not the Worker. Route every
poker socket to that same named instance. The invite is a URL fragment; the
browser transmits it inside the socket. Do not log WebSocket messages or
poll a sleeping container. Restarting it discards active tables.

Leave `RESYNC_BASE_PATH` unset for root hosting. A regular reverse proxy can
use it with `RESYNC_CLOUDFLARE=false`; it is not a hosting signal. If set, use
slash-separated ASCII letters, numbers, underscores and hyphens. This is a
deployment prefix, not an application route or database key. The universal
router publishes the mount with its hydration state and resolves stylesheet,
module and navigation URLs under it. Use `UniversalRouter.publicPath` for
other root-relative resources, form actions, HTTP redirects and socket paths.
Readiness probes target the sibling of the mounted `_events` endpoint.
The mounted storefront links to the chat app under the sibling `llm-chat` path.

## Chat sessions

The chat remembers each visitor as a guest, in a session cookie of its own. It
no longer reads `X-Resync-Visitor`. Before you deploy it, apply
[`sessions.sql`](../packages/universal-reason-react/auth/sql/sessions.sql) to its
database. Then let the edge

- pass the cookies whose names start with `__Host-llm-chat.session` to Dream, and
  `Set-Cookie` back. They are valid for the whole host, so do not pass those of
  other applications;
- let `POST /start`, `POST /share/*`, `POST /shared/*/fork` and `POST /auth/*`
  through.

## Poker WebSockets

Deploy the generated matcher, `routes.json`, `transport.json` and Worker
configuration at the same revision. Poker registers `GET /_events` as a
WebSocket. Forward the **whole socket** (e.g. `/demos/poker/_events` →
`/_events`) to the table's named Dream instance.
Never send it to the optional snapshot hub, even for a socket that also
subscribes to public status. The stateless edge transport refuses private
selections. `RealtimeHub` can answer pings itself; its pong proves nothing
about Dream or the game session.

At root and under `/demos/poker`, the native deployment test checks the
server-rendered mount marker (absent at root), asset references, upstream
asset and readiness routes, and the WebSocket upgrade. It does not run
the hydrated page's socket or readiness requests.

The local poker Chromium suite runs the hydrated page through a loopback
proxy that strips `/demos/poker`. It checks mounted assets, the WebSocket
upgrade, the sibling readiness probe and a confirmed solo deal. In a
separate idle test, pausing Dream stops application pongs, the client times out without any
command pending, and manual reconnect works after Dream resumes. This
does not establish pong origin behind a Worker.

Before rollout, test through the real staging Worker with
an idle, connected seat confirmed saved at a PostgreSQL-backed table.
Memory-only tables release seats on disconnect. Keep the Worker running
and pause only Dream. Require no further application pongs or snapshots and
a heartbeat timeout. Resume Dream, click **Reconnect** to
start a new binding and verify the same seat returns.
Check the upstream path, Host, Origin and instance without recording frames.

## Persistence

Keep the existing PostgreSQL schema, Caqti pool, triggers and independent
`LISTEN` session. A Worker or Durable Object selects the running container;
neither replaces the application database. Use direct PostgreSQL connections
with trusted TLS and a persistent external database per demo. Never initialize
or drop tables on container startup. Supply credentials via runtime secrets.
When verifying a deployment, check the server-rendered page, navigate and
reload a nested URL, check the socket upgrade, then confirm an external SQL
update appears in another browser without a refresh. A 200 response alone
can be the static site's fallback.

## Optional snapshot transport

Standalone and direct WebSocket hosting need no new settings. For a store
whose realtime data can be reconstructed from a scoped snapshot, enable
`RESYNC_CLOUDFLARE=true` **and** pass a private token with `?edge_token` to `Server_builder.with_middleware`. Shared
lists and inventory read it from `RESYNC_EDGE_TOKEN` only if configured.
The normal `_events` route and PostgreSQL adapter remain installed.

The trusted edge alone can POST a JSON select or mutation to
`/api/resync/frame` with `X-Resync-Edge-Token` (a random secret of at least
32 characters). Block this route on the public Worker. Include the encoded
`subscription` on every request, chosen by the hub from the socket's current
membership, not from untrusted mutation fields. Dream resolves it on every
call. Selection returns a `snapshot`; a mutation uses the standard validation,
action ledger and commit path, returning an `ack` and, only on success, the
current `snapshot`. This route does not register a socket or issue LISTEN.
Only share snapshots with subscribers entitled to the same public scope.

The optional `RealtimeHub` in [packages/reason-realtime/cloudflare](../packages/reason-realtime/cloudflare)
owns the hibernatable browser sockets, so the OCaml process can sleep
between commands. Build the ReasonML transport with
`dune build @packages/reason-realtime/cloudflare/melange`. The website
Worker exposes the Cloudflare class entrypoints and calls this module.
External writers must use the private `RealtimePublisher.committed` service
binding with an app ID and channel UUID after commit, or keep the native
notification transport. This is not a replacement for streaming
events, room state, or an outbox. No DDL or client changes are required
when switching modes.
