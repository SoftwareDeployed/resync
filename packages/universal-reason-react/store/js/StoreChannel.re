/*
 * StoreChannel: helpers for prefixed UUID channel subscriptions.
 *
 * Realtime subscriptions follow the wire format "<prefix>:<uuid>", e.g.
 * "thread:<uuid>" or "premise:<uuid>". Demos previously hand-rolled this
 * logic (UUID validation, prefix encode/decode) in every
 * RealtimeSubscription module and server; it lives here instead.
 *
 * Works on both Melange (client) and native (server) targets.
 */

let isHexDigit = UUID.isHexDigit;
let isValidUuid = UUID.hasValidFormat;

/* "thread" + id => "thread:<uuid>" */
let encode = (~prefix, ~id) => prefix ++ ":" ++ id;

/* "thread:<uuid>" => Some(<uuid>) when the id is a well-formed UUID */
let decodeId = (~prefix, ~value) => {
  let expectedPrefix = prefix ++ ":";
  let prefixLength = String.length(expectedPrefix);
  let valueLength = String.length(value);
  if (valueLength <= prefixLength) {
    None;
  } else if (String.equal(String.sub(value, 0, prefixLength), expectedPrefix)) {
    let id = String.sub(value, prefixLength, valueLength - prefixLength);
    isValidUuid(id) ? Some(id) : None;
  } else {
    None;
  };
};
