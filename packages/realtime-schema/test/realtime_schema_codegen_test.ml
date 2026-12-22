let rec find_workspace_root directory =
  let marker = Filename.concat directory "dune-project" in
  if Sys.file_exists marker then
    directory
  else
    let parent = Filename.dirname directory in
    if parent = directory then directory else find_workspace_root parent

let read_file path =
  let channel = open_in_bin path in
  Fun.protect
    ~finally:(fun () -> close_in channel)
    (fun () -> really_input_string channel (in_channel_length channel))

(* The checked-in generated/realtime.sql files are the golden files: if the
   generator's output changes, this test fails until the artifacts are
   regenerated with `pnpm run <demo>:schema:generate`. *)
let golden_trigger_demos =
  List.map
    (fun demo ->
      (demo, Filename.concat (Filename.concat (Filename.concat "demos" demo) "server") "sql"))
    [ "ecommerce"; "llm-chat"; "todo-multiplayer" ]

let golden_triggers_test () =
  let root = find_workspace_root (Sys.getcwd ()) in
  List.iter
    (fun (demo, sql_dir) ->
      let schema = Realtime_schema_parser.parse_directory (Filename.concat root sql_dir) in
      let generated = Realtime_schema_codegen.generated_triggers_sql schema ^ "\n" in
      let golden_path =
        Filename.concat root (Filename.concat sql_dir (Filename.concat "generated" "realtime.sql"))
      in
      let golden = read_file golden_path in
      if generated <> golden then
        let path =
          Filename.concat (Filename.get_temp_dir_name ()) (demo ^ "-realtime-mismatch.sql")
        in
        let channel = open_out_bin path in
        output_string channel generated;
        close_out channel;
        let script =
          match demo with
          | "ecommerce" -> "schema:generate"
          | other -> other ^ ":schema:generate"
        in
        Alcotest.failf
          "generated triggers for %s drifted from %s (new output written to %s; regenerate with `pnpm run %s`)"
          demo golden_path path script
      else ())
    golden_trigger_demos

let parse_string name contents =
  let dir = Filename.temp_dir "realtime_schema_test_" "" in
  let path = Filename.concat dir name in
  Fun.protect
    ~finally:(fun () ->
      if Sys.file_exists path then Sys.remove path;
      Unix.rmdir dir)
    (fun () ->
      Out_channel.with_open_bin path (fun channel -> output_string channel contents);
      Realtime_schema_parser.parse_directory dir)

let primary_key_implies_not_null_test () =
  let schema =
    parse_string "realtime_schema_pk_test.sql"
      {sql|-- @table
-- @id_column id
CREATE TABLE sample (
  id uuid PRIMARY KEY,
  name varchar NOT NULL,
  notes text
);|sql}
  in
  (match schema.Realtime_schema_types.tables with
  | table :: _ ->
    let by_name column_name (column : Realtime_schema_types.column) = column.name = column_name in
    (match List.find_opt (by_name "id") table.Realtime_schema_types.columns with
    | Some id_column ->
      Alcotest.(check bool) "PRIMARY KEY column is not nullable" false id_column.nullable;
      Alcotest.(check bool) "PRIMARY KEY detected" true id_column.primary_key
    | None -> Alcotest.fail "id column not parsed");
    (match List.find_opt (by_name "name") table.Realtime_schema_types.columns with
    | Some name_column -> Alcotest.(check bool) "NOT NULL column is not nullable" false name_column.nullable
    | None -> Alcotest.fail "name column not parsed");
    (match List.find_opt (by_name "notes") table.Realtime_schema_types.columns with
    | Some notes_column -> Alcotest.(check bool) "plain column is nullable" true notes_column.nullable
    | None -> Alcotest.fail "notes column not parsed")
  | [] -> Alcotest.fail "table not parsed")

let triggers_exclude_touch_blocks_test () =
  (* The generator must not emit `UPDATE premise` blocks: that was ecommerce
     specific and ran (and swallowed) an exception on every write in demos
     without a premise table. *)
  let root = find_workspace_root (Sys.getcwd ()) in
  List.iter
    (fun (_, sql_dir) ->
      let schema = Realtime_schema_parser.parse_directory (Filename.concat root sql_dir) in
      let generated = Realtime_schema_codegen.generated_triggers_sql schema in
      let contains_touch =
        try
          ignore (Str.search_forward (Str.regexp_string "UPDATE premise") generated 0);
          true
        with Not_found -> false
      in
      if contains_touch then
        Alcotest.fail ("generated triggers contain dead `UPDATE premise` touch block: " ^ sql_dir))
    golden_trigger_demos

let patch_event_ids_test () =
  let open Realtime_schema_types in
  let open Realtime_schema_codegen in
  let root = find_workspace_root (Sys.getcwd ()) in
  let schema = Realtime_schema_parser.parse_directory (Filename.concat root "demos/ecommerce/server/sql") in
  let table name = List.find (fun (t : table) -> t.name = name) schema.tables in
  let inventory = table "inventory" in
  let plain = { schema with queries = [] } in
  let count text token = List.length (Str.split_delim (Str.regexp_string token) text) - 1 in
  let check label expected sql =
    let patches = String.split_on_char '\n' sql |> List.filter (fun line ->
      count line "payload := json_build_object('type', 'patch'" > 0) in
    Alcotest.(check int) (label ^ ": patch sites") expected (List.length patches);
    List.iter (fun line ->
      Alcotest.(check int) (label ^ ": one eventId per patch") 1
        (count line "'eventId', gen_random_uuid()::text")) patches;
    Alcotest.(check int) (label ^ ": no UUID generation outside patches") expected
      (count sql "gen_random_uuid()")
  in
  check "direct and old channel" 2 (Option.get (direct_trigger_sql plain inventory));
  check "computed channel" 1 (Option.get (direct_trigger_sql plain
    { inventory with broadcast_channel = Some (Computed "'shared'") }));
  let ready = Option.get (direct_trigger_sql schema inventory) in
  check "ready, old channel and fallback deletes" 4 ready;
  (* PostgreSQL can no longer coalesce accidental duplicate DELETEs:
     the two notifications would carry different source identities. *)
  Alcotest.(check int) "skip fallback after notifying the old channel" 1
    (count ready "IF TG_OP = 'UPDATE' AND NOT did_broadcast AND old_channel_name IS NULL THEN");
  check "parent" 2 (Option.get (parent_broadcast_trigger_sql schema (table "inventory_period_map")));
  check "reverse parent" 2 (String.concat "\n" (reverse_parent_triggers_sql schema (table "period")));
  let views = { inventory with broadcast_to_views =
    Some { view_table = "subscriptions"; channel_column = "channel" } } in
  List.iter (fun (label, source) ->
    let sql = Option.get (views_broadcast_trigger_sql source views) in
    check label 2 sql;
    let lines = String.split_on_char '\n' sql |> List.map String.trim in
    let rec check_loops = function
      | line :: ("FOR view_record IN" :: _ as rest) ->
          Alcotest.(check bool) (label ^ ": construct once before channel loop") true
            (String.starts_with ~prefix:"payload := json_build_object(" line);
          1 + check_loops rest
      | _ :: rest -> check_loops rest
      | [] -> 0
    in
    Alcotest.(check int) (label ^ ": delete and data fan-out") 2 (check_loops lines);
    Alcotest.(check int) (label ^ ": notify with existing payload") 2
      (count sql "pg_notify(channel_name, payload::text)"))
    [ "plain views", plain; "ready views", schema ]

let parameter i : Realtime_schema_types.query_param =
  { index = i + 1; column_ref = None; payload_key = None;
    ocaml_type = "string"; sql_type = "text" }

let parameter_identity_test () =
  let escaped_fields count =
    let item = Realtime_schema_codegen.params_hash_code_ast
        ~loc:Ppxlib.Location.none (List.init count parameter) in
    let calls = ref 0 in
    let visitor = object
      inherit Ppxlib.Ast_traverse.iter as super
      method! expression expr =
        (match expr.pexp_desc with
         | Pexp_ident { txt = Ldot (Lident "StoreJson", "escapeQueryParam"); _ } ->
             incr calls
         | _ -> ());
        super#expression expr
    end in
    visitor#structure_item item;
    !calls
  in
  Alcotest.(check int) "single parameter keeps its original key" 0 (escaped_fields 1);
  Alcotest.(check int) "each tuple field is escaped" 3 (escaped_fields 3)

let parameter_limit_test () =
  let generate n =
    Realtime_schema_codegen.param_type_expr_ast ~loc:Ppxlib.Location.none
      ~source_file:"products.sql" ~name:"search_products" (List.init n parameter)
  in
  for count = 0 to 7 do ignore (generate count) done;
  match generate 8 with
  | _ -> Alcotest.fail "expected a located error for eight parameters"
  | exception Ppxlib.Location.Error error ->
      Alcotest.(check string) "diagnostic identifies the SQL declaration"
        "realtime_schema: products.sql: search_products has 8 parameters; at most 7 are supported"
        (Ppxlib.Location.Error.message error)

let () =
  let open Alcotest in
  run "realtime_schema_codegen"
    [ ( "generated_triggers",
        [ test_case "matches checked-in golden files" `Quick golden_triggers_test
        ; test_case "contains no premise touch blocks" `Quick triggers_exclude_touch_blocks_test
        ; test_case "one event ID per patch before fan-out" `Quick patch_event_ids_test
        ] )
    ; ( "parameters",
        [ test_case "escape compound identities" `Quick parameter_identity_test
        ; test_case "tuple limit reports source" `Quick parameter_limit_test ] )
    ; ( "parser",
        [ test_case "PRIMARY KEY implies NOT NULL" `Quick primary_key_implies_not_null_test ] )
    ]
