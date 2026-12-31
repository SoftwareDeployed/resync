/* A page as an application has it: one source that the server renders and the
   browser takes over. The state of a synced store says who is asking. Its
   notes are a channel that only guests and users may read. A personal page
   keeps them in the browser for that one person. It works under a mount path
   as well. */
open Melange_json.Primitives;

[@deriving json]
type state = {
  auth: Auth.auth_state,
  notes: string,
  personal: bool,
  updated_at: float,
};

type view = {state};

module Store =
  (val StoreBuilder.buildSynced(
    StoreBuilder.make()
    |> StoreBuilder.withSchema({
         emptyState: {auth: Auth.Anonymous, notes: "none", personal: false, updated_at: 0.},
         reduce: (~state, ~action as _: string) => state,
         makeStore: (~state: state, ~derive=?, ()) => {
           state: StoreBuilder.current(~derive?, ~client=state, ~server=() => state, ()),
         },
       })
    |> StoreBuilder.withJson(
         ~state_of_json,
         ~state_to_json,
         ~action_of_json=string_of_json,
         ~action_to_json=string_to_json,
       )
    |> StoreBuilder.withSync(
         ~storeName="auth.page",
         ~scopeKeyOfState=
           (state: state) =>
             state.personal
               ? "notes of " ++ Option.value(Auth.id_of(state.auth), ~default="nobody") : "notes",
         ~timestampOfState=(state: state) => state.updated_at,
         ~setTimestamp=(~state: state, ~timestamp) => {...state, updated_at: timestamp},
         ~transport={
           subscriptionOfState: (state: state) => Some(state.personal ? "personal" : "notes"),
           encodeSubscription: name => name,
           eventUrl: UniversalRouter.publicPath("/_events"),
           baseUrl: "",
         },
         ~decodePatch=StoreJson.tryDecode(string_of_json),
         ~updateOfPatch=(notes, state: state) => {...state, notes},
         ~streams=(None: option(StoreRuntimeTypes.streamsConfig(string, unit, unit))),
         ~emptyStreamingState=(),
         ~stateElementId=Some("initial-store"),
         (),
       )
  ));

/* Hands the page's one [Auth.t] to its components. */
module Holder =
  StoreOffline.MakeStoreContext({
    type t = Auth.t;
    let empty = Auth.make();
  });

module Home = {
  module View = {
    [@react.component]
    let make = () => {
      Tilia.React.useTilia();
      let auth = Holder.useStore();
      let store = Store.Context.useStore();
      let path = UniversalRouter.publicPath("/auth");
      let call = (id, send: Auth.t => AuthClient.answer) =>
        <button id onClick={_ => ignore(send(auth))}> {React.string(id)} </button>;
      <main>
        <p id="name">
          {React.string(
             switch (Auth.state(auth)) {
             | Anonymous => "nobody"
             | Guest({id}) => id
             | Authenticated({id, role}) => id ++ " the " ++ role
             },
           )}
        </p>
        <p id="notes"> {React.string(store.state.notes)} </p>
        {call("guest", auth => AuthClient.continue_as_guest(~path, auth))}
        {call("ada", auth => AuthClient.sign_in(~path, ~body="ada", auth))}
        {call("out", auth => AuthClient.sign_out(~path, auth))}
      </main>;
    };
  };
  let make = (~params as _, ~searchParams as _, ()) => <View />;
};

let router: UniversalRouter.t(Store.t) =
  UniversalRouter.(
    create(
      ~document=document(~title="Page", ~stylesheets=[||], ~scripts=[|"/page.js"|], ()),
      [
        mount(Health.routes()),
        group(~middleware=["session"], [
          mount(Session.routes()),
          mount(Realtime.routes()),
          route(~id="page", ~path="page", ~page=(module Home), [], ()),
        ], ()),
      ],
    )
  );

/* The holder starts as whoever the server rendered the page for. */
let provide = (~store: Store.t, children) =>
  <Holder.Provider value={Auth.make(~initial=store.state.auth, ())}>
    <Store.Context.Provider value=store> children </Store.Context.Provider>
  </Holder.Provider>;

let render = (~store: Store.t, ~basePath, ~pathname, ~search) =>
  provide(
    ~store,
    UniversalRouter.renderDocument(
      ~router,
      ~children=
        <UniversalRouter
          router
          state=store
          basePath
          serverPathname=pathname
          serverSearch=search
        />,
      ~basePath,
      ~pathname,
      ~search,
      ~serializedState=Store.serializeState(store.state),
      ~state=store,
      (),
    ),
  );
