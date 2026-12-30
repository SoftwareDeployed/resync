type t = Token(string);
let parse = value =>
  String.length(value) == 43 &&
  String.for_all(c => UniversalRouter.SearchParams.isAlphaNumeric(c) || c == '-' || c == '_', value)
    ? Some(Token(value)) : None;
let toString = (Token(value)) => value;
