/** Calls from the browser to the session's routes, which [AuthSession] serves.
    Each one puts the state the server answers with into the given [Auth.t],
    so whatever reads it sees the change.

    Calls on one [Auth.t] run one after another, in the order they are made,
    so an answer that arrives late cannot undo a later call. A call that is
    not answered within [timeout] milliseconds, 30,000 by default, ends with an
    error and lets the next one go.

    A realtime socket keeps whoever it was opened for. After a sign-in or a
    sign-out, and when another call finds somebody else, the sockets of this
    page connect again and their subscriptions start over, those of synced
    stores included. The first successful call that is made after a lost
    connection does the same, even if it finds the same user: the session may
    have ended and begun anew in another tab, and a socket opened in between is
    nobody's. A store with the [PrivateOnline] policy does not come back by
    itself, so its connection is left to the application, with everything that
    shares it.

    The browser sends the session cookie and the headers that show the request
    comes from this site. On the server these functions exist so shared code
    compiles, and answer with an error. */;

/** The state the server answered with, already stored in the [Auth.t], or
    why there is none: the message of a refused sign-in, ["HTTP 400"] for
    another status, or the browser's description of a network failure. The
    promise never rejects. */
type answer = Js.Promise.t(result(Auth.auth_state, string));

/** Ask the server who is signed in: GET [path/session]. [path] defaults to
    ["/auth"]. An application under a mount path passes
    [UniversalRouter.publicPath("/auth")]. [headers] are added to the
    request. */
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

/** Be remembered without signing in: POST to [path/guest]. An unknown visitor
    becomes a guest. A guest or a signed-in user stays who they are. An
    application without guests answers ["HTTP 404"]. */
let continue_as_guest:
  (~path: string=?, ~headers: list((string, string))=?, ~timeout: int=?, Auth.t) => answer;
