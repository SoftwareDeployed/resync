type t = ThreadId(string);
let parse = value => StoreChannel.isValidUuid(value) ? Some(ThreadId(value)) : None;
let toString = (ThreadId(value)) => value;
let ofString = value => switch (parse(value)) {
| Some(id) => id
| None => invalid_arg("Invalid thread UUID")
};
