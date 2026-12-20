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
        ] )
    ; ( "parameters",
        [ test_case "escape compound identities" `Quick parameter_identity_test
        ; test_case "tuple limit reports source" `Quick parameter_limit_test ] )
    ; ( "parser",
        [ test_case "PRIMARY KEY implies NOT NULL" `Quick primary_key_implies_not_null_test ] )
    ]
