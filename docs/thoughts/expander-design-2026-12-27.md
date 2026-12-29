# D3: a new macro expander, in detail

Status: **decided 2026-12-27** (section 8: E1–E4 all A). Nothing in the code has changed. D3 = B was decided on 2026-12-27: a new expander built on sets of scopes (Flatt, "Binding as Sets of Scopes", POPL 2016), written in C. It comes before step 1 (`closed-units-2026-12-27.md`, C4 = B), so that step 1 builds on it. This is phase 2, item 1 of `core-rebuild-2026-12-25.md`.

Counts and timings are from `pre-2.0` at 1edbb36e (Release, LLVM, FFI, own collector).

## 1. Summary

- Expansion becomes **its own pass**, before compilation. The reader's data go in; fully expanded **core forms** come out, with source lines kept. The compiler sees only core forms. Today expansion is interleaved with compilation.
- Every identifier carries a **set of scopes**. A binding form adds a scope to its body; a macro use adds a fresh scope to what the macro introduces. An identifier refers to the binding whose scope set is the largest subset of its own. That one rule gives hygiene, including across libraries.
- In the output, every local variable has a **unique symbol** that keeps its source name for printing. Every global reference names its library binding. This is what step 1 turns into cells.
- `syntax-rules` and `syntax-case` both work on syntax objects. The renaming tricks of today (`def_env`, `local_vars`, `local_macros`, marks turned into odd names) go.
- Akkadian and cuneiform names are **bindings** of the same thing as the English name, for special forms and procedures alike.
- The 50-odd special forms the compiler handles today shrink to a small core. The derived forms (`cond`, `case`, `do`, `when`, `guard` …) become built-in transformers written in C.

## 2. What the code does today

### 2.1 Structure

- `compiler_classic.c` (3,120 lines) and the IR path (`ir_lower.c`, `ir_emit.c`) both recognise special forms by the raw symbol: `classify_head` compares the head with `S_IF`, `S_LET` … (50 comparisons). A local variable with that name turns this off (`shadowed`, #557); otherwise a local binding of `if` cannot exist.
- An Akkadian or cuneiform special-form name is translated to the English symbol before that comparison (`lang_translate`). An Akkadian procedure name is a separate global binding holding the same value (`AKK_PR`, about 1,700 lines of `akkadian_names.h`). So the compiler does not open-code it (#940).
- Macros are looked up while compiling: `resolve_macro` searches the compiler's local macro table, then the target environment, then `GLOBAL_ENV` (#782).
- The compiler's derived forms call procedures by name: `%memv`, `%parameterize`, `%make-record-type` and 25 more. A library that did not import them still has to reach them, so a fixed list of "desugaring names" falls back to the core frame (#526, `desugar_names` in `src/modules.c`).

### 2.2 Hygiene by renaming

`syntax_rules.c` (1,550 lines) renames each symbol that a template introduces, unless it is "protected": bound in the macro's defining environment (`def_env`), or a local macro or local variable at the definition (`local_macros`, `local_vars`, all passed through thread-locals). A free name in a template is then looked up **by name at the use site**. Consequences:
- **Across libraries:** an exported macro whose expansion uses a helper that the library does not export fails with "unbound variable" at the first use. CLAUDE.md and `writing-a-module.md` tell module authors to export every helper.
- **#863:** a quoted symbol in a nested `syntax-rules` template is renamed (`'k` comes out as `k2`).
- **#883:** an error names the renamed identifier (`no-such-name0`).

`syntax_case.c` (670 lines) uses marks (`SynObj{name, mark}`) and turns a marked identifier into a symbol "no user can spell" when the expansion ends. It shares the use-site lookup with `syntax-rules`.

### 2.3 Expansion interleaved with compilation

- **#862:** the box pass compiles a top-level form twice. A `define-syntax` later in a top-level `begin` is registered during the first pass, so the second pass sees the macro at uses that came before it. The meaning of the form then depends on whether some unrelated variable needs a box.
- **#866:** a `case-lambda` clause body is compiled in the enclosing function, so a call to a later internal define in it fails.
- Every new compiler feature has to know about macros, local macro tables and renaming (`Chunk::uses_local_macro`, #114).

### 2.4 Cost today

Expansion is cheap now, and the new expander must keep it cheap:

| | Time |
|---|---|
| Start-up, `(display 1)` | 20 ms wall |
| `tests/r7rs_tests.scm`: read / compile (with expansion) / run | 5.4 / 7.3 / 1,377 ms |
| `(import (srfi 41))` from the `.scc` cache | 4–6 ms |

Uses: 134 files in `tests/` and `lib/` define macros; `lib/` has 193 `define-syntax`es. The interfaces to keep: `syntax-rules` (with a custom ellipsis), `syntax-case`, `with-syntax`, `quasisyntax`, `identifier?`, `bound-identifier=?`, `free-identifier=?`, `datum->syntax`, `syntax->datum`, `generate-temporaries`, `let-syntax`, `letrec-syntax`, `macroexpand`, `macroexpand-1`, `macro?`.

## 3. The design

### 3.1 Syntax objects and scopes

- A **syntax object** is `{datum, scopes, source}`. `datum` is a symbol, or a pair or vector whose elements are syntax objects (or wrapped lazily, as Racket does, so that a large quoted datum is not copied).
- A **scope** is a number with its own table of bindings (as in Racket). A **scope set** is a small sorted array of scopes, with a hash, compared by hash and then member by member. Most sets have fewer than eight scopes. *Changed in piece 1:* sets are not interned. A global table of sets would keep every set made in a long REPL session alive; if comparing sets shows in a profile, a per-set cache of "this set plus that scope" can come later.
- The **binding table** maps a symbol to a short list of (scope set, binding). To resolve an identifier: among the entries for its symbol whose set is a subset of the identifier's set, take the one with the largest set. Two equally large candidates make an "ambiguous" error.
- A **binding** is one of: a local variable (a unique symbol), a global or library variable (library, name), a macro (a transformer), or a core form (an id the expander handles itself).

### 3.2 Scopes are added in four places

1. **Library or top level:** one scope for the whole body. Imports bind names in that scope.
2. **A binding form** (`lambda`, `let-syntax`, a body with internal defines): a new scope added to its body.
3. **A macro use:** a fresh scope is added to the input, the transformer runs, and the same scope is flipped (added where absent, removed where present) on the output. What the transformer introduced keeps the scope; what came from the use loses it again. This is the step that replaces renaming.
4. **A use-site scope** for definitions that a macro introduces in a body, so that a macro cannot define a name that captures a use-site reference by accident (Flatt, section 4).

### 3.3 The output

Fully expanded core forms, as ordinary pairs with source lines (`SrcPair`, #971):
- **Locals:** each binder becomes a fresh **uninterned** symbol whose printed name is the source name. Every reference uses that same symbol. The compiler's local lookup is unchanged, and no two variables can share a name. Uninterned symbols with a print name also fix `gensym` (#975), and they make #883 go away: an error prints the source name.
- **Globals:** a reference is `(%global lib name)` (or the plain symbol for the top level). Step 1 resolves that to a cell.
- **Core forms:** `quote`, `if`, `define`, `set!`, `lambda`, `case-lambda`, `begin`, `letrec*`, `let-values`, plus the curry forms the compiler needs to see (section 3.6, decision E2).

Because expansion ends before compilation starts, the compiler can compile a form as many times as it needs. #862 cannot happen.

### 3.4 Bodies

A body (lambda, library, program, `let`) is expanded in two steps, as R7RS describes:
1. expand forms only as far as needed to find definitions (`define`, `define-values`, `define-record-type`, `define-syntax`, `begin` splicing), registering macros as they are found;
2. expand the expressions, then output `letrec*`.

`case-lambda` clauses are expanded as lambdas of their own, which fixes #866.

### 3.5 `syntax-rules` and `syntax-case`

- `syntax-case` works on syntax objects directly. Pattern variables are bindings in the transformer's scope; `#'tmpl` builds a syntax object. The current `%sc\x01env` frames and marks go.
- `syntax-rules` is implemented in C on top of the same matcher (patterns, ellipsis depth, a custom ellipsis, literals compared with `free-identifier=?`). The matcher of `syntax_rules.c` (`sr_match_pattern`, `sr_instantiate`) is reused for the shape of the match; the renaming (`sr_is_protected` and its thread-locals) is deleted.
- A quoted datum in a template is quoted as written: `syntax->datum` strips the scopes. That fixes #863.

### 3.6 Derived forms

`cond`, `case`, `and`, `or`, `when`, `unless`, `let`, `let*`, `letrec`, named `let`, `do`, `delay`, `delay-force`, `parameterize`, `guard`, `receive`, `define-record-type`, `quasiquote`, `cond-expand`, `include`, and the curry forms `symbolic`, `with-assumptions`, `define-rule`, `define-ruleset` and `define-algebra` become **transformers written in C** that output core forms. They refer to the procedures they need (`memv`, `%parameterize` …) as bindings of the core library, not by name. So the desugaring-names list (#526) goes, and a library sees nothing it did not import.

A derived form whose expansion the compiler handles worse than the special form it handles today stays a core form (decision E2). Candidates: named `let` and `do` (loops), `case` (jump tables, if the compiler makes any), `guard` (the compiler's `%guard-*` forms).

#### As built in 2e-1 (2026-12-28)

Decided 2026-12-28, from measurements in Release with the new expander:

| Form | Special form | Its expansion | Decision |
|---|---|---|---|
| `cond`, `case`, `let*`, `receive`, `when`, `unless`, `do` | — | same time | transformer |
| `let` | 385 ms | `((lambda …) …)`: 492 ms | transformer, and the compiler lowers a literal lambda call as a let (now 406 against 413 ms) |
| named `let` | 218 ms | `letrec`: 240 ms | stays core |
| `and`, `or` | — | `or` needs a temporary | stay core |

- The operands are expanded as before. `dv_lower` (`src/expand/derived.c`) then rewrites the result into core forms. Every local is already an uninterned symbol, and so is every temporary the rewrite makes, so the rewrite needs no scopes of its own.
- A pair headed by a core form or a %-procedure is marked generated, so the compiler takes the head as the core's (#557, #560).
- `do` becomes a named let whose loop variable prints as `<do>`, the name the profilers leave out.
- `guard` becomes the same core forms that `compile_guard` built, with uninterned temporaries in place of numbered names.
- On malformed operands the form is passed to the compiler unchanged, so its error messages stay the same.
- 2e-2 does `define-record-type` and the CAS forms, which do work at compile time.

### 3.7 Libraries, phases and caches

- **Phases:** implicit, as in Chez. One instance of each library serves both expansion and run time. A `syntax-case` transformer can call any procedure it imports. It cannot call a procedure defined in its own unit (C2 = A already says so for units).
- **Exported macros:** a macro's template keeps its library's scope, so its free identifiers resolve to the library's own bindings, exported or not. The "export every helper" rule goes.
- **`.scc`:** a library's cache also holds its macros:
  - a `syntax-rules` macro as its rules;
  - a `syntax-case` macro as a procedure in the library's code.

  Syntax objects in either are written with their scopes as numbers local to the library. Loading renumbers them.

#### As built in 2d (2026-12-28)

2d takes L1 = A and L2 = B: libraries keep their top-level bindings in their environments, and import, export and the filters stay in `modules.c`.
- Each top-level environment has a scope of its own (`env_scope`). A form compiled in it carries that scope and the core scope.
- A name that no local binding claims is looked up by name in the environment of the newest environment scope of the identifier. Each scope set records that scope when it is built (`ScopeSet.env`), so the lookup costs one hash probe, not a walk.
- A macro there is the new expander's:
  - a `syntax-rules` transformer is read again from its rules, with the scopes of the environment it was made in;
  - a procedural one is stored as a primitive that holds the procedure, its environment and whether it is direct.
  The binding is made once and kept in `Syntax.xb`. Any other macro (an old-expander one) resolves to its name, and the compiler expands its uses, as before.
- An import copies values (`modules_import`), so it brings macros as it brings procedures. Nothing in the expander changes on import.
- A top-level `define-syntax` defines the macro in the environment at expansion time, so later forms of the same compile see it. A `define` of a name in the same compile is noted in the compile's own scope, so later forms see a variable before the definition runs.
- A top-level procedural macro is emitted as `(%expander-transformer <expanded expression> 'direct ['env])`. The environment is left out in the global environment, so a script's unit stays cacheable. A library's units are compiled at run time and never cached.
- If the compiler meets a use of such a macro in code that the expander passed through to it (inside an old macro's transformer, say), it calls the primitive on the form. That expands the form here and hands back the output.

So an exported macro reaches its library's unexported macros (L1 gives this). Its free template names that are variables still mean what they mean by name where the macro is used (L2 = B). The "export every helper" rule ends for variables in step 1, with cells.

### 3.8 Akkadian and cuneiform names

The core library binds each Akkadian and cuneiform name to the same binding as the English one, keyword or procedure. Then:
- the compiler never sees an Akkadian name, and `lang_translate` leaves the compiler;
- `(matāḫum a b)` expands to the same reference as `(+ a b)`, so it is open-coded (#940; the measured gap was 74%);
- a local variable named `šumma` shadows the keyword, as a local `if` would.

#### Piece 3, as decided (2026-12-29)

What the code did before piece 3: an Akkadian procedure name was a separate variable holding the same value as the English one; an Akkadian form name was translated to English by its spelling (`lang_translate`). Every alias meant the core thing, except one: in the new expander, `nikkassū` (`values`) followed a program's own `values` (#1029).

**P1. What an alias of a form means after a program takes over the English name (#1029).**
- *A. The alias names the core form (chosen).* As the procedure aliases do, as the old expander did, and as a binding imported from the core library would: a program's own `define` of `values` makes another binding.
- *B. The alias follows the English name.* The procedure aliases would have to change too.

**P2. Forms and imports (#1028).**
- *A. Forms stay visible everywhere, as before, and an import can also give a form a new name: rename, prefix, or a library that re-exports it (chosen).* Breaks nothing. `only` and `except` still cannot hide a form.
- *B. As R7RS: a form is visible only if imported.* `(import (only (scheme base) define))` would leave `if` unbound; eight test files, and code outside the repository, import `(scheme base)` with `only`, `except` or `prefix`.

**P3. Akkadian procedure names as fast as the English ones (#940).**
- *A. The open-coded opcodes (`+`, `car`, ...) also take the alias spellings, and check the alias's own variable when they run (chosen).* The meaning is the same as before.
- *B. An alias shares the English name's location, as a renamed binding would.* `(set! + f)` would change `matāḫum` too.

**Decided 2026-12-29 (Scáth): P1 = A, P2 = A, P3 = A.**

How it is built:
- The new expander binds each Akkadian and cuneiform form name in its core scope to the form, as it binds the English name. A local variable of that name shadows it, as before.
- Where the English name of a form is hidden (#557) and a use reached the core form through an alias, the expander's output names the form by its Akkadian spelling, which the compiler still translates and never hides. Piece 5, which takes `lang_translate` out of the compiler, needs another marker for this.
- An import that renames or prefixes a form, or a library that exports a form, binds the new name to a macro whose transformer puts the English name back (old expander), and whose new-expander binding is the form itself.
- The open-code table in `ir_emit.c` matches each alias spelling of its names as well.

How it was built, after review:
- Where the English name of a form is hidden (#557) and a use reached the core form through an alias, the output is a generated pair (`PAIR_GENERATED`), which the compiler reads as the form whatever local or definition has the name. A renamed form's old-expander transformer builds the same. This replaces the first version's trick of writing the Akkadian spelling, and does not depend on `lang_translate`, so piece 5 keeps it.
- A rename onto the name of a form a definition may take over, `(rename (scheme base) (if when))`, makes that name the import's. Onto another form's name (`let`), the form stays.

Left as they are, with the reasons:
- `(export (rename if lif))`: export renaming is not supported at all yet (`register_library`); a form is no exception.
- In the new expander, a top-level `define-syntax` of an Akkadian form name (`lū`, `or`) no longer replaces the form; the form stays, as it does for its English name and as the old expander did. A `define-syntax` in a body still shadows it.
- In the new expander, a `syntax-rules` literal `and` now matches `u` and `𒌋`, which are the same binding (free-identifier=?). The old expander compares spellings; piece 5 removes the difference.
- A renamed form used as a value prints as an object, where the English name is "unbound variable".

### 3.9 `eval`, environments and the REPL

- `(environment '(scheme base))` is a fresh top-level scope with those imports. The global macros of the REPL are not in it (#782).
- The REPL's top level is one scope that grows. A `define-syntax` there is seen by later input. A use before the definition is a procedure call, as now.
- `macroexpand` returns `syntax->datum` of the expansion, with renamed locals printed by their source names.

## 4. What changes for a coder

| | Today | After |
|---|---|---|
| An exported macro uses an unexported helper | "unbound variable" at the first use | works |
| A library macro's template names something that only the **importer** defines | found by name at the use site | not found (hygiene); the macro must take it as an argument, or use `datum->syntax` |
| `'k` inside a nested template | `k2` (#863) | `k` |
| Error about an identifier introduced by a macro | `no-such-name0` (#883) | `no-such-name` |
| `(eval '(m) (environment …))` with a top-level macro `m` | expands `m` (#782) | `m` is unbound there |
| A local variable named `if` or `šumma` | only the special forms checked by `shadowed` | any keyword can be shadowed |
| `(gensym)` | may equal an existing symbol (#975) | always fresh |

The second row is the one real break: intentional capture across a library boundary. The parallel test run (section 6) will count how often it happens in `lib/` and `tests/`.

## 5. Pieces of work

1. **Uninterned symbols with print names; syntax objects, scope sets, the binding table.** Fixes #975 on its own.
2. **The expander**, behind a switch (`CURRY_EXPANDER=new`):
   - core forms and bodies;
   - `syntax-rules` and `syntax-case`;
   - the derived forms in C;
   - libraries, imports and exports;
   - the REPL, `eval` and `environment`.

   CI runs the whole test suite under both expanders.
3. **Akkadian and cuneiform names as bindings.**
4. **Macros in `.scc`.**
5. **The switch:** the new expander becomes the only one. Deleted:
   - the renaming in `syntax_rules.c` and the marks in `syntax_case.c`;
   - the compiler's macro tables (`resolve_macro`, `syntax_locals`, `local_vars`, `local_macros`, `uses_local_macro`);
   - the derived-form cases and `lang_translate` in `classify_head`;
   - `desugar_names`;
   - the "export every helper" rule in CLAUDE.md and `writing-a-module.md`.

Exit, as phase 2 item 1 of the rebuild note:
- all tests pass on macOS and Linux, Debug and Release;
- #863, #862, #866, #883 and #782 are closed, and #940 is closed for the open-coded names;
- `alias-akkadian` runs as fast as `alias-english`;
- start-up stays at 20 ms, within the noise;
- the compile time of `tests/r7rs_tests.scm`, expansion included, is no more than 1.5× today's 7.3 ms;
- the gate shows no run-time change. Expansion only affects compile time, except where E2 moves a form.

This is the largest piece of C in phase 2. My guess is 4,000 to 6,000 lines in a new `src/expand/`, against about 3,000 lines deleted.

## 6. Risks

- **Capture across libraries** (section 4, second row). Code outside this repository may rely on it. Parallel running in piece 2 measures it in this repository first.
- **Compile speed.** Resolving through scope sets does more work per identifier than today's renaming. Small sorted arrays, a hash per set and lazy wrapping are the answers. The exit criterion holds the line.
- **Source lines through expansion.** Every syntax object carries its source, and the output pairs are source pairs. An error inside macro output should name the line of the macro use; piece 2 adds tests for it.
- **Two expanders at once** for the length of piece 2. The switch is one place (`compiler_compile` and the library loader), and the old path is deleted in piece 5, not kept.
- **Curry's own forms** (`symbolic`, `define-rule`, `define-algebra`) have little test coverage of their edge cases. Their transformers are ported one by one against today's output (`macroexpand` before and after).

## 7. Not in this step

- The high IR and cells (step 1, after this).
- Deleting `compiler_classic.c`. That happens with step 1, when the IR becomes the only path.
- An expander written in Scheme (D3 = C), possible later without changing the interface.

## 8. Decisions

**E1. What the expander gives the compiler.**
- *A. Core forms as pairs, with unique uninterned symbols for locals (recommended).* For: the compiler's model does not change; `macroexpand` output is readable; step 1's high IR can take the same input. Against: a later IR pass re-walks pairs, which is a little slower than walking structs.
- *B. A new tree of C structs (an AST) with resolved bindings.* For: faster to walk; bindings are explicit. Against: both compilers would have to be rewritten now, which is step 1's job (C4 = B put the expander first so that step 1 builds on it, not so that the expander does step 1's work).

**Decided 2026-12-27 (Scáth): A.**

**E2. Which forms the compiler keeps.**
- *A. Derived forms become C transformers; a form stays in the compiler only where expanding it measurably slows the gate (recommended).* For: a small compiler; one place that defines each form; the rule is "measured", not a guess. Against: some forms are moved and maybe moved back.
- *B. Keep today's 50 special forms in the compiler; the expander only expands macros and resolves names.* For: least change to the compiler. Against: the compiler keeps its desugarings by name (#526) and `classify_head`; two places know about forms.

**Decided 2026-12-27 (Scáth): A.**

**E3. Phases.**
- *A. Implicit phasing, as Chez does (recommended).* For: no `(for … expand)` in R7RS code; one instance of each library. Against: a library imported only for its macros is still instantiated at run time.
- *B. Explicit R6RS phases.* For: exact. Against: R7RS has no syntax for them; more work in the expander for no gain that curry code needs.

**Decided 2026-12-27 (Scáth): A.**

**E4. Capture across library boundaries** (section 4, second row).
- *A. Hygienic: a template's free names resolve where the macro was defined (recommended).* For: the R7RS meaning; it is what makes the "export every helper" rule unnecessary. Against: a library macro that deliberately used a name the importer defines breaks, and must use `datum->syntax`.
- *B. Fall back to the use site when the definition site does not bind the name.* For: today's behaviour survives. Against: the fall-back is exactly the non-hygiene of today; a typo in a macro resolves to whatever the user happens to define.

**Decided 2026-12-27 (Scáth): A.**
