# Moving the poker and chat demos to sessions

Goal: both demos recognise a returning visitor with
[`AuthSession`](universal-reason-react.auth.md) instead of a scheme of their
own. A visitor is a stranger until there is something to remember, then a guest.
Accounts come last and are optional.

This describes `main` at 42a4440. **Tried** means run on PostgreSQL 16 with the
demo's own SQL. The rest was read in the code.

## Decisions

1. **Which accounts, if any?** Pull requests 1 to 5 need none. For 6 I recommend a
   provider such as GitHub over passwords of our own: nothing to store, no
   attempts to limit.
2. **How does a chat begin?** Today a first visit creates a chat at once, also
   for every bot. I recommend a **Start chatting** button. Typing at once is
   possible, but then the first message has to survive a new page.
3. **The shop's support widget** opens a socket to the chat server without being
   anybody. It works locally only because all browsers share one identity there.
   Deployed, it subscribes without the visitor's scope and is refused. Give it a
   guest where shop and chat share a host, or replace it with a link?

## Pull requests

| | Branch | After | Result |
| --- | --- | --- | --- |
| 0 | `feat/auth-guests` | | guests in `AuthSession`, stores that connect again |
| 1 | `resync/auth-routes` | 0 | sign-in routes in the route tree |
| 2 | `poker/compose-ledger` | | `docker compose up poker-demo` starts again |
| 3 | `llm-chat/sessions` | 1 | chats belong to a guest |
| 4 | `poker/seat-owner` | 1, 2 | a seat belongs to a guest |
| 5 | `poker/your-tables` | 4 | come back to a table from a new tab |
| 6 | `demos/accounts` | 3, 5 | guests sign in and keep their things |

3 and 4 do not depend on each other.

### 1. Sign-in routes in the route tree

The generated edge matcher answers 404 for a path that is not in `routes.json`,
and `AuthSession.routes` is not in it.

- [x] Add `UniversalRouter.Session.routes()` with the four endpoints, and
      `provider(Session)` to `RouteManifestGen`. The POST routes need
      `sameOrigin`.
- [x] Add `AuthSession.bindings` for `Server_builder.with_providers`. Keep
      `AuthSession.routes` for servers without a tree.
- [x] Make `~sign_in` optional, for an application that only has guests.
- [x] Test the manifest, and signing in through a bound tree under a mount path.
      A mounted page calls `AuthClient` with
      `~path=UniversalRouter.publicPath("/auth")`.

### 2. Poker in Docker Compose

Since 1e6ea34 the server checks for the command ledger when it starts. Compose
never installs it, so the server stops with `Poker database request failed`
(tried).

- [ ] Install `scoped_actions.sql` in a `ledger` schema from
      `docker/poker-init.sh`, with the grants that the poker README lists.
- [ ] These scripts run only for a new `poker-data` volume. Say in the README what
      to do with an existing one.

### 3. Chat: guests instead of the visitor header

Today every local browser is the owner `local`. Deployed, a trusted proxy names
the visitor in `X-Resync-Visitor`.

Database:

- [ ] Add `CHECK (owner_key <> '')` to the four tables with an owner. On a pooled
      connection that has served somebody, a write without an owner succeeds with
      an empty one, and every other stranger can read it (tried). Today the
      guard prevents that. With strangers let in, the table has to.
- [ ] Apply `sessions.sql`. Drop the `local` case from `chat_channel`.

Server:

- [ ] Put `AuthSession.middleware` with `~cookie:"llm-chat.session"` in place of
      `Visitor.guard`. Take the assets out of that group, or every one costs a
      lookup.
- [ ] Let `Visitor.owner` be SHA-256 of `llm-chat:` and the id from
      `Auth.id_of`, or nothing for a stranger. Keep hashing: channel names hold
      only 26 characters of the owner, and plain ids that begin alike would share
      a channel (tried).
- [ ] Refuse a stranger's subscription and mutation. `validate_mutation` runs
      before the database is touched.
- [ ] `GET /` creates nothing. A stranger, or a guest without chats, gets the start
      page. `POST /start`, same origin, continues as a guest, creates the chat and
      redirects to it.
- [ ] Open a shared chat for strangers too. Forking one continues as a guest.
- [ ] Send the hashed owner to the model as `X-Resync-Visitor`. It has the same
      shape as today. Hash the ledger keys locally as well.

Tests:

- [ ] Three scenarios open two pages with `browser.newPage`, which gives each page
      its own cookies: cross-tab sync, UI create sync and deleting the active
      chat. Open both in one context.
- [ ] The reconnection scenario inserts a row for `local`. Use the guest's owner.
- [ ] New: two browsers never see each other's chats, a stranger's visit leaves
      no row, a shared link opens and forks, a guest signs out.

Chats are deleted 24 hours after they were created, so nothing is migrated. A
local database with `local` rows can be created anew.

### 4. Poker: a seat belongs to somebody

Today whoever holds the key in a tab's `sessionStorage` has the seat. The key
stays: it tells two tabs of one browser apart, which a cookie cannot. So do the
invitation link, the rules, the clocks and the journal.

Database:

- [ ] Add `members.owner`, empty for the seats that exist, and `games.updated_at`.
- [ ] `river_room.save` writes the owner when a seat is taken and clears it with
      the key. Without the second part the next player inherits the owner (tried).
      Later saves need not repeat it, so an older server still works.
- [ ] Put the session tables next to the ledger. `poker_app` can use them there and
      still not read the game tables (tried).

Server:

- [ ] Pass `?db_uri` to `Server_builder.make` when `DB_URL` is set, and use
      `AuthSession.Memory` when it is not. This opens a second pool of ten
      connections beside poker's eight.
- [ ] Give `PokerRealtime.create` a function from request to owner, by default
      nobody. `attach` ignores the request today, and the native tests open
      sockets without any middleware.
- [ ] Opening a seat that has an owner takes the key **and** that owner. A key that
      was copied, or left in a tab after a sign-out, is then worth nothing.

Browser:

- [ ] A socket keeps whoever it was opened for, so the guest comes first. **Deal
      first hand**, **Play with friends** and an invitation link release the seat,
      call `AuthClient.continue_as_guest` and attach again. In that order the
      connection opens anew by itself, because no private seat is on it.

Tests:

- [ ] `same-origin tabs` passes unchanged: one guest, two tabs, two seats.
- [ ] New: a key without its cookie is refused, a seat that was left has no owner,
      looking at the page leaves no row, and everything works without a database.

### 5. Poker: your tables

- [ ] Add `river_room.tables(owner)` and `river_room.load_owned(owner, game,
      seat)`. The second answers like `load` does with the key, and with nothing
      for somebody else's seat (tried).
- [ ] List the open tables on the start page, latest first, with **Continue**.
- [ ] Add an admission that names game and seat. Let `PokerJournal`, `PokerSolo`
      and `PokerSavedRoom` take the key's digest instead of the key, because the
      server does not have the key.
- [ ] Never replace a key in the database: a live table saves the one it remembers,
      and both the seat and its past hands are gone (tried).
- [ ] Test: deal, close the tab, open another one, and find the same cards. Another
      browser finds nothing. A seat that is open elsewhere stays `busy`.

People who share a browser share these tables. Say so next to the list.

### 6. Accounts

- [ ] A sign-in page and the check behind it, once decision 1 is made.
- [ ] Chat: add `ON UPDATE CASCADE` to the two foreign keys and a `SECURITY DEFINER`
      function that gives a guest's threads to a user. The server's role cannot do
      it under row-level security. Running it twice is harmless (tried).
- [ ] Chat: record each move and let the writer of an answer look up the owner. An
      answer that is being written when the guest signs in is lost otherwise
      (tried).
- [ ] Poker: add `river_room.move_owner(from, to)`. A live table that saves
      afterwards does not undo it (tried).
- [ ] Load the page again after signing in or out. Both demos keep the visitor's id
      in a store's scope or a private seat, which `AuthClient` leaves alone.
- [ ] Test in both demos: a guest with things signs in and finds them, signs out,
      and the next visitor finds nothing.

## Deploying

Apply the SQL first. It only adds to what is there, so the running version keeps
working and can come back. For poker that includes the command ledger, without
which no version since 1e6ea34 starts. The chat's `schema.sql` is for a new
database, so an existing one needs a migration.

The proxy in front of a demo then has to

- [ ] pass that demo's own cookies to Dream, and `Set-Cookie` back. Session cookies
      are valid for the whole host, so do not pass those of other demos;
- [ ] let `POST /auth/*` and the demo's own POST routes through;
- [ ] keep `Host` and `Origin`, and send the whole socket to Dream;
- [ ] stop setting `X-Resync-Visitor` once 3 is live.

Pass `~secure:true` there, and leave it out locally, where the demos run on http.
