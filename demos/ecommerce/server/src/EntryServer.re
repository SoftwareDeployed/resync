open Lwt.Syntax;

let getServerState = (context: UniversalRouterDream.serverContext(Routes.pageState)) => {
  let UniversalRouterDream.{ basePath, request, params } = context;
  let* premiseRow =
    Dream.sql(request, (module Db: Caqti_lwt.CONNECTION) =>
      RealtimeSchema.Queries.GetRoutePremise.find_opt(
        (module Db),
        RealtimeSchema.Queries.GetRoutePremise.caqti_type,
        basePath,
      )
    );

  switch (premiseRow) {
  | None => Lwt.return(UniversalRouterDream.NotFound)
  | Some(row) =>
    let premise = ({
      PeriodList.Premise.id: row.id,
      name: row.name,
      description: row.description,
      updated_at: Js.Date.fromFloat(row.updated_at),
    }: PeriodList.Premise.t);
    let premiseId = premise.PeriodList.Premise.id;
    let inventoryPromise =
      if (premiseId == "") {
        Lwt.return([]);
      } else {
        Dream.sql(request, (module Db: Caqti_lwt.CONNECTION) =>
          RealtimeSchema.Queries.GetInventoryList.collect(
            (module Db),
            RealtimeSchema.Queries.GetInventoryList.caqti_type,
            premiseId,
          )
        );
      };
    let* inventoryRows = inventoryPromise;
    let inventory =
      Array.map(
        (itemRow: RealtimeSchema.Queries.GetInventoryList.row) => ({
          Model.InventoryItem.description: itemRow.description,
          id: itemRow.id,
          name: itemRow.name,
          quantity: itemRow.quantity,
          premise_id: itemRow.premise_id,
          period_list:
            Model.Pricing.period_list_of_json(
              Melange_json.of_string(itemRow.period_list),
            ),
        }: Model.InventoryItem.t),
        Array.of_list(inventoryRows),
      );
    let* order =
      switch (List.exists((route: UniversalRouter.routeConfig(Routes.pageState)) =>
        route.id == Some("order"), context.matchResult.routes)) {
      | true =>
        switch (UniversalRouter.Params.find("id", params)) {
        | Some(orderId) when StoreChannel.isValidUuid(orderId) =>
          let* orderRow =
            Dream.sql(request, (module Db: Caqti_lwt.CONNECTION) =>
              RealtimeSchema.Queries.GetOrder.find_opt(
                (module Db),
                RealtimeSchema.Queries.GetOrder.caqti_type,
                orderId,
              )
            );
          let* itemRows =
            Dream.sql(request, (module Db: Caqti_lwt.CONNECTION) =>
              RealtimeSchema.Queries.GetOrderItems.collect(
                (module Db),
                RealtimeSchema.Queries.GetOrderItems.caqti_type,
                orderId,
              )
            );
          switch (orderRow) {
          | Some((orderRow: RealtimeSchema.Queries.GetOrder.row)) =>
            let items =
              Array.map(
                (itemRow: RealtimeSchema.Queries.GetOrderItems.row) => ({
                  Model.OrderItem.inventory_id: itemRow.inventory_id,
                  name: itemRow.name,
                  quantity: itemRow.quantity,
                  unit_label: itemRow.unit_label,
                  unit_price_cents: Int64.to_int(itemRow.unit_price_cents),
                }: Model.OrderItem.t),
                Array.of_list(itemRows),
              );
            Lwt.return(
              Some(
                ({
                  Model.Order.id: orderRow.id,
                  premise_id: orderRow.premise_id,
                  customer_name: orderRow.customer_name,
                  customer_email: orderRow.customer_email,
                  start_date: orderRow.start_date,
                  end_date: orderRow.end_date,
                  status: orderRow.status,
                  created_at: Js.Date.fromFloat(orderRow.created_at),
                  items,
                }: Model.Order.t),
              ),
            )
          | None => Lwt.return(None)
          }
        | _ => Lwt.return(None)
        }
      | false => Lwt.return(None)
      };
    let config: Model.t = {
      inventory,
      premise: Some(premise),
    };
    let state: Routes.pageState = {store: Store.createStore(config), order};
    Lwt.return(UniversalRouterDream.State(state));
  };
};

module Page = UniversalRouterDream.Make(Routes.App);

let render = (~context, ~serverState: Routes.pageState, ()) => {
  let Routes.{store, order} = serverState;
  <Store.Context.Provider value=store>
    <CartStore.Context.Provider value=CartStore.empty>
      <PlacedOrder.Context.Provider value=order>
        {Page.document(
           ~context,
           ~state=serverState,
           ~serializedState=Store.serializeState(store.config),
           /* The browser gets the order apart from the state of the store. */
           ~afterMain=?Option.map(PlacedOrder.script, order),
           (),
         )}
      </PlacedOrder.Context.Provider>
    </CartStore.Context.Provider>
  </Store.Context.Provider>;
};

let app = Page.app(~getServerState, ~render, ());
