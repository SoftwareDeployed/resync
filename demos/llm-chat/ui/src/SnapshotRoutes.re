/* Separate from Routes so ChatPage can link here without importing itself. */
let create = UniversalRouter.post("/share/:id");
let show = UniversalRouter.get("/shared/:token");
let fork = UniversalRouter.post("/shared/:token/fork");
let endpoints = [create, show, fork];

let createPath = id => UniversalRouter.endpointPath(create, ~params=[("id", id)], ());
let showPath = token => UniversalRouter.endpointPath(show, ~params=[("token", token)], ());
let forkPath = token => UniversalRouter.endpointPath(fork, ~params=[("token", token)], ());
