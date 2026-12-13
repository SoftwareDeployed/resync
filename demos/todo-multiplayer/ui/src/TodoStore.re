type customAction = | FailServerMutation | FailClientMutation;
type action = RealtimeSchema.MutationActions.action(customAction);
type state = Model.t;
type subscription = RealtimeSubscription.t;
type store = { list_id: string, state, completed_count: int, total_count: int };

module Mutations = {
  module AddTodo = {
    include RealtimeSchema.Mutations.AddTodo;
    type nonrec action = action;
  };

  module SetTodoCompleted = {
    include RealtimeSchema.Mutations.SetTodoCompleted;
    type nonrec action = action;
  };

  module RemoveTodo = {
    include RealtimeSchema.Mutations.RemoveTodo;
    type nonrec action = action;
  };

  module FailServer = {
    type params = unit;
    type nonrec action = action;
    let toAction = (_: unit) =>
      RealtimeSchema.MutationActions.Custom(FailServerMutation);
  };
};

let emptyState: state = {todos: [||], list: None};
let emptyPayload = () => StoreJson.Object.make(_dict => ());
let customAction_to_json = (~action) => {
  StoreJson.Object.make(dict => {
    StoreJson.Object.setString(dict, "kind", switch (action) { | FailServerMutation => "fail_server_mutation" | FailClientMutation => "fail_client_mutation" });
    StoreJson.Object.setJson(dict, "payload", emptyPayload());
  });
};
let customAction_of_json = (~kind, ~payload as _payload) => switch (kind) {
  | "fail_server_mutation" => FailServerMutation
  | _ => FailClientMutation
};
[@melange_only]
let onActionError = message => Sonner.showError(message);
[@native_only]
let onActionError = _message => ();
let applyQueryResult = (~state: state, ~channel: string, ~rows: array(StoreJson.json)) => {
  switch (channel) {
  | "get_list_info" =>
    if (Array.length(rows) > 0) {
      {...state, list: Some(Model.TodoList.of_json(rows[0]))};
    } else {
      state;
    }
  | "get_list" =>
    let todos = rows->Js.Array.map(~f=Model.Todo.of_json);
    {...state, todos}
  | _ => state
  };
};

let setListTimestamp = (~state: state, ~timestamp: float) =>
  switch (state.list) {
  | Some(list) => {...state, list: Some({...list, updated_at: timestamp})}
  | None => state
  };

module StoreDef =
  (val StoreBuilder.buildCrud(
    StoreBuilder.make()
    |> StoreBuilder.withSchema({
         emptyState,
         reduce: (~state: state, ~action: action) => {
           let ts = Js.Date.now();
           let withTimestamp = state => setListTimestamp(~state, ~timestamp=ts);
           switch (action) {
           | RealtimeSchema.MutationActions.AddTodo(p) =>
             withTimestamp({
               ...state,
               todos: StoreCrud.upsert(
                 ~getId=(i: Model.Todo.t) => i.id,
                 state.todos,
                 {
                   id: p.id,
                   list_id: p.list_id,
                   text: p.text,
                   completed: false,
                   created_at: Js.Date.now(),
                 },
               ),
             })
           | RealtimeSchema.MutationActions.SetTodoCompleted(p) =>
             withTimestamp({
               ...state,
               todos:
                 state.todos->Js.Array.map(~f=(item: Model.Todo.t) =>
                   item.id == p.id ? {...item, completed: p.completed} : item
                 ),
             })
           | RealtimeSchema.MutationActions.RemoveTodo(id) =>
             withTimestamp({
               ...state,
               todos:
                 StoreCrud.remove(
                   ~getId=(i: Model.Todo.t) => i.id,
                   state.todos,
                   id,
                 ),
             })
           | RealtimeSchema.MutationActions.CreateList(id) =>
             withTimestamp({
               ...state,
               list: Some({id, name: "My Todo List", updated_at: ts}),
             })
           | RealtimeSchema.MutationActions.RenameList(p) =>
             switch (state.list) {
             | Some(_list) =>
               withTimestamp({
                 ...state,
                 list: Some({id: p.id, name: p.name, updated_at: ts}),
               })
             | None => state
             }
           | RealtimeSchema.MutationActions.Custom(FailServerMutation) =>
             switch (state.list) {
             | Some(list) =>
               withTimestamp({
                 ...state,
                 todos: StoreCrud.upsert(
                   ~getId=(i: Model.Todo.t) => i.id,
                   state.todos,
                   {
                     id: "fail-server-test",
                     list_id: list.id,
                     text: "Server failure test todo",
                     completed: false,
                     created_at: Js.Date.now(),
                   },
                 ),
               })
             | None => state
             }
           | RealtimeSchema.MutationActions.Custom(FailClientMutation) => state
           };
         },
         makeStore:
           (~state: state, ~derive: option(Tilia.Core.deriver(store))=?, ()) => {
           let listId =
             switch (state.list) {
             | Some(list) => list.id
             | None => ""
             };
           {
             list_id:
               StoreBuilder.derived(
                 ~derive?,
                 ~client=(store: store) =>
                   switch (store.state.list) {
                   | Some(list) => list.id
                   | None => ""
                   },
                 ~server=() => listId,
                 (),
               ),
             state:
               StoreBuilder.current(
                 ~derive?,
                 ~client=state,
                 ~server=() => state,
                 (),
               ),
             completed_count:
               StoreBuilder.Crud.filteredCount(
                 ~derive?,
                 ~getItems=(store: store) => store.state.todos,
                 ~predicate=(item: Model.Todo.t) => item.completed,
                 (),
               ),
             total_count:
               StoreBuilder.Crud.totalCount(
                 ~derive?,
                 ~getItems=(store: store) => store.state.todos,
                 (),
               ),
           };
         },
       })
    |> StoreBuilder.withJson(
         ~state_of_json=Model.of_json,
         ~state_to_json=Model.to_json,
         ~action_of_json=
           RealtimeSchema.MutationActions.action_of_json(
             ~custom_of_json=customAction_of_json,
           ),
         ~action_to_json=
           RealtimeSchema.MutationActions.action_to_json(
             ~custom_to_json=customAction_to_json,
           ),
       )
    |> StoreBuilder.withQueries(~applyQueryResult)
    |> StoreBuilder.withSyncCrud(
         ~transport={
           subscriptionOfState:
             (state: state): option(subscription) =>
               switch (state.list) {
               | Some(list) => Some(RealtimeSubscription.list(list.id))
               | None => None
               },
           encodeSubscription: RealtimeSubscription.encode,
           eventUrl: UniversalRouter.publicPath(Constants.event_url),
           baseUrl: Constants.base_url,
         },
         ~setTimestamp=setListTimestamp,
         ~storeName="todo-multiplayer",
         ~scopeKeyOfState=
           (state: state) =>
             switch (state.list) {
             | Some(list) => list.id
             | None => "default"
             },
         ~timestampOfState=
           (state: state) =>
             switch (state.list) {
             | Some(list) => list.updated_at
             | None => 0.0
             },
         ~table=RealtimeSchema.table_name("todos"),
         ~decodeRow=Model.Todo.of_json,
         ~getId=(todo: Model.Todo.t) => todo.id,
         ~getItems=(state: state) => state.todos,
         ~setItems=(state: state, items) => {...state, todos: items},
         ~hooks=Store.Sync.hooks(~onActionError=onActionError, ()),
         ~stateElementId=Some("initial-store"),
         (),
       )
  ));
include (StoreDef: StoreBuilder.Runtime.Exports with type state := state and type action := action and type t := store);
type t = store;
module Context = StoreDef.Context;
module Hooks = StoreDef.Hooks;
