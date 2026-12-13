> ⚠️ **API Stability**: APIs are **not stable** and are **subject to change**.

## Resync core principles

- **Write Resync in ReasonML, not JavaScript.** Use `.re` for implementations and `.rei` for interfaces, including shared logic, UI, realtime transports, demos and their tests. Melange compiles ReasonML to JavaScript for browsers and Workers. Treat that JavaScript as generated output: do not hand-write or edit it.
- Use typed ReasonML bindings for browser, test and platform APIs. Prefer a compiled ReasonML callback or module over JavaScript strings, including in browser tests. Raw JavaScript is a last resort: isolate it at the interop boundary and document why a typed binding cannot express it.
- Use Dune rules for build steps and typed Melange bindings for plugin APIs. Do not add per-demo Node scripts or load CSS through raw script strings.
- Sane defaults, I should be able to use the software with minimal setup and get started right away.
- All default UI components should be consistently created and fully customizable.
- You should be able to customize the UI components with minimal effort.
- The software UI should only show a "Loading" state when absolutely necessary.
- Prefer server-rendered content, especially on the first visit and on refresh.
