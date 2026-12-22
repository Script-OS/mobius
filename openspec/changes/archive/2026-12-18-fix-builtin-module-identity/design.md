# Design

## Context

See `proposal.md` - Why. The current runtime has three relevant pieces:

- `ctx->builtins` stores the builtin module object and is the anchor used by type checks.
- Builtin init (`biu_module$init$builtin`) constructs all builtin content objects and overwrites `ctx->builtins` with the module it just populated.
- `biu_import` treats root `builtin` like any other module name: it checks `moduleCache`, and on a miss it creates a new module shell and invokes the supplied init. Startup initializes a builtin but does not put it in `moduleCache`; test/host fixtures can also pre-initialize a builtin without a cache entry.

The previous module-closure fix makes late module bindings visible, but a compiled `import builtin` can still create a second builtin and replace `ctx->builtins`. Type objects saved before the import (`builtin.Any`, `builtin.Int`, etc.) then no longer match the types used after the import.

## Goals / Non-Goals

**Goals:**

- Treat `ctx->builtins` as the canonical builtin identity when it is present.
- Return the canonical builtin for root `builtin` imports without creating a module shell or running builtin init.
- Keep the existing first-import path when no builtin exists, and keep ordinary user-module import/cache behavior unchanged.
- Make builtin imports and the module cache unable to expose a second builtin instance.
- Cover late builtin import, duplicate imports, cache-unavailable operation, malformed-anchor errors, and type-anchor identity in JIT and native tests.

**Non-Goals:**

- Change the builtin content set, object layout, type-system matching, or builtin module name/reserved-name policy.
- Change the standard module init protocol: direct low-level callers still initialize the shell they provide.
- Add a new runtime registry or `runtime_ctx` field; `ctx->builtins` remains the anchor.
- Repair or silently replace a corrupted builtin anchor.
- Change ordinary user module cache/init semantics or the module-closure behavior delivered by the previous change.

## Decisions

### 1. Resolve `builtin` through the canonical anchor before normal import

For a root import whose single segment is `builtin`, resolve against `ctx->builtins` before attempting full-name construction, cache lookup, or module-shell creation.

- If `ctx->builtins` is a valid module named `builtin`, return it immediately and do not invoke the supplied `mod_init`.
- If `ctx->builtins` is non-null but not a legal builtin module, set the runtime error and fail the import. Do not fall back to creating another builtin.
- If `ctx->builtins` is empty, keep the current cache/create/init path.

This makes startup-initialized builtin, host-preloaded builtin, cache-miss imports, and cache-unavailable imports all converge on the same object. Validation happens before any new module object is allocated.

Alternative considered: seed `moduleCache` at startup and rely on the existing cache-first path. This does not cover host/test contexts that pre-initialize builtin without caching, and the cache is allowed to be unavailable during degradation. The identity anchor must be consulted directly.

### 2. Preserve the first-import initialization path

When `ctx->builtins` is absent, root `builtin` remains on the existing path: a cache hit returns the cached module, and a cache miss creates the module shell, invokes builtin init once, and lets init set `ctx->builtins`. After that, the anchor branch takes over and prevents a second initialization.

This keeps the current behavior of contexts that have never initialized builtin and avoids introducing a new global registry. A cache entry appearing while the anchor is empty is not a normal language-runtime state; the change does not add an auto-repair rule for it.

### 3. Keep the module cache subordinate to the anchor

If `moduleCache` and `callerFrame` are usable and the canonical builtin is returned, best-effort update the root `builtin` cache entry to point at that anchor. The entry should not cause a later import to return a different builtin. Cache synchronization must not replace the anchor or lead to a new module; if caching is unavailable or fails, the import still returns the anchor.

The module cache remains an index for discovered/imported modules, not the source of builtin identity. Ordinary user-module entries, path containers, and child tables keep their existing shape and behavior.

Alternative considered: make the cache entry authoritative and keep the anchor secondary. A stale cache entry can already point at a previous module, so that would preserve the duplicate-object bug. Alternative considered: leave the cache untouched and only short-circuit imports. That satisfies import identity, but a stale builtin cache entry could still expose a different object to internal cache probes; syncing is defensive and cheap.

### 4. Leave the low-level builtin init protocol unchanged

Builtin init remains "populate the supplied module shell and set `ctx->builtins`." Uniqueness is enforced at the creation/import boundary: once an anchor exists, no new shell is created and init is not called through the language runtime path. Changing init to reject a second supplied shell would not solve the fact that callers already constructed that shell, and returning a different module would violate the standard init contract.

Alternative considered: make builtin init idempotent by returning the existing anchor. The standard init protocol expects the callee shell to be returned, while `biu_import` has already allocated the new shell; this would either break the init contract or still allocate a duplicate object.

### 5. Verification strategy

- Runtime unit tests: preloaded anchor plus import keeps the pointer, does not invoke init, preserves the anchor and type-anchor objects, and keeps the cache entry aligned when caching is available; first import on an empty context still initializes once; cache-unavailable import still returns the anchor; a malformed anchor errors without creating/initializing a new builtin; GC/pin behavior remains valid.
- JIT/compiler tests: compiled `import builtin` / `from builtin import ...` bindings point at the fixture's canonical builtin; a top-level function defined before `from builtin import Int` still calls successfully with its earlier type anchors.
- Native/JIT end-to-end: the same late builtin-import program succeeds under both `biu build` output and `biu run`.
- Regression suites: existing `Ops`, `Import`, `Builtin`, `Def`, `JitRun`, and `Cli` tests remain green; ordinary module-cache behavior is unchanged.

## Risks / Trade-offs

- **Existing tests or embedders that preload a builtin without setting a valid anchor** → They now either get the anchor or an explicit malformed-anchor error instead of silently creating a replacement. Update fixtures to use the canonical anchor/init path; tests should assert the new error rather than a second module.
- **Stale module-cache entry** → Import still returns the anchor; best-effort cache synchronization corrects the entry when possible. If the cache cannot be written, later imports also resolve through the anchor.
- **Cache synchronization adds allocation/traversal on builtin imports** → The builtin is expected to be a root singleton; the work is bounded by the one segment. Failure is non-fatal and cannot cause a new builtin.
- **Low-level direct builtin init calls** → A host that directly initializes another shell can still overwrite the anchor; that is outside the language import path. The design keeps the standard init contract and does not attempt to make arbitrary direct initialization safe.
- **Raw anchor ownership** → `ctx->builtins` is not itself a GC root; existing startup/import pin ownership is retained. Tests should check that canonical builtin remains reachable across GC and that no new module/pin object is created.
- **Malformed anchor diagnostics** → Corrupt anchor state becomes a surfaced runtime error instead of silent duplication; this is intentional for identity integrity.

## Migration Plan

No data migration or syntax migration is required. The change is a runtime behavior fix: standard programs use the same generated `biu_import` calls and keep the same module names and codegen. Existing builtin content/type layout remains compatible.

## Open Questions

None.
