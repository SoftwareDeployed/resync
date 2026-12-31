/* The browser build of Auth, run by Node. The JSON has to be what the server
   writes and reads; ../test/session_test.re makes the same checks natively. */
open Melange_json.Primitives;

[@mel.module "node:test"] external test: (string, unit => unit) => unit = "test";
[@mel.module "node:assert/strict"] external equal: ('a, 'a) => unit = "deepStrictEqual";

/* A state record of an application, deriving its codec from Auth's. */
[@deriving json]
type page = {
  title: string,
  auth: Auth.auth_state,
  viewer: option(Auth.user),
};

let ada: Auth.user = {id: "ada", role: "admin"};
let bob: Auth.user = {id: "bob", role: "member"};

let json = Melange_json.of_string;
let read = text => Auth.auth_state_of_json(json(text));

let refuses = text =>
  switch (read(text)) {
  | exception (Melange_json.Of_json_error(_)) => true
  | exception _ => false
  | _ => false
  };

let () = {
  test("states are written as the server writes them", () => {
    equal(Auth.auth_state_to_json(Auth.Anonymous), json({|["Anonymous"]|}));
    equal(
      Auth.auth_state_to_json(Auth.Authenticated(ada)),
      json({|["Authenticated",{"id":"ada","role":"admin"}]|}),
    );
    equal(Auth.user_to_json(bob), json({|{"id":"bob","role":"member"}|}));
    equal(Auth.auth_state_to_json(Auth.Guest({id: "guest-1"})), json({|["Guest",{"id":"guest-1"}]|}));
  });

  test("states read back", () => {
    equal(read({|["Anonymous"]|}), Auth.Anonymous);
    equal(read({|["Guest",{"id":"guest-1"}]|}), Auth.Guest({id: "guest-1"}));
    equal(read({|["Authenticated",{"id":"ada","role":"admin"}]|}), Auth.Authenticated(ada));
    equal(
      read({|["Authenticated",{"role":"admin","id":"ada","email":"ada@example.test"}]|}),
      Auth.Authenticated(ada),
    );
    equal(Auth.user_of_json(json({|{"role":"member","id":"bob"}|})), bob);
    let awkward = Auth.Authenticated({id: "a\"b\\c\n\t</script>", role: {js|réle 🙂|js}});
    equal(read(Melange_json.to_string(Auth.auth_state_to_json(awkward))), awkward);
  });

  test("other JSON is refused", () => {
    let bad = [
      "[]",
      "{}",
      "null",
      {|["Other"]|},
      {|["Authenticated"]|},
      {|["Guest"]|},
      {|["Guest",{}]|},
      {|["Authenticated",{"id":"u"}]|},
      {|["Authenticated",{"id":1,"role":"r"}]|},
      {|{"state":"anonymous"}|},
    ];
    equal(List.filter(text => !refuses(text), bad), []);
  });

  test("a record with auth fields derives its codec", () => {
    let page = {title: "Home", auth: Auth.Authenticated(ada), viewer: Some(bob)};
    equal(page_of_json(json(Melange_json.to_string(page_to_json(page)))), page);
    equal(
      page_to_json({title: "Home", auth: Auth.Anonymous, viewer: None}),
      json({|{"title":"Home","auth":["Anonymous"],"viewer":null}|}),
    );
  });

  test("the holder starts from a decoded state", () => {
    let auth =
      Auth.make(~initial=read({|["Authenticated",{"id":"ada","role":"admin"}]|}), ());
    equal(Auth.is_authenticated(auth), true);
    equal(Auth.has_role(auth, "admin"), true);
    equal(Auth.user(auth), Some(ada));
    Auth.set_state(auth, Auth.Anonymous);
    equal(Auth.user(auth), None);
  });
};
