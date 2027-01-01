/* The order that the server has rendered this page for. It is not in the synced
   store: a snapshot has only what all visitors share, and replaces the whole
   state of the store. */
module Context =
  StoreOffline.MakeStoreContext({
    type t = option(Model.Order.t);
    let empty = None;
  });

let useOrder = Context.useStore;

let elementId = "placed-order";

let script = order =>
  <script
    id=elementId
    type_="text/json"
    dangerouslySetInnerHTML={
      "__html": ScriptJsonEscape.escape(StoreJson.stringify(Model.Order.to_json, order)),
    }
  />;

let hydrate = () =>
  Hydration.parseState(~stateElementId=elementId, ~decodeState=Model.Order.of_json);
