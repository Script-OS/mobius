# Tasks

## 1. Compiler highlight-token collection

- [x] 1.1 Add the compiler-side highlight-token model (token type, modifier bits, source span) and a lexical-category scanner over the existing TokenStream. Prove with new Catch2 cases in `test/semantic_highlight_test.cpp` that keyword, comment, string, number and operator tokens are emitted with correct source positions while non-keyword identifiers are excluded.
- [x] 1.2 Extend `LexicalScope` bindings and `VarBinding` with symbol category/readonly/defaultLibrary metadata, and thread an optional highlight-token collector through `IrGenState` and `generateIR` without enabling it for existing callers. Verify with `test/scope_test.cpp` plus new cases for variables, parameters, functions, classes, enums, interfaces, shadowing and closure capture; confirm existing MLIR snapshots stay unchanged.
- [x] 1.3 Record semantic declarations and references from the codegen paths, including class/interface members, enum items, imports, and builtin bindings. Verify new cases cover declaration/reference types, the call-target method/property rule, namespace versus from-import classification, builtin token kinds, and declaration/readonly/defaultLibrary modifier bits.
- [x] 1.4 Add the default-off collection switch to `CompileManager` and the optional highlight-token field to `CompileResult`; when enabled, merge lexical and semantic tokens, sort and de-duplicate them, and leave the field empty when collection is disabled or compilation fails. Verify with `test/compile_manager_test.cpp` that default-off results are unchanged, enabled results contain expected tokens, and generated MLIR is identical.
- [x] 1.5 Document the optional compiler-side highlight-token collection and scope metadata in `docs/compile.md`, including that build/run paths leave it disabled. Verify the documented flow matches the implemented switch and result field.

## 2. LSP semantic-token support

- [x] 2.1 Add `semanticTokensProvider` to the `initialize` result with the exact `ls-command` legend and `full=true` only. Verify an LSP initialize test observes the legend, `full`, and the absence of range/delta capability fields.
- [x] 2.2 Add the UTF-16 token-span length helper to `lsp_support` and unit tests for BMP, CJK and non-BMP characters. Verify `test/lsp_support_test.cpp` confirms every token extent matches the UTF-16 columns expected by LSP.
- [x] 2.3 Make the diagnostics compile path enable highlight-token collection, retain the successful result, and cache tokens in each tracked `Document` for its current version; clear the cache when compilation fails or the document closes. Verify protocol tests show that didChange refreshes tokens for unsaved text and that a failed compile clears previously valid tokens.
- [x] 2.4 Implement the `textDocument/semanticTokens/full` handler and relative 5-integer encoder using the cached spans and the stable legend; validate sorted non-overlapping input and return empty `data` for unopened, non-`.biu`, or uncompiled documents. Verify protocol tests cover relative encoding, all semantic/lexical categories, modifiers, UTF-16 positions, compile-failure empty results, and the absence of range/delta handling.
- [x] 2.5 Update `docs/cli.md` §9, `docs/roadmap.md`, `docs/PROJECT_OVERVIEW.md`, and the test-count comments in `CMakeLists.txt` to describe the new capability, token scope, capture/empty behavior, and current test inventory. Verify every stale “不提供…语义高亮” statement is removed and the documented commands/capabilities match the implementation.

## 3. Integration verification

- [x] 3.1 Reconfigure, build, and run the complete test suite with `cmake -S . -B build && cmake --build build --target unit_test compiler && ctest --test-dir build --output-on-failure`; confirm all existing and new compiler/LSP tests pass.
- [x] 3.2 Run `openspec validate "add-lsp-semantic-highlighting" --type change --strict` and inspect final artifact status; confirm the change remains implementation-ready with no validation warnings.
- [x] 3.3 Run a manual `biu ls` initialize/semanticTokens smoke against a temporary `.biu` document; confirm the capability and token response are present, diagnostics remain functional, and no workspace files or `.biu_cache` are created.
