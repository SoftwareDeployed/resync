/** Calls from the browser to the routes that [AuthSession.routes] serves.
    Each one puts the state the server answers with into the given [Auth.t],
    so whatever reads it sees the change.

    Calls on one [Auth.t] run one after another, in the order they are made,
    so an answer that arrives late cannot undo a later call. A call that is
    not answered within [timeout] milliseconds, 30,000 by default, ends with an
    error and lets the next one go.

    A realtime socket keeps the user it was opened with. After a sign-in or a
    sign-out, and when [refresh] finds somebody else, the shared sockets of
    this page connect again and their subscriptions start over. So do those
    that lost their connection since the last call, since they may have opened
    as somebody else. A store with a connection of its own is left to the
    application.

    The browser sends the session cookie and the headers that show the request
    comes from this site. On the server these functions exist so shared code
    compiles, and answer with an error. */;

/** The state the server answered with, already stored in the [Auth.t], or
    why there is none: the message of a refused sign-in, ["HTTP 400"] for
    another status, or the browser's description of a network failure. The
    promise never rejects. */
type answer = Js.Promise.t(result(Auth.auth_state, string));

/** Ask the server who is signed in: GET [path/session]. [path] defaults to
    ["/auth"]. [headers] are added to the request. */
let refresh:
  (~path: string=?, ~headers: list((string, string))=?, ~timeout: int=?, Auth.t) => answer;

/** Sign in: POST [body] to [path/sign-in]. The body is whatever the server's
    [sign_in] function reads, for example the JSON of a form. A refused
    sign-in is [Error] with the server's message and leaves the [Auth.t] as it
    was. */
let sign_in:
  (
    ~path: string=?,
    ~headers: list((string, string))=?,
    ~timeout: int=?,
    ~body: string,
    Auth.t
  ) =>
  answer;

/** Sign out: POST to [path/sign-out]. */
let sign_out:
  (~path: string=?, ~headers: list((string, string))=?, ~timeout: int=?, Auth.t) => answer;
