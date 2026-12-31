/* The browser's half of AuthPage. */
let () =
  switch (ReactDOM.querySelector("#root")) {
  | None => failwith("the server rendered no root")
  | Some(root) =>
    let store = AuthPage.Store.hydrateStore();
    let app = AuthPage.provide(~store, <UniversalRouter router=AuthPage.router state=store />);
    ReactDOM.Client.hydrateRoot(root, app)->ignore;
  };
