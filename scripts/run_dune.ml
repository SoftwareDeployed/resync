(* Runs dune in the root of the repository, but not for ever:

     ocaml scripts/run_dune.ml build @all-apps
     ocaml scripts/run_dune.ml exec ./packages/.../test.exe

   DUNE_TIMEOUT sets the limit in seconds, or 0 for none. This is for AI agents,
   whose tools cannot always stop dune. *)
#directory "+unix";;
#load "unix.cma";;

let limit =
  Option.fold ~none:120 ~some:int_of_string (Sys.getenv_opt "DUNE_TIMEOUT")

let give_up code reason =
  prerr_endline reason;
  exit code

(* Why dune has to stop, and since when. A signal can come at any moment, so it
   only leaves a note here. *)
let stop = ref None

let ask code reason =
  if !stop = None then stop := Some (code, reason, Unix.gettimeofday ())

let () =
  let arguments = List.tl (Array.to_list Sys.argv) in
  if arguments = [] then
    give_up 1 "Usage: ocaml scripts/run_dune.ml <arguments of dune>";
  Sys.chdir (Filename.concat (Filename.dirname Sys.argv.(0)) "..");
  let on signal code reason =
    Sys.set_signal signal (Sys.Signal_handle (fun _ -> ask code reason))
  in
  on Sys.sigint 130 "dune was interrupted";
  on Sys.sigterm 143 "dune was asked to stop";
  let dune =
    try
      Unix.create_process "dune"
        (Array.of_list ("dune" :: arguments))
        Unix.stdin Unix.stdout Unix.stderr
    with Unix.Unix_error _ -> give_up 127 "dune is not on the PATH"
  in
  let start = Unix.gettimeofday () in
  let rec wait ~is_told =
    match Unix.waitpid [ Unix.WNOHANG ] dune with
    | 0, _ ->
      let now = Unix.gettimeofday () in
      if limit > 0 && now -. start > float_of_int limit then
        ask 124
          (Printf.sprintf
             "dune timed out after %d s (DUNE_TIMEOUT sets the limit)" limit);
      (* Dune ends its own processes if it is asked to stop. What it runs may
         not listen, so it does not get long. *)
      let is_told =
        match !stop with
        | None -> false
        | Some (_, _, since) ->
          if not is_told then Unix.kill dune Sys.sigterm
          else if now -. since > 5. then Unix.kill dune Sys.sigkill;
          true
      in
      Unix.sleepf 0.02;
      wait ~is_told
    | _, status -> status
  in
  let status = wait ~is_told:false in
  match (!stop, status) with
  | Some (code, reason, _), _ -> give_up code reason
  | None, Unix.WEXITED code -> exit code
  | None, (Unix.WSIGNALED _ | Unix.WSTOPPED _) -> give_up 1 "dune was stopped"
