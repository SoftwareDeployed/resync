/**
 * After the `write` and `edit` calls of a message, formats what they changed,
 * type-checks it and shows the agent the first error. ocai.ts says how.
 *
 * The extension can do two more things. This project uses only the check.
 * `OCAI_PI= pi` starts a session without it.
 *
 * This file is the project's own. The others here are copies from
 * https://github.com/SoftwareDeployed/ocaml-ai-experiment, where
 * `./ocai bootstrap --pi PATH_TO_THIS_PROJECT` brings them up to date.
 */
import { ocai } from "./ocai.ts";

export default ocai("check");
