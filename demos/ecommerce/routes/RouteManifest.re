open RouteManifestGen;

generate(~app="ecommerce", [
  provider(Health),
  provider(Assets),
  provider(Realtime),
  page("Home", "/", ()),
  page("Item", "/item/:id", ~params=[("id", "Segment")], ()),
  page("Cart", "/cart", ()),
  page("Order", "/order/:id", ~params=[("id", "Uuid")], ()),
  bind("Checkout", Post, "/api/checkout", ~refresh=true, ()),
  bind("InventoryTest", Get, "/api/test/inventory/:id/quantity/:quantity",
    ~params=[("id", "Segment"), ("quantity", "Segment")], ~testOnly=true, ()),
]);
