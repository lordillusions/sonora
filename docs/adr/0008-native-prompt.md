# ADR 0008 — Agent Control and optional native text input

Status: accepted, amended for CLI-backed chat on macOS, 2026-12-18.

ADR 0004 continues to govern DAW rendering. The dock uses an AppKit region beside the canvas hosted through
a JUCE `NSViewComponent`. Its `NSTextView` composer and selectable results default to Codex or Claude Code.
The optional Native LLM composer requires an enabled provider, valid endpoint/model and Keychain credential.

AGT-11 uses a bundled, dependency-free Node helper to launch the chosen CLI with an isolated MCP configuration.
Each turn owns a private Unix socket and a stdio server. Only the message thread can dispatch a tool. It uses the
same typed catalogue, target validation and control service as Native LLM, with per-operation approval by default.
AGT-13 keeps approval policy in memory for this document. The CLI model preference persists per agent in
user defaults. A separate short-lived helper queries the selected CLI without opening an MCP socket or sending
a prompt. The CLI receives the chosen model as an argument on each turn.
The external registry grant is independent. Sonora persists bounded, project-scoped CLI chat text and provider
session IDs. Sessions are dedicated to Sonora, without general desktop UI automation.

This supplies OS text selection, text undo, Unicode, IME and accessibility semantics without implementing another text
engine inside Skia. Return submits only when no IME marked text is present; Shift+Return inserts a line. Entering the
composer releases held computer MIDI/mapping keys. The sibling layout avoids drawing native controls over the Metal
surface. Skia/raster canvas behavior remains independent of the assistant.

The first dock has a bounded width and can be shown through View > Sonora AI or Cmd+Shift+P. A draggable divider,
structured action cards and broader VoiceOver/input qualification remain AGT-5/UI-16 work.
Native-view screenshots must supplement `ui_snapshot`, which renders the Skia widget tree only.

Native provider keys were later added alongside MCP. AGT-6a uses a small C++ worker plus Apple's
NSURLSession/Keychain instead of shipping a new TypeScript runtime. It calls the same validated message-thread service
directly; it does not require the external MCP grant. The broader helper-isolation proposal remains future work.
Provider protocol shaping is separate from transport and app execution, with injectable deterministic fixtures.
Metadata may persist locally; credentials never enter the model context, project XML or settings JSON. Native provider conversations
and action transcripts are not persisted. See `../agent/NATIVE_LLM.md` for bounds and verification limits.
