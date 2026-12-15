# TEST_SCOPE

Find out which code a change affects, and whether that code has tests.

You record a **baseline** of your project. After you change code, TEST_SCOPE compares the
project with the baseline, follows the dependencies, and lists every function and class that
is **changed**, **directly affected** or **indirectly affected**. Anything affected that no
test references is reported, and the CLI exits with an error so CI can fail the build.

- Shows the project as a **graph** (layers, dependencies, impact) or as a **folder tree**
- Click a node to see what it depends on and what uses it
- Edit access levels and dependencies, or add **virtual nodes**, to see the impact of a
  change *before* writing it
- C++17 backend with no third-party dependencies (Linux / macOS)

## Quick start

```bash
# build
cd backend
cmake -S . -B build && cmake --build build

# analyze a project in the browser
./build/testscope serve /path/to/your/project
# open http://127.0.0.1:8080
```

The frontend is plain HTML/CSS/JS. Opened directly from disk (`frontend/index.html`) it runs
in demo mode with sample data.

## Command line

```
testscope scan     <path>                         print the project graph as JSON
testscope baseline <path>                         record the current state as the reference
testscope check    <path> [--json]                compare with the baseline
testscope serve    <path> [--port N] [--web DIR]  start the UI (default port 8080)
```

`check` exit codes: `0` ok · `1` affected code has no test · `2` error or no baseline.

```
$ testscope baseline .
$ # ...edit code...
$ testscope check .
  changed: 1   directly affected: 1   indirectly affected: 2

  [CHANGED] app/core.py::make_token
  [DIRECT] app/core.py::Outer
  [INDIRECT] app/api.py::handler   <-- no test
  [INDIRECT] app/core.py::report   <-- no test

FAIL: 2 affected symbol(s) have no test. Write tests for:
  - app/api.py::handler
  - app/core.py::report
```

The baseline is stored in `<project>/.testscope/baseline.tsv`. It is small and diff-friendly;
commit it if you want CI to compare against it.

## How it works

1. **Scan** — walks the project (skipping hidden folders, `node_modules`, `venv`, `build`, …)
   and finds classes and functions in `.py`, `.js`, `.jsx`, `.mjs`, `.cjs`, `.ts`, `.tsx` files.
   Files under `test/`, `tests/`, `__tests__/` and files named `test_*`, `*_test.*`,
   `*.test.*`, `*.spec.*` are treated as tests, not as part of the graph.
2. **Dependencies** — a symbol depends on every other symbol whose name it uses.
3. **Changes** — each symbol gets a content hash (comments and blank lines ignored). A symbol
   is *changed* if it is new or its hash differs from the baseline. A removed symbol leaves a
   `[removed]` marker, and everything that still mentions it is flagged.
4. **Impact** — a breadth-first walk over dependents: depth 1 is *direct*, deeper is *indirect*.
5. **Tests** — a symbol counts as tested if its name appears in any test file.

Python dunder methods (`__init__`, …) and JS `constructor` belong to their class, so changing
them marks the class as changed.

## Limitations (read before trusting a green check)

The parsers are line-based heuristics, not real compilers.

- **Name-based matching.** Two functions with the same name are not told apart, so you can get
  extra dependencies (false positives). Names shorter than 3 characters are ignored.
- **"Tested" means "mentioned in a test file"**, not "covered when the tests run". A name that
  appears in a test but is never really exercised counts as tested. For real coverage, feed a
  coverage report in (see roadmap).
- Dynamic code (`getattr`, `eval`, reflection, dependency injection by string) is invisible.
- JS arrow functions whose parameter list spans several lines are not detected.
- Only Python and JavaScript/TypeScript are supported.
- The server binds to `127.0.0.1` only and rejects foreign `Host` headers, because it exposes
  your project's structure. Do not put it behind a public proxy.

## Project layout

```
backend/
  CMakeLists.txt
  src/
    model.hpp      Node / Graph structs
    scanner.hpp    directory walk, Python and JS/TS parsers, dependency + test detection
    analysis.hpp   baseline file, removed-symbol handling, impact analysis
    json.hpp       JSON writer
    report.hpp     graph -> JSON (shared by CLI and API)
    server.hpp     HTTP server (POSIX sockets) + API
    main.cpp       CLI
frontend/
  index.html, css/styles.css
  js/store.js      state and data model (shape documented at the top)
  js/analysis.js   impact analysis (mirrors the backend, used for virtual edits)
  js/render.js     DOM rendering
  js/app.js        events and API calls
```

API: `GET /api/graph` · `POST /api/baseline`.

## Roadmap

- [ ] Import coverage reports (coverage.py, lcov) to set `tested` from real execution
- [ ] Real parsers (tree-sitter) instead of line heuristics; more languages
- [ ] Draw dependency edges on the graph
- [ ] Upload a project from the browser instead of pointing at a path
- [ ] Persist virtual nodes into the baseline
- [ ] Windows support for the server
