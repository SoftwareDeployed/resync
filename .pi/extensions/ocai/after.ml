(* What follows a change of source files, by ./ocai put or by the tools of an
   agent's harness: their layout, then their types, and what came of both in a
   few lines. It runs in the project's directory and names files relative to it.
   It needs nothing but the standard library, so that a project can have it
   beside the pi extension without the rest of ocai. *)

let read path = In_channel.with_open_bin path In_channel.input_all
let write path text = Out_channel.with_open_bin path (fun out -> output_string out text)
let ends path suffixes = List.exists (fun suffix -> String.ends_with ~suffix path) suffixes
let is_reason path = ends path [ ".re"; ".rei" ]
let is_source path = is_reason path || ends path [ ".ml"; ".mli" ]
let is_dune path = List.mem (Filename.basename path) [ "dune"; "dune-project"; "dune-workspace" ]

let first_lines n text =
  String.split_on_char '\n' text |> List.filter (( <> ) "") |> List.filteri (fun i _ -> i < n) |> String.concat "\n"

(* A line on some names, unless there are none. *)
let say what names = if names <> [] then Printf.printf "%s: %s\n" what (String.concat ", " (List.sort_uniq compare names))

let with_temporary suffix f =
  let path = Filename.temp_file "ocai" suffix in
  Fun.protect ~finally:(fun () -> try Sys.remove path with Sys_error _ -> ()) (fun () -> f path)

(* Runs a program without a word on the terminal: its exit code, 127 if there
   is no such program, and what it wrote to standard output and to error. *)
let run ?input command arguments =
  with_temporary ".out" (fun stdout ->
      with_temporary ".err" (fun stderr ->
          with_temporary ".in" (fun stdin ->
              write stdin (Option.value ~default:"" input);
              let code = Sys.command (Filename.quote_command command ~stdin ~stdout ~stderr arguments) in
              (code, read stdout, read stderr))))

(* ---- Layout *)

let formatter path = if is_reason path then "refmt" else "ocamlformat"

(* A text as the formatter writes it, or what the formatter says against it. *)
let printed path text =
  let code, out, err =
    if is_reason path then
      with_temporary (Filename.extension path) (fun copy ->
          write copy text;
          let code, out, err = run "refmt" [ copy ] in
          (* The error is about the file, not about its copy. *)
          let quoted = Printf.sprintf "%S" copy and own = Printf.sprintf "%S" path in
          let n = String.length quoted in
          let rec name i =
            if i + n > String.length err then err
            else if String.sub err i n = quoted then
              String.sub err 0 i ^ own ^ String.sub err (i + n) (String.length err - i - n)
            else name (i + 1)
          in
          (code, out, name 0))
    else run ~input:text "ocamlformat" [ "--name"; path; "-" ]
  in
  if code = 0 then Ok out else Error err

let same a b = String.trim a = String.trim b

(* Whether a formatter can be relied on here. ocamlformat works by the settings
   of the project, which can ask for one version of it, and not at all without
   them. *)
let works = function
  | "refmt" -> (
      match run "refmt" [ "--version" ] with
      | 0, _, _ -> Ok ()
      | 127, _, _ -> Error (Some "refmt is not on PATH")
      | _, _, err -> Error (Some ("refmt does not work here: " ^ first_lines 1 err)))
  | _ when not (Sys.file_exists ".ocamlformat") -> Error None
  | _ -> (
      match run ~input:"let x = 1\n" "ocamlformat" [ "--name"; "x.ml"; "-" ] with
      | 0, _, _ -> Ok ()
      | 127, _, _ -> Error (Some "ocamlformat is not on PATH")
      | _, _, err -> Error (Some ("ocamlformat does not work here: " ^ first_lines 1 err)))

(* Whether a source is to be formatted. One that is new is. Any other keeps the
   layout it has: formatted, a file with a layout of its own would bury the
   change among lines that nobody meant to touch. So it has to have been in the
   formatter's layout at the last commit, and right before the change too. A
   file that is not committed yet can be unreadable after a first try, and has
   no layout to keep then. *)
let to_format ~before path =
  let laid_out text =
    match printed path text with Ok out when same out text -> `Yes | Ok _ -> `No | Error _ -> `Unreadable
  in
  let committed = match run "git" [ "show"; "HEAD:./" ^ path ] with 0, text, _ -> Some text | _ -> None in
  match (committed, before path) with
  | None, None -> true
  | None, Some text -> laid_out text <> `No
  | Some text, Some now when now <> text -> laid_out text = `Yes && laid_out now <> `No
  | Some text, _ -> laid_out text = `Yes

(* Puts a text in the place of a file that holds [was], whole or not at all.
   False if something else is in it by then: an editor or another agent may have
   saved it, and theirs stays. The file is kept under a second name, so that
   what somebody writes to it on the way can be put back. What cannot be is a
   file that somebody puts in its place in the microseconds between the last
   look at it and the rename. *)
let replace path ~was text =
  let path = Unix.realpath path in
  let beside what =
    Filename.concat (Filename.dirname path) (Printf.sprintf ".%s.ocai-%d-%s" (Filename.basename path) (Unix.getpid ()) what)
  in
  let fresh = beside "new" and old = beside "old" in
  let remove file = try Unix.unlink file with Unix.Unix_error _ -> () in
  (* A stop in between would leave the two behind. *)
  let signals = Unix.sigprocmask Unix.SIG_BLOCK [ Sys.sigterm; Sys.sigint; Sys.sighup ] in
  Fun.protect
    ~finally:(fun () -> remove fresh; remove old; ignore (Unix.sigprocmask Unix.SIG_SETMASK signals))
    (fun () ->
      write fresh text;
      Unix.chmod fresh (Unix.stat path).st_perm;
      match Unix.link path old with
      | () ->
          let file = (Unix.stat old).st_ino in
          read old = was
          && (Unix.stat path).st_ino = file
          && (Unix.rename fresh path;
              read old = was || (Unix.rename old path; false))
      (* A file system without second names. *)
      | exception Unix.Unix_error _ -> read path = was && (Unix.rename fresh path; true))

(* [expected] is what the change left in the file, None if that is not known.
   Only that is formatted: anything else in it is somebody else's as well. *)
let format ~expected path =
  let text = read path in
  if expected <> Some text then `Not_ours
  else
    match printed path text with
    | Error why -> `Unreadable why
    | Ok out when same out text -> `Formatted
    | Ok out -> (
        match replace path ~was:text out with
        | true -> `Formatted
        | false -> `Not_ours
        | exception Sys_error why -> `Unreadable why
        | exception Unix.Unix_error (error, _, at) -> `Unreadable (at ^ ": " ^ Unix.error_message error))

(* In Reason a brace and a bar after a closing parenthesis or a name open a
   block and its first case, where a string cannot stand. Written without a
   space they begin one. *)
let bar_trap text =
  let n = String.length text in
  let rec back k = if k >= 0 && (text.[k] = ' ' || text.[k] = '\n' || text.[k] = '\t') then back (k - 1) else k in
  let rec from i =
    if i + 1 >= n then false
    else if text.[i] = '{' && text.[i + 1] = '|' then
      let k = back (i - 1) in
      (k >= 0 && match text.[k] with ')' | '_' | 'a' .. 'z' | 'A' .. 'Z' | '0' .. '9' -> true | _ -> false)
      || from (i + 2)
    else from (i + 1)
  in
  from 0

let lay_out ~before ~expected paths =
  let left = ref [] and not_ours = ref [] in
  let by_formatter name =
    match List.filter (fun path -> is_source path && formatter path = name) paths with
    | [] -> ()
    | paths -> (
        match works name with
        | Error None -> ()
        | Error (Some why) -> Printf.printf "%s: %d not formatted\n" why (List.length paths)
        | Ok () ->
            let mine, own = List.partition (to_format ~before) paths in
            left := !left @ own;
            let outcome = List.map (fun path -> (path, format ~expected:(expected path) path)) mine in
            let formatted = List.length (List.filter (fun (_, what) -> what = `Formatted) outcome) in
            if formatted > 0 then Printf.printf "formatted with %s: %d\n" name formatted;
            List.iter
              (function
                | _, `Unreadable why -> Printf.printf "%s could not format:\n%s\n" name (first_lines 6 why)
                | path, `Not_ours -> not_ours := path :: !not_ours
                | _, `Formatted -> ())
              outcome;
            if name = "refmt" && List.exists (function path, `Unreadable _ -> bar_trap (read path) | _ -> false) outcome
            then print_endline "In Reason {| begins a string: write { | with a space.")
  in
  List.iter by_formatter [ "refmt"; "ocamlformat" ];
  say "left in their own layout" !left;
  say "not formatted, since they do not hold just what was written" !not_ours

(* ---- Where a source is compiled *)

type sexp = Atom of string | List of sexp list

(* A Dune file as Dune reads it, up to what matters here. None for one that is
   not a list of stanzas, such as one written in OCaml. *)
let stanzas text =
  let n = String.length text in
  let exception Not_stanzas in
  let rec skip i =
    if i >= n then i
    else
      match text.[i] with
      | ' ' | '\n' | '\t' | '\r' -> skip (i + 1)
      | ';' -> ( match String.index_from_opt text i '\n' with Some j -> skip j | None -> n)
      | _ -> i
  in
  let rec items i found =
    let i = skip i in
    if i >= n || text.[i] = ')' then (List.rev found, i)
    else if text.[i] = '(' then
      let inside, j = items (i + 1) [] in
      if j >= n then raise Not_stanzas else items (j + 1) (List inside :: found)
    else if text.[i] = '"' then
      let rec close j = if j >= n then raise Not_stanzas else if text.[j] = '\\' then close (j + 2) else if text.[j] = '"' then j else close (j + 1) in
      let j = close (i + 1) in
      items (j + 1) (Atom (String.sub text (i + 1) (j - i - 1)) :: found)
    else
      let rec stop j = if j < n && not (String.contains " \n\t\r();\"" text.[j]) then stop (j + 1) else j in
      let j = stop i in
      items j (Atom (String.sub text i (j - i)) :: found)
  in
  match items 0 [] with
  | found, i when i >= n && List.for_all (function List _ -> true | Atom _ -> false) found -> Some found
  | _ -> None
  | exception Not_stanzas -> None

(* The Dune files of the project. Dune leaves out directories that begin with a
   dot or an underscore. *)
let dune_files () =
  let rec below dir found =
    Array.fold_left (fun found name ->
        if name = "" || name.[0] = '.' || name.[0] = '_' || name = "node_modules" then found
        else
          let path = if dir = "." then name else Filename.concat dir name in
          match (Unix.lstat path).st_kind with
          | Unix.S_DIR -> below path found
          | Unix.S_REG when name = "dune" -> path :: found
          | _ -> found
          | exception Unix.Unix_error _ -> found)
      found
      (try Sys.readdir dir with Sys_error _ -> [||])
  in
  below "." []

(* A path in one spelling: no "." and no ".." in it. *)
let plain path =
  let rec fold kept = function
    | [] -> List.rev kept
    | ("" | ".") :: rest -> fold kept rest
    | ".." :: rest -> fold (match kept with [] -> [] | _ :: kept -> kept) rest
    | part :: rest -> fold (part :: kept) rest
  in
  match fold [] (String.split_on_char '/' path) with [] -> "." | parts -> String.concat "/" parts

(* Whether a name fits a glob: *, ? and {a,b}. *)
let fits glob name =
  let rec choices glob =
    match String.index_opt glob '{' with
    | None -> [ glob ]
    | Some i -> (
        match String.index_from_opt glob i '}' with
        | None -> [ glob ]
        | Some j ->
            let first = String.sub glob 0 i and last = String.sub glob (j + 1) (String.length glob - j - 1) in
            String.split_on_char ',' (String.sub glob (i + 1) (j - i - 1))
            |> List.concat_map (fun choice -> choices (first ^ choice ^ last)))
  in
  let fits_one glob =
    let g = String.length glob and n = String.length name in
    let rec go i j =
      if i = g then j = n
      else
        match glob.[i] with
        | '*' -> go (i + 1) j || (j < n && go i (j + 1))
        | '?' -> j < n && go (i + 1) (j + 1)
        | c -> j < n && name.[j] = c && go (i + 1) (j + 1)
    in
    go 0 0
  in
  List.exists fits_one (choices glob)

(* What a directory with a Dune file does with sources: it has modules that Dune
   knows by name, those of a library, a program or a test, or others, those of
   a melange.emit or of a file that cannot be read here. *)
type directory = {
  modules : bool;
  others : bool;
  subdirectories : [ `Apart | `Unqualified | `Qualified ];
  copies : (string * string) list;  (* from where, and which names *)
}

let directories () =
  let known = Hashtbl.create 64 in
  let add dir change =
    let none = { modules = false; others = false; subdirectories = `Apart; copies = [] } in
    let now = Option.value ~default:none (Hashtbl.find_opt known dir) in
    Hashtbl.replace known dir (change now)
  in
  let rec stanza dir = function
    | List (Atom ("copy_files" | "copy_files#") :: arguments) ->
        let globs =
          List.concat_map (function Atom glob -> [ glob ] | List [ Atom "files"; Atom glob ] -> [ glob ] | List _ -> []) arguments
        in
        add dir (fun d ->
            { d with copies = List.map (fun glob -> (plain (Filename.concat dir (Filename.dirname glob)), Filename.basename glob)) globs @ d.copies })
    | List [ Atom "include_subdirs"; Atom "unqualified" ] -> add dir (fun d -> { d with subdirectories = `Unqualified })
    | List [ Atom "include_subdirs"; Atom "qualified" ] -> add dir (fun d -> { d with subdirectories = `Qualified })
    | List (Atom "subdir" :: Atom name :: inside) -> List.iter (stanza (plain (Filename.concat dir name))) inside
    | List (Atom ("library" | "executable" | "executables" | "test" | "tests") :: _) -> add dir (fun d -> { d with modules = true })
    | List (Atom ("melange.emit" | "toplevel" | "include" | "dynamic_include") :: _) -> add dir (fun d -> { d with others = true })
    | _ -> ()
  in
  List.iter (fun file ->
      let dir = Filename.dirname file in
      add dir Fun.id;
      match stanzas (try read file with Sys_error _ -> "") with
      | Some found -> List.iter (stanza dir) found
      | None -> add dir (fun d -> { d with others = true }))
    (dune_files ());
  known

(* The directories that may compile a source: its own, or one above that takes
   in its subdirectories, and those that copy it, as a native build does with
   the sources of the one for the browser. For a Dune file it is its own. *)
let compiled_in known path =
  let dir = Filename.dirname path and name = Filename.basename path in
  let rec above dir =
    match Hashtbl.find_opt known dir with
    | Some { subdirectories = `Unqualified | `Qualified; _ } -> [ dir ]
    | _ -> if dir = "." then [] else above (Filename.dirname dir)
  in
  if is_dune path then [ dir ]
  else
    let own = match Hashtbl.find_opt known dir with Some d when d.modules || d.others -> [ dir ] | _ -> above dir in
    let copying =
      Hashtbl.fold (fun consumer d found -> if List.exists (fun (from, glob) -> from = dir && fits glob name) d.copies then consumer :: found else found) known []
    in
    own @ copying

let within dir = if dir = "." then "" else dir ^ "/"

(* Whether Dune has put the types of a module there, in one of its contexts,
   and after a certain time. A stanza can name its modules and leave out a file
   beside them. So this alone tells, once a build has passed, that the file was
   compiled. Dune removes what no stanza asks for any more. *)
let has_types ?(since = 0.) dir path =
  let entries dir = try Array.to_list (Sys.readdir dir) with Sys_error _ -> [] in
  (* The root of the project can be above. [inside] leads from there to here. *)
  let rec built above inside =
    let build = Filename.concat above "_build" in
    if Sys.file_exists build || Filename.dirname above = above then (build, inside)
    else built (Filename.dirname above) (Filename.basename above :: inside)
  in
  let build, inside = match Sys.getenv_opt "DUNE_BUILD_DIR" with Some build -> (build, []) | None -> built (Sys.getcwd ()) [] in
  let name = String.capitalize_ascii (Filename.remove_extension (Filename.basename path)) in
  let types = if ends path [ ".mli"; ".rei" ] then ".cmti" else ".cmt" in
  let is_it file =
    let stem = Filename.remove_extension file in
    Filename.extension file = types && (String.capitalize_ascii stem = name || String.ends_with ~suffix:("__" ^ name) stem)
  in
  List.exists (fun context ->
      let there = String.concat "/" ((build :: context :: inside) @ [ dir ]) in
      List.exists (fun objects ->
          ends objects [ ".objs"; ".eobjs"; ".mobjs" ]
          && List.exists (fun kind ->
                 let place = String.concat "/" [ there; objects; kind ] in
                 List.exists (fun file -> is_it file && try (Unix.stat (Filename.concat place file)).st_mtime >= since with Unix.Unix_error _ -> false) (entries place))
               [ "byte"; "melange" ])
        (entries there))
    (List.filter (fun name -> name <> "" && name.[0] <> '.' && name <> "install") (entries build))

(* ---- What Dune says *)

(* A text without the codes that colour it on a terminal. *)
let uncoloured text =
  let n = String.length text and out = Buffer.create (String.length text) in
  let rec from i =
    if i < n then
      if text.[i] = '\027' && i + 1 < n && text.[i + 1] = '[' then
        let rec skip j = if j < n && not (text.[j] >= '@' && text.[j] <= '~') then skip (j + 1) else j in
        from (skip (i + 2) + 1)
      else (Buffer.add_char out text.[i]; from (i + 1))
  in
  from 0;
  Buffer.contents out

let contains part text =
  let n = String.length part in
  let rec from i = i + n <= String.length text && (String.sub text i n = part || from (i + 1)) in
  from 0

(* Dune breaks its long lines. *)
let on_one_line text =
  String.map (function '\n' -> ' ' | c -> c) text |> String.split_on_char ' ' |> List.filter (( <> ) "") |> String.concat " "

(* Another build in this directory, which Dune does not wait for. It is all that
   Dune says then: a source that it shows can have such words in it too. *)
let is_busy said =
  let line = on_one_line said in
  (contains "Build requests require a watch-mode server" line || contains "locked the build directory" line)
  && not (List.exists (String.starts_with ~prefix:"File \"") (String.split_on_char '\n' said))

(* How many seconds such a build is waited for, all in all. *)
let patience = ref 15.

(* Its exit code for some targets, and what it said. *)
let rec dune targets =
  (* Forced to colours it writes codes for them, and has the compiler leave out
     the quotes around names. *)
  Unix.putenv "CLICOLOR_FORCE" "0";
  Unix.putenv "OCAML_COLOR" "never";
  (* It takes the outermost project for its root. A checkout inside another one,
     as a worktree can be, is a project of its own. *)
  let root = if Sys.file_exists ".git" && Sys.file_exists "dune-project" then [ "--root"; "." ] else [] in
  let code, out, err = run "dune" (("build" :: root) @ targets) in
  let said = uncoloured (out ^ err) in
  if code <> 0 && !patience > 0. && is_busy said then (
    Unix.sleepf 0.5;
    patience := !patience -. 0.5;
    dune targets)
  else (code, said)

(* One error: the file it is in, or none, its text, and what tells it from
   others: the source it marks and what is said of it. That is without what can
   differ from one time to the next: the numbers of lines and characters, which
   a change above them moves, and the quotes and the word Error, which a Dune
   that watches leaves out. *)
type problem = { file : string; text : string; sign : string }

(* The errors in what Dune said, and not the warnings. A Dune that watches the
   project answers for this one: with whole paths, without the word Error, and
   with some errors said twice. *)
let problems said =
  let root = Sys.getcwd () ^ "/" in
  let relative file =
    let n = String.length root in
    if String.starts_with ~prefix:root file then String.sub file n (String.length file - n) else file
  in
  let digit c = c >= '0' && c <= '9' in
  (* The source under an error with the number of its line, and the marks. *)
  let source line =
    match String.index_opt line '|' with
    | Some i when i > 0 && String.trim (String.sub line 0 i) <> "" && String.for_all (fun c -> digit c || c = ' ') (String.sub line 0 i) ->
        Some (String.sub line (i + 1) (String.length line - i - 1))
    | _ -> None
  in
  let shown line = source line <> None || String.for_all (fun c -> c = '^' || c = '.' || c = ' ') line in
  let blocks =
    List.fold_left (fun blocks line ->
        let located = String.starts_with ~prefix:"File \"" line in
        (* An error in no file, such as a cycle, and not what is said of one. *)
        let alone =
          String.starts_with ~prefix:"Error: " line
          && match blocks with [] -> true | lines :: _ -> List.exists (fun line -> not (shown line || String.starts_with ~prefix:"File \"" line)) lines
        in
        match blocks with
        | _ when String.starts_with ~prefix:"Error: Build failed with" line -> blocks
        | _ when located || alone -> [ line ] :: blocks
        | lines :: before -> (line :: lines) :: before
        | [] -> [])
      []
      (String.split_on_char '\n' said)
    |> List.rev_map List.rev
  in
  let rec without_places = function
    | (("line" | "lines" | "characters") as word) :: number :: rest when number <> "" && digit number.[0] -> word :: without_places rest
    | word :: rest -> word :: without_places rest
    | [] -> []
  in
  (* "Error: " or "Error (warning 32 [unused-value-declaration]): " *)
  let without_error words =
    let from n = String.sub words n (String.length words - n) in
    if String.starts_with ~prefix:"Error: " words then from 7
    else if String.starts_with ~prefix:"Error (" words then match String.index_opt words ':' with Some i when i + 2 <= String.length words -> from (i + 2) | _ -> words
    else words
  in
  let without_quotes text = String.concat "" (String.split_on_char '"' text) in
  let one lines =
    let file, lines =
      match String.split_on_char '"' (List.hd lines) with
      | "File " :: file :: place -> (relative file, Printf.sprintf "File \"%s\"%s" (relative file) (String.concat "\"" place) :: List.tl lines)
      | _ -> ("", lines)
    in
    let words = List.filter (fun line -> not (shown line)) (if file = "" then lines else List.tl lines) |> String.concat " " |> on_one_line in
    let marked = List.filter_map source lines |> String.concat " " |> on_one_line in
    if String.starts_with ~prefix:"Warning " words || String.starts_with ~prefix:"Alert " words then None
    else
      Some
        { file;
          text = String.concat "\n" (List.filter (fun line -> String.trim line <> "") lines);
          sign = Printf.sprintf "%s: %s: %s" file marked (without_error words |> String.split_on_char ' ' |> without_places |> String.concat " " |> without_quotes) }
  in
  let place problem = List.hd (String.split_on_char '\n' problem.text) in
  List.filter_map one blocks
  |> List.fold_left (fun kept p -> if List.exists (fun k -> k.sign = p.sign && place k = place p) kept then kept else p :: kept) []
  |> List.rev

type answer =
  | Passes
  | Fails of { found : problem list; watched : bool }
  | Nothing_there  (* to compile, or a directory that Dune is told to leave out *)
  | Unanswered of string

(* What Dune says of all that is compiled in a directory. Its alias check goes
   as far as the types, for the browser and natively. It leaves out linking,
   bundling and other rules, which take long and say little of a change. *)
let ask_one known dir =
  match dune [ Printf.sprintf "@@%scheck" (within dir) ] with
  | 0, _ -> Passes
  | _, said when contains (Printf.sprintf "No rule found for alias %scheck" (within dir)) (on_one_line said) -> Nothing_there
  | _, said when contains "specified on the command line" (on_one_line said) -> Nothing_there
  | _, said when is_busy said -> Unanswered "Another build is running."
  | _, said -> (
      (* One that watches the project adds the errors of all that it builds
         itself. Those from elsewhere are not to be taken for something here. *)
      let watched = contains "Error: Build failed with" said in
      let here p =
        let from = Filename.dirname p.file in
        if p.file = "" then dir <> "." && contains dir p.text
        else
          from = dir
          ||
          match Hashtbl.find_opt known dir with
          | Some d -> (d.subdirectories <> `Apart && String.starts_with ~prefix:(within dir) p.file) || List.exists (fun (source, _) -> source = from) d.copies
          | None -> false
      in
      match problems said with
      | [] -> Unanswered said
      | all -> Fails { found = (if watched then List.filter here all else all); watched })

(* Together where all pass, as they mostly do, and else one by one: then it is
   clear what belongs to which. *)
let ask known dirs =
  match dirs with
  | _ :: _ :: _ when fst (dune (List.map (fun dir -> Printf.sprintf "@@%scheck" (within dir)) dirs)) = 0 -> List.map (fun dir -> (dir, Passes)) dirs
  | _ -> List.map (fun dir -> (dir, ask_one known dir)) dirs

(* ---- What did not compile before *)

(* [state] names a directory of the caller's. In it is a file for each directory
   that was looked at before the first change there, with the errors of that
   time, or empty if they could not be had. *)
let record state dir = Filename.concat state (Digest.to_hex (Digest.string dir))

let earlier state dir =
  match String.split_on_char '\n' (read (record state dir)) with
  | "looked" :: signs -> Some (List.filter (( <> ) "") signs)
  | _ -> None
  | exception Sys_error _ -> None

let look state paths =
  let known = directories () in
  let dirs =
    List.concat_map (fun path -> match compiled_in known path with [] -> [ Filename.dirname path ] | dirs -> dirs) paths
    |> List.sort_uniq compare
    |> List.filter (fun dir -> not (Sys.file_exists (record state dir)))
  in
  (* Not known, until there is an answer. If this is stopped they stay so: a
     later look would take for old what has been done in the meantime. *)
  List.iter (fun dir -> write (record state dir) "") dirs;
  List.iter (fun (dir, answer) ->
      let known signs = write (record state dir) (String.concat "\n" ("looked" :: signs) ^ "\n") in
      match answer with
      | Passes | Nothing_there -> known []
      | Fails { found; _ } -> known (List.map (fun p -> p.sign) found)
      | Unanswered _ -> ())
    (ask known dirs)

(* The errors that were not there. Of those that read the same, all are given
   if there are more of them now. *)
let fresh earlier found =
  let count sign signs = List.length (List.filter (( = ) sign) signs) in
  let now = List.map (fun p -> p.sign) found in
  List.filter (fun p -> count p.sign now > count p.sign earlier) found

(* ---- What a change did *)

(* A module by its name, for a file of a library, a program or a test. The
   implementation is checked against its interface, which can be there first.
   One of the two can begin with a capital and the other not. *)
let by_name known dir path =
  let name = Filename.remove_extension (Filename.basename path) and below = Filename.dirname path in
  let there name = List.exists (fun suffix -> Sys.file_exists (Filename.concat below (name ^ suffix))) [ ".ml"; ".re" ] in
  let what = if there (String.capitalize_ascii name) || there (String.uncapitalize_ascii name) then "cmt" else "cmti" in
  let groups =
    match Hashtbl.find_opt known dir with
    | Some { subdirectories = `Qualified; _ } when below <> dir && String.starts_with ~prefix:(within dir) below ->
        let n = String.length (within dir) in
        String.split_on_char '/' (String.sub below n (String.length below - n))
    | _ -> []
  in
  Printf.sprintf "%%{%s:%s%s}" what (within dir) (List.map String.capitalize_ascii (groups @ [ name ]) |> String.concat ".")

(* What came of one changed file in one directory. [since] is when the last of
   the changed files was written. *)
let outcome known ~since answer (path, dir) =
  match answer with
  | Nothing_there -> `Nowhere
  | Unanswered why -> `Unanswered why
  | Passes -> if is_dune path || has_types dir path then `Compiles else `Nowhere
  | Fails { found; watched } -> (
      match List.filter (fun p -> p.file = path || p.file = within dir ^ Filename.basename path) found with
      | _ :: _ as mine -> `Broken mine
      | [] -> (
          (* No error in it is not enough, since something that it uses can be
             wrong. Dune is asked for it alone where it knows it by name and does
             not watch. Else types that are younger than the change will do. *)
          let by_types () = if is_source path && has_types ~since dir path then `Compiles else `Unsure in
          match Hashtbl.find_opt known dir with
          | Some { modules = true; others; _ } when is_source path && not watched -> (
              match dune [ by_name known dir path ] with
              | 0, _ -> `Compiles
              | _, said when contains "\"command line\"" said && contains "does not exist" (on_one_line said) -> if others then by_types () else `Nowhere
              | _, said -> match problems said with [] -> by_types () | found -> `Broken found)
          | _ -> by_types ()))

(* Type-checks the changed files wherever they are compiled, and says what is
   wrong with them, and in other files there if Dune did not say so before.
   False if there is an error, or no answer. *)
let build ?state paths =
  let known = directories () in
  let places = List.concat_map (fun path -> List.map (fun dir -> (path, dir)) (compiled_in known path)) paths in
  let answers = ask known (List.sort_uniq compare (List.map snd places)) in
  let since = List.fold_left (fun last path -> max last (Unix.stat path).st_mtime) 0. paths in
  let results = List.map (fun (path, dir) -> ((path, dir), outcome known ~since (List.assoc dir answers) (path, dir))) places in
  let before dir = Option.bind state (fun state -> earlier state dir) in
  let fresh_in dir found = fresh (Option.value ~default:[] (before dir)) found in
  let name (path, dir) = if Filename.dirname path = dir then path else path ^ " in " ^ dir in
  let those choose = List.filter_map (fun (place, result) -> choose place result) results in
  let show n found =
    (* The same error in two copies of a file is shown once. *)
    let like p = (Filename.basename p.file, String.sub p.sign (String.length p.file) (String.length p.sign - String.length p.file)) in
    List.fold_left (fun kept p -> if List.exists (fun k -> k.text = p.text || (k.file <> p.file && like k = like p)) kept then kept else p :: kept) [] found
    |> List.rev_map (fun p -> p.text) |> String.concat "\n"
    |> fun text ->
    print_endline (first_lines n text);
    if List.length (String.split_on_char '\n' text) > n then print_endline "... and more"
  in
  let broken = those (fun place -> function `Broken found -> Some (place, found) | _ -> None) in
  let now, still = List.partition (fun ((_, dir), found) -> fresh_in dir found <> []) broken in
  if now <> [] then (
    say "does not compile" (List.map (fun (place, _) -> name place) now);
    show 30 (List.concat_map (fun ((_, dir), found) -> fresh_in dir found) now));
  if still <> [] then (
    say "does not compile, as before your changes" (List.map (fun (place, _) -> name place) still);
    show 4 (List.concat_map snd still));
  say "compiles" (those (fun (path, dir) -> function `Compiles -> Some (if List.assoc dir answers = Passes then dir else name (path, dir)) | _ -> None));
  say "no error found, but errors in other files keep Dune from telling for certain" (those (fun place -> function `Unsure -> Some (name place) | _ -> None));
  let others =
    List.concat_map (function
        | dir, Fails { found; _ } ->
            let told = List.concat_map (fun ((_, where), found) -> if where = dir then List.map (fun p -> p.text) found else []) broken in
            List.filter (fun p -> not (List.mem p.text told)) (fresh_in dir found) |> List.map (fun p -> (before dir <> None, p))
        | _ -> [])
      answers
  in
  let report since what =
    match List.filter (fun (known, _) -> known = since) others with
    | [] -> ()
    | found -> print_endline what; show 12 (List.map snd found)
  in
  report true "Errors in other files that Dune did not report before your changes:";
  report false "Errors in other files, because of the change or from before it:";
  let unanswered = those (fun (_, dir) -> function `Unanswered why -> Some (dir, why) | _ -> None) in
  if unanswered <> [] then (
    say "whether it compiles is not known" (List.map fst unanswered);
    print_endline (first_lines 12 (snd (List.hd unanswered))));
  let nowhere path = List.for_all (fun ((p, _), result) -> p <> path || result = `Nowhere) results in
  say "not checked, since Dune compiles them nowhere" (List.filter (fun path -> is_source path && nowhere path) paths);
  say "nothing to compile beside" (List.filter (fun path -> is_dune path && nowhere path) paths);
  broken = [] && others = [] && unanswered = []

(* ---- Both, for ./ocai put and for a harness *)

(* [before] gives what was in a file right before the change, None if there was
   no such file, and [expected] what the change left in it, None if that is not
   known. False if something does not compile. *)
let follow ?state ~format ~build:builds ~before ~expected paths =
  if format then lay_out ~before ~expected paths;
  (not builds) || build ?state paths

exception Refused of string

(* The files that something else has just written, each inside the project, in
   one spelling. What git ignores is generated, or somebody's own. *)
let accept raw =
  let refuse why = raise (Refused (raw ^ why)) in
  if not (Filename.is_relative raw) then refuse " is not relative to this directory";
  let parts = List.filter (fun part -> part <> "" && part <> ".") (String.split_on_char '/' raw) in
  if parts = [] || List.mem ".." parts then refuse " is not a file in this directory";
  let path = String.concat "/" parts in
  if not (Sys.file_exists path) || Sys.is_directory path then refuse " is not a file";
  (* A link may lead out of this directory, which the path does not show. *)
  let root = Unix.realpath "." in
  let inside = if String.ends_with ~suffix:"/" root then root else root ^ "/" in
  if not (String.starts_with ~prefix:inside (Unix.realpath path)) then refuse " leads out of this directory";
  let ignored = List.mem "_build" parts || match run "git" [ "check-ignore"; "--quiet"; "--"; path ] with 0, _, _ -> true | _ -> false in
  if ignored then None else Some path

let usage = "Usage: [--no-format] [--no-build] [--texts DIR] [--state DIR] PATH... | --look DIR PATH... | --formatters"

(* --texts DIR names a directory that has, under the paths of the files, in
   before/ what they were right before the change and in after/ what it left in
   them. --look DIR, ahead of a change of files, keeps in DIR what does not
   compile where they are compiled, and --state DIR after it leaves that out.
   --formatters prints the formatters that work here. *)
let main arguments =
  let format = ref true and builds = ref true and texts = ref None and state = ref None in
  let rec options = function
    | "--no-format" :: rest -> format := false; options rest
    | "--no-build" :: rest -> builds := false; options rest
    | "--texts" :: dir :: rest -> texts := Some dir; options rest
    | "--state" :: dir :: rest -> state := Some dir; options rest
    | paths -> paths
  in
  let refused why = prerr_endline why; 2 in
  try
    match arguments with
    | [ "--formatters" ] ->
        List.iter (fun name -> if works name = Ok () then print_endline name) [ "refmt"; "ocamlformat" ];
        0
    (* A file that is still to be written counts too: its directory is there. *)
    | "--look" :: dir :: (_ :: _ as paths) -> look dir (List.map plain (List.filter Filename.is_relative paths)); 0
    | _ -> (
        match options arguments with
        | [] -> refused usage
        | paths when List.exists (String.starts_with ~prefix:"-") paths -> refused usage
        | paths ->
            let paths = List.filter_map accept paths |> List.sort_uniq compare in
            let text what path = Option.bind !texts (fun dir -> try Some (read (String.concat "/" [ dir; what; path ])) with Sys_error _ -> None) in
            let now = List.map (fun path -> (path, read path)) paths in
            let expected path = if !texts = None then List.assoc_opt path now else text "after" path in
            if follow ?state:!state ~format:!format ~build:!builds ~before:(text "before") ~expected paths then 0 else 1)
  with
  | Refused why -> prerr_endline ("ocai: put --after: " ^ why); 1
  | Sys_error why -> prerr_endline ("The check could not go on: " ^ why); 1
  | Unix.Unix_error (error, _, at) -> prerr_endline (Printf.sprintf "The check could not go on: %s: %s" at (Unix.error_message error)); 1
