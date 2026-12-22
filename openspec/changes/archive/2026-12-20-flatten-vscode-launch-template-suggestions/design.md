# Design

## Context

See `proposal.md` - Why. The current implementation in `tools/vscode/src/launchTemplates.ts` registers one `json`/`jsonc` completion provider returning a single `Mobius` item. Selecting that item invokes the internal `mobius.debug.insertLaunchConfiguration` command, whose handler calls `pickMobiusLaunchTemplate()` (`vscode.window.showQuickPick`) before inserting the chosen File/Package template through the existing JSONC insertion path.

Both the Add Configuration command's suggestions and ordinary `launch.json` completion use that same provider. The extension already contributes `onCommand:debug.addConfiguration` activation, starts the language server lazily, and keeps CodeLLDB's `lldb` type and snippets untouched.

## Goals / Non-Goals

**Goals:**

- Make `Mobius: Debug File` and `Mobius: Debug Package` two direct completion entries in `launch.json`.
- Insert the selected template immediately, without a second File/Package quick pick.
- Reuse the existing template data, workspace detection, position validation, and JSONC insertion logic.
- Keep Add Configuration cold-start activation and lazy language-server behavior unchanged.

**Non-Goals:**

- Do not add a new debug type, CodeLLDB `configurationSnippets`, or a second debugger contribution.
- Do not try to distinguish Add Configuration from manual completion; both share the provider and are flattened together.
- Do not change template configuration fields, automatic debug builds, language-server startup rules, or existing commands.
- Do not add a user-visible command or change `tools/vscode/package.json` activation events.

## Decisions

### 1. Build two direct completion items from the existing template choices

The completion provider already has authoritative template metadata in `mobiusLaunchTemplateChoices()`, including each template's `kind`, `label`, and configuration. Return one `CompletionItem` per choice instead of one aggregate item:

- label: the template name (`Mobius: Debug File` / `Mobius: Debug Package`);
- detail/documentation: indicate that selecting the item inserts that template directly;
- `insertText: ''` and a command that passes the target document URI, position, and template `kind` to the internal insertion command.

This preserves the established command-based insertion path and avoids relying on the CodeLLDB snippet merge rules or adding any debugger contribution. Showing two custom items is the smallest change that satisfies the requested flat presentation.

### 2. Remove the aggregate item and the File/Package picker from the completion path

Delete the `Mobius` aggregate completion item and `pickMobiusLaunchTemplate()`. Selecting either direct item must directly resolve the template and write it; there is no intermediate UI. The internal command gains a template-kind argument and validates it against the known choices (using a small pure lookup helper), so a missing or invalid argument fails with a clear error rather than silently choosing a template.

Alternative considered: keep the quick pick as a fallback for a missing kind. Rejected because it leaves a user-visible picker path and dead interaction code in an interaction explicitly requested to remove. The internal command is not a contributed/public command; only the extension's completion items call it.

### 3. Apply the flat presentation to both Add Configuration and manual completion

Add Configuration and ordinary `launch.json` completion go through the same completion provider. There is no reliable VSCode API signal for whether suggestions were triggered by the built-in `debug.addConfiguration` command or by Ctrl+Space; document-change or command-interception heuristics would be brittle and could change behavior based on timing. Both entry paths therefore show the same two direct items. This scope was confirmed with the user and avoids an implementation that guesses at the trigger source.

### 4. Verify both pure logic and the VSCode interaction

Extend the existing launch-template Node tests for the template-kind lookup and the two template choices. The completion-item rendering, suggestion list, absence of the picker, coexistence with CodeLLDB suggestions, and manual-completion behavior are verified manually in VSCode 1.143.1 + CodeLLDB 1.12.1. Also recheck non-Mobius workspaces and lazy language-server activation, since the completion provider activation path is shared.

## Risks / Trade-offs

- **[Two entries appear in ordinary completion too]** → Confirmed scope; both paths use one provider, and documenting the behavior avoids a mismatch between Add Configuration and manual completion.
- **[Losing the picker cancellation step]** → Closing the suggestion list or pressing Esc leaves the document unchanged; the existing position/document checks still guard the insertion command.
- **[Internal command argument changes]** → The command is not contributed in the manifest; search confirms the completion provider is its caller. Invalid/missing arguments are rejected explicitly.
- **[UI behavior is not fully covered by Node tests]** → Add pure tests for lookup/template metadata and manually verify the suggestion list and direct insertion in both entry paths.

## Migration Plan

No user configuration or existing `launch.json` data migration is needed. Reloading the extension picks up the new completion behavior. Rollback restores the aggregate `Mobius` completion item and the File/Package picker; no manifest or data rollback is required.
