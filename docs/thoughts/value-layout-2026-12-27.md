# D1: the value layout, in detail

Status: **decided 2026-12-27** (L1–L4 as recommended, section 6). Nothing in the code has changed yet. Phase 1, step 4 of `core-rebuild-2026-12-25.md`. D1 = B ("4 low tag bits, headerless pairs and flonums in typed segments") was decided on 2026-12-25; this note fixes the details of B before any code is written.

Counts are from `pre-2.0` at bd090508 (2026-12-27), after the reserved region (#966).

## 1. Summary

- Keep everything about today's values that works: 62-bit fixnums with the tag `01`, characters, `#t`/`#f`/`'()` and the other immediates, all with the same bits as now.
- Use bits 2 and 3 of a **heap pointer** (today always zero, since objects are 16-byte aligned) to say which kind of object it points to: an object with a header, a pair, a flonum, or a bytecode closure.
- Pairs and flonums lose their header and become 16 bytes. Every other object keeps a header, shrunk from 16 to 8 bytes.
- `pair?`, `flonum?` and the VM's "is this a bytecode closure?" test become a mask and a compare, with no memory read.
- The source line that the reader stores in a pair's header moves to a separate kind of segment, for pairs read from source code (L3).
- Boehm leaves `pre-2.0` in this step (D4.5, already decided): headerless pairs need typed segments, which only the own collector has.

This differs from the sketch in section 6.1 of the rebuild note, which moved fixnums to tag `0` and gave every heap pointer a non-zero tag. Section 3 explains why I now recommend keeping today's low two bits.

## 2. What the code depends on today

| What | Uses | Files | Changes in this step? |
|---|---|---|---|
| `vis_pair` | 668 | 38 | Definition only |
| `vcar` / `vcdr` | 723 / 710 | 35 | Definition only |
| `vis_flonum` / `vfloat` | 142 / 71 | 17 / 12 | Definition only |
| `vfix` / `vunfix` | 539 / 289 | 32 / 29 | No (L1 = A) |
| `V_FALSE` and other immediates | 1,187 | 61 | No |
| `vptr` (pointer to value) | 240 | 40 | No for headed objects; typed for pairs, flonums, closures (section 5.2) |
| `vunptr` (value to pointer) | 92 | 11 | Definition only |
| `vis_type` / `vtype` | 66 / 8 | 8 / 5 | Definition only; `vtype` still returns `T_PAIR` and `T_FLONUM` |
| Pairs built by hand (`hdr.type = T_PAIR`, `scm_cons` among them) | 20 | 13 | Yes: the header writes go |
| Hand-built flonums | 1 | 1 | Yes (`numeric.c`) |
| Bytecode closure creation | 1 | 1 | Yes (`vm.c`) |
| Pair source line / "generated" mark in `hdr.flags` | 24 | 9 | Yes (L3) |
| `hdr.fwd` writes | 4 | 2 | Removed |
| LLVM back end (`bcjit.cpp`, `jit.cpp`) | 14 tag or layout uses | 2 | Yes: pair test, `car`/`cdr` offsets, hand-built pairs |
| `.scc` immediates (`scc.c`) | written as raw 64-bit words | 1 | No (L1 = A); flonums are written by value |

Already in place on `pre-2.0`:
- **Typed segments.** `SEG_PAIR` and `SEG_FLONUM` exist (C1, C2), with one allocation entry each (`gc_alloc_pair`, `gc_alloc_flonum`).
- **Interior pointers.** The marker finds an object from any address inside it (`seg_object_start` divides the offset by the object size). A tagged pointer is the object's address plus 4, 8 or 12, always inside the object (the smallest is 16 bytes), so conservative scanning keeps working unchanged.
- **16-byte alignment.** Every size class is a multiple of 16; the two static marker objects in `reader.c` are declared `aligned(16)`.

Modules: twelve in-tree C modules still include internal headers (D2 is not done yet). None of them builds a pair or flonum by hand or writes `hdr.fwd`. They use the value macros, so they recompile and work. f64vector and typedvec move into the core anyway (Q1).

## 3. The tag layout

### 3.1 Recommended (L1 = A)

| Bits 3..0 | Meaning | Change from today |
|---|---|---|
| `xx01` | fixnum, 62 bits | none |
| `xx10` | character (code point in bits 8 and up) | none |
| `xx11` | other immediate (`#f` `0x03`, `#t` `0x07`, `'()` `0x0B`, ...) | none |
| `0000` | object with an 8-byte header (`type`, `flags`) | header 16 → 8 bytes |
| `0100` | **pair**, no header: `car`, `cdr` | new; 32 → 16 bytes |
| `1000` | **flonum**, no header: one `double` | new; 32 → 16 bytes |
| `1100` | **bytecode closure**, header kept | new tag |

So: "a heap pointer" is still "low two bits `00` and not zero", as today; bits 2 and 3 then give the kind. The tests become:

```c
#define vis_ptr(v)     (((v) & 3) == 0 && (v) != 0)   /* unchanged */
#define vis_pair(v)    (((v) & 15) == 4)
#define vis_flonum(v)  (((v) & 15) == 8)
#define vis_bcclo(v)   (((v) & 15) == 12)
#define vis_hdr(v)     (((v) & 15) == 0 && (v) != 0)
#define vcar(v)        (((Pair *)((v) - 4))->car)    /* folds into the load's offset */
```

`vtype(v)` still answers for every value, so the `switch (vtype(v))` code and the 66 `vis_type` uses keep working:

```c
static inline uint32_t vtype(val_t v) {
    if (!vis_ptr(v)) return 0;
    switch (v & 12) {
    case 0:  return ((Hdr *)v)->type;
    case 4:  return T_PAIR;
    case 8:  return T_FLONUM;
    default: return T_BCCLOSURE;
    }
}
```

### 3.2 The alternatives

- **B. Fixnums with tag `00`, 62 bits (Chez's choice).** Two fixnums are added or subtracted with no correction, and multiplied with one shift. But: (1) the zero word becomes the fixnum 0. Today it is never a valid value, so a slot that was never filled in shows up as an error; with B it reads as 0. (2) Every heap pointer then needs a non-zero tag, so all 240 `vptr` sites, the 92 `vunptr` sites and every header access change, not only pairs and flonums. (3) `vfix`, `vunfix`, the immediates' encoding, the `.scc` format and the back end's fixnum code all change.
- **C. Fixnums with tag `0`, 63 bits.** As B, and the range doubles (to ±2^62). Only 8 patterns remain for everything else. Today's range is not a limit anyone has met: `in_fixnum_range` is already ±2^61.

What A costs against B: adding two fixnums that are both variables needs one more instruction (`a + b - 1`), as now. A constant added to a variable (`(+ i 1)`, `(- n 2)`) costs the same in both. In the VM, one instruction is small against the cost of dispatch; in native code (phase 3) it can matter in tight loops. **If phase 3 shows it matters, B can still be done then**, as a change inside the core, once modules use only `curry.h` (D2).

### 3.3 Why a closure tag, and not symbols

- **Closure.** The VM's call path tests for a bytecode closure first, and native code (phase 3) will test "is this the procedure I expect?" on every call it cannot prove. A tag makes that a register test. There is one creation site.
- **Symbols** (the rebuild note's sketch gave them a tag). `symbol?` is common in the expander and compiler, but `eq?` on symbols needs no tag, and a symbol tag would break the rule "heap pointer = low two bits `00`". Left as a header object.
- **Vectors and strings.** Their accessors read the length for the bounds check, which is next to the header in the same cache line, so a tag saves little.

Spare: none among heap pointers with this layout; immediates use `xx11` sparsely (six values), so a future need can be met there, or by L1 = B in phase 3.

## 4. Sizes

| Object | Today (own collector) | After |
|---|---|---|
| Pair | 32 bytes (16 header + 16) | **16** |
| Flonum | 32 bytes (16 header + 8, rounded up) | **16** |
| Source pair (L3) | 32 | 32 (car, cdr, line and mark) |
| Bytecode closure, n free variables | 16 + fields + 8n | 8 less (rounded to 16) |
| Vector of n | 16 + 8 + 8n | 8 less (rounded to 16) |
| Every other object | | 8 less before rounding to 16; often no change, sometimes one class smaller |

Under Boehm today a pair is 48 bytes. List code and float code allocate half the bytes they do now, so they fill segments half as fast and collect half as often.

## 5. How the change is made

### 5.1 Header

`Hdr` becomes `{ uint32_t type; uint32_t flags; }`. `fwd`, `GC_FORWARDED`, `vis_forwarded` and `hdr_fwd` go (unused since October). Offsets in the LLVM back end come from `offsetof` and follow automatically.

### 5.2 Making a value from a pointer

`vptr` becomes typed with C11 `_Generic`:

```c
#define vptr(p) _Generic((p), \
    Pair *:      vptr_pair,   \
    Flonum *:    vptr_flo,    \
    BcClosure *: vptr_bcclo,  \
    default:     vptr_hdr)(p)
```

The 240 call sites do not change. A call through `void *` or `Hdr *` takes the header path; in Debug builds `vptr_hdr` checks that the object's segment is not a pair or flonum segment, so a mistake fails at once in the tests rather than reading a header that does not exist. `vunptr(T, v)` clears the low four bits.

The 20 places that allocate a pair and write `hdr.type = T_PAIR` themselves (`scm_cons` is one) drop the header writes and return `vptr(p)` with `p` a `Pair *`, which the `_Generic` tags.

Done in step 4, with two changes from the text above:
- `vunptr(T, v)` is unchanged and is for objects with a header (tag 0). The tagged kinds have their own accessors, `as_pair`, `as_flo` and `as_bcclosure`, which subtract the known tag: `(Pair *)(v - 4)`. A constant subtraction folds into the load's offset, so `vcar` stays one load; clearing the low bits would add an instruction to every access.
- `vtype` returns `T_BCCLOSURE` from the tag as well, with no load. In Debug builds it stops if an untagged value points to a bytecode closure, which catches a closure made into a value through `void *` (closures live in ordinary object segments, so the segment check cannot).

### 5.3 The LLVM back end

`bcjit.cpp`: the inline `pair?` test reads the header today (`pair_hdr` block); it becomes a mask and compare with no load. `car`/`cdr` offsets become `-4` and `+4`. `jit.cpp` builds rest-argument lists by hand; its header writes go too.

### 5.4 Source lines on pairs (L3)

The reader stores each list element's source line in its pair's `hdr.flags`, and the expander sets a "generated" bit there (`PAIR_LINE`, `PAIR_GENERATED`; 24 uses in 9 files: reader, `syntax_case.c`, `ir_lower.c`, `ir_emit.c`, `compiler.c`, `compiler_classic.c`, `runtime.c`, `record_type.c`). Headerless pairs have nowhere to put it. Recommended (L3 = A): a third pair kind, **source pairs**, in segments of their own (`SEG_SRCPAIR`, 32-byte slots: `car`, `cdr`, line, mark). They carry the pair tag, so every pair operation works on them unchanged. `pair_line(v)` looks the segment up (`seg_lookup`, a lock-free table read) and returns 0 for an ordinary pair. Only the reader, when reading source for the compiler, and the expander make source pairs.

Done in step 3: `scm_read_source` (used for scripts, the REPL, `load`, `include`, libraries and the core library) makes source pairs, and `read` makes ordinary ones, so data a program reads costs nothing extra. Quoted lists in source are source pairs too. `scm_cons_src(car, cdr, src)` makes one (an ordinary pair when `src` is 0); `pair_line` and `pair_generated` read it.

### 5.5 Order of pull requests

Each one into `pre-2.0`, with the gate, merged before the next starts (no stacking):
1. **Header to 8 bytes** (5.1). Works under both collectors; measured by itself (flonums 32 → 16 already; pairs stay 32 until step 4).
2. **Boehm removed from `pre-2.0`** (D4.5): the own collector is the only one; the Boehm CI jobs on `pre-2.0` go; #798 no longer applies there.
3. **Source pairs** (5.4).
4. **Tags, headerless pairs and flonums, the closure tag**, with the back end (5.2, 5.3). The step with the gain.

## 6. Decisions for Scáth

**L1. Fixnum tag and width.**
- *A. Keep fixnums at tag `01`, 62 bits; use bits 2–3 of heap pointers for the kind* (section 3.1). For: no change to fixnums, characters, immediates or `.scc`; the zero word stays invalid, so unfilled slots are still caught; most of the 240 `vptr` sites need no change. Against: adding two variables keeps one correcting instruction.
- *B. Fixnums at tag `00`, 62 bits (Chez).* For: fixnum add, subtract and multiply need no correction. Against: the zero word becomes fixnum 0, so unfilled slots silently read as 0; every pointer conversion and the `.scc` format change.
- *C. Fixnums at tag `0`, 63 bits.* As B, plus a wider range that nobody needs, and fewer tags.
- *Recommended: A.* It keeps every gain of D1 = B, changes the least, and keeps a safety property. B can still be done in phase 3 if native code shows the one instruction matters.
- **Decided 2026-12-27 (Scáth): A.**

**L2. Which heap kinds get a tag.**
- *A. Pair, flonum, bytecode closure* (section 3.3). *B. Pair and flonum only.* *C. Also symbols* (needs L1 = B or C).
- *Recommended: A.* The closure tag is for phase 3's call path; it costs one creation site.
- **Decided 2026-12-27 (Scáth): A.**

**L3. Where a pair's source line goes.**
- *A. Source pairs in their own segment kind* (5.4). For: no table, no weak references (the own collector has none yet), no cost for ordinary pairs. Against: a third pair kind in the allocator.
- *B. A side table from pair to line, filled by the reader.* For: no new segment kind. Against: it keeps the pairs alive unless it is weak or cleared at the right moment, and every pair the reader makes pays a table insert.
- *C. Keep an 8-byte header on every pair.* Against: pairs stay 32 bytes after rounding, which loses the main gain.
- *Recommended: A*, until the new expander (D3) carries source locations in its syntax objects; then source pairs may go.
- **Decided 2026-12-27 (Scáth): A.**

**L4. Order** (5.5): header first, then Boehm out, then source pairs, then tags. *Recommended: as listed.* Step 2 makes `pre-2.0` own-collector only, as D4.5 decided; I list it so that it is not a surprise.
- **Decided 2026-12-27 (Scáth): as listed.**

## 7. What does not break

- **Scheme code:** nothing. The fixnum range, every type and every predicate stay as they are.
- **`curry.h` modules:** nothing; they use functions.
- **In-tree modules that use the internal macros:** they recompile.
- **Out-of-tree modules** that include internal headers: they must be rebuilt, as after any release. Any that build a pair by hand break; none in the tree does.
- **`.scc` files:** the format does not change with L1 = A. They are rebuilt anyway, since the cache key includes the source hash.

## 8. Expected effect, and how it is measured

The gain should show in the allocation group of r7rs-benchmarks (`deriv`, `destruc`, `graphs`, `earley`, `nboyer`, `sboyer`, `conform`; 9–43× Chez on 2026-12-27) and the float group (`mbrot`, `mbrotZ`, `nucleic`, `ray`, `fft`). I do not give a number in advance: each PR runs the gate and r7rs-benchmarks, and step 1 alone shows what the flonum half is worth. The call group (`fib`, `tak`, `ack`, 14–44×) and `call/cc` will not move much; they are steps 1–3 of the performance plan and D6.
