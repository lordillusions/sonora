# Sonora application control

Sonora provides a shared message-thread control API, the **Sonora AI** panel and an MCP bridge for external agents.
On macOS, open **View > Sonora AI** (Cmd+Shift+P), choose **Codex** or **Claude Code** and type directly in Sonora.
Use **Model** to select an available CLI model. **Approvals** offers **Ask first**, **Auto edits** and **Auto all**
for the current project. The agent uses its existing CLI login and a private MCP channel. You can also choose **Native LLM** to use a configured
provider. See [NATIVE_LLM.md](NATIVE_LLM.md) for setup, approvals and history, and [CONTROL_API.md](CONTROL_API.md)
for operations. **External MCP** is a separate, project-wide grant for users sending prompts outside the app.

The Serum recipe requires the scanned **Serum 2 instrument VST3, version 2.0.24 or 2.1.5**, a 4/4 project and a usable plugin
installation. It adds a new MIDI track at bar 1, keeps the current tempo, creates D#m/B/F#/C# chords over 16 beats,
and prepares an original seven-voice supersaw configuration using the plugin's initialized Default Shapes wavetable.
No vendor preset or wavetable data is copied into the repository. This is the real hosted plugin.

Both external MCP agents and the optional native LLM reason over the same typed tools (42 in MCP 0.8, 33 in the native
adapter). The surface covers the whole project: song settings, creating/grouping/moving/deleting tracks, clip properties,
splits and regions, take lanes, automation (tracks, returns, main and tempo), MIDI notes, locators, native and plug-in devices
(VST3, VST2, Audio Units) on tracks, returns and main, the live mixer, transport, Session launching, recording, in-place save,
plug-in scan, save a copy, audio export, view control, plug-in editor windows, clip/track media jobs (freeze, bounce, reverse, crop, warp, audio to MIDI, strip silence) and audio import. Undoable edits come back with an undo token; live actions say they are not undoable. Project creation, opening, Save As and dedicated EQ editing are supported. See the limitations section in CONTROL_API.md for scene management, stem separation and Resynth.
Inspect the tool descriptions, they state units, ID sources and what is asynchronous.

## Projects and mixing

Use `sonora_project_save_as` to keep an untitled project and continue working. For a separate set, use
`sonora_project_create`, then `sonora_project_open` when the user wants to switch. Re-enable access after
switching. Inspect existing devices before inserting an effect. For multiple tonal changes use
`sonora_devices_eq` with one list of bands. See [projects and EQ](CONTROL_API.md#working-with-projects-and-eq-eight-agt-10).

For audio, choose **Audio** or **Selected clip** in the dock. External clients can use
[`sonora_clip_listen`](CONTROL_API.md#listening-to-audio-agt-12) to get a WAV, spectrogram and measurements.

## Connect an MCP client

1. In the intended open project, enable **External MCP** in Sonora AI. This grants same-user local agents
   access to read audio and edit that project. It is disabled again on project switch or app exit.
2. Install the bridge dependencies with `npm ci --prefix packages/mcp-server` from the repository root. Node.js 22 or later
   is required for this development package. SDK and schema-library versions are pinned in its lockfile.
3. Configure the MCP client to launch Node with an absolute path to `packages/mcp-server/server.mjs`. For this checkout,
   an example configuration is:

```json
{
  "mcpServers": {
    "sonora": {
      "command": "/opt/homebrew/bin/node",
      "args": ["/path/to/sonora/packages/mcp-server/server.mjs"]
    }
  }
}
```

4. Ask the agent to list Sonora instances, attach to the explicit instance/document you selected, inspect the project,
   and execute the requested workflow. The bridge does not follow the foreground window or silently switch documents.

The official MCP SDK v2 handles modern 2026-07-28 discovery/metadata and legacy initialize-based clients. Tests cover
both protocol eras. This package is a local stdio bridge; it opens no HTTP or LAN listener. The current grant is scoped
to the project and local OS user, with owner-only credentials; per-client pairing/scopes and a bundled Node runtime
are future release work. Do not share registry credentials or commit them to projects.

The app shows MCP operation outcomes in Sonora AI. Request activity means an authenticated request was received;
stdio MCP does not provide a persistent connected-client session. The bridge exposes this guide's API companion as
the read-only resource `sonora://docs/control-v1`.

### Codex on this Mac

Codex uses TOML rather than the generic client JSON above. The shared user configuration is
`~/.codex/config.toml`; keep other server entries intact. This checkout is registered as:

```toml
[mcp_servers.sonora]
command = "/opt/homebrew/bin/node"
args = ["/path/to/sonora/packages/mcp-server/server.mjs"]
tool_timeout_sec = 150
```

The timeout accommodates the bridge's bounded native-operation wait. No credential belongs in this configuration.
For a fresh installation, after installing dependencies, the equivalent registration command is:

```bash
codex mcp add sonora -- /opt/homebrew/bin/node /path/to/sonora/packages/mcp-server/server.mjs
codex mcp get sonora
```

See the [official Codex MCP configuration documentation](https://developers.openai.com/codex/mcp/).
The client starts the bridge on demand over stdio; no daemon, HTTP endpoint, port forwarding or firewall change is needed.
For a manual stdio launch, run the absolute Node command above; closing stdin or pressing Ctrl+C stops that bridge.
Removing the client registration is `codex mcp remove sonora`. Disabling the checkbox in Sonora revokes project access
independently of the client registration. Do not remove other MCP servers or quit an app with unsaved work to reconnect.

After changing configuration, use a new Codex session that loads it. If the current desktop session does not show
`sonora`, reload its MCP configuration or restart the client when convenient; editing the file does not retrofit the
tool catalog of an already running conversation. In Sonora, choose the intended project, open **View > Sonora AI**, and
explicitly enable **External MCP**. Then ask Codex to list instances, attach to the chosen instance/document, and
inspect it without edits. An empty instance list means no enabled project was discovered; it is not an app-control pass.

## Verification

The real app is exercised by `node packages/mcp-server/app-smoke.mjs` (Debug build, disposable set; see CONTROL_API.md "Testing the app hooks").

```bash
./build/tests/sonora_tests 'control'                  # includes "control coverage" (AGT-7e)
./build/tests/sonora_tests 'agent:'
./build/tools/control_probe
./build/tools/control_probe --vital                    # second-vendor generic VST3 check
./build/tools/control_probe --native-snapshot
python3 scripts/test_native_agent.py --probe ./build/tools/control_probe
npm test --prefix packages/mcp-server
```

`control_probe` creates its own temporary Sonora-authored project. It tests the real Serum instance, MIDI, state
save/reload, offline WAV output and undo/redo without opening an audio device or touching a user's running project.
Its printed output paths contain the disposable set and audio audition. Plugin execution should always have an
outer watchdog; the in-process host cannot safely recover a stuck plugin constructor.

For another build directory, set `SONORA_CONTROL_PROBE` to its absolute `tools/control_probe` path when running the MCP
tests. A native assistant screenshot complements `ui_snapshot`, which only renders the Skia tree.

## MIDI and generic VST3 workflow

Ask the agent to inspect the project and clip, then use `sonora_edits_apply` with `notes.add`, `notes.update`,
`notes.delete` or `notes.replace`. Arrangement locators (markers) use `locator.add`, `locator.update` and `locator.delete`
with the `locatorId`s that inspect lists (see CONTROL_API.md "Arrangement locators"). `sonora_clip_get` returns revision-scoped note indices and supports paging;
`scene`/`laneId` select Session/take clips. Each batch is one undo step.

For a plugin, inspect `sonora_parameters_get`, choose exact writable ID/name pairs and call `sonora_parameters_set`
with normalized values. It captures the live before-state, prepares/reload-verifies an isolated edited state and
commits a processor replacement. Use the returned new device ID. Undo restores the captured state and prior ID.
Authored automation is rejected. Arbitrary GUI-only controls/preset dialogs are not parameter tools.

The offline probe and MCP integration test save/reload their own edited disposable projects and verify note data and
real Serum parameter values, including undo/redo. The optional `--vital` probe separately verifies generic
Vital 1.5.5 Volume control, save/reload and undo/redo (requires the scanned plugin). `sonora_project_save` saves in place, `sonora_project_save_copy` and `sonora_project_export_audio` write new files; save-as is not exposed.
Restart/reload the stdio bridge after updating it and open the rebuilt app to load the new native service.

## Native controls and device insertion

Ask the agent to inspect the project, list `sonora_devices_catalog`, and insert an exact catalogue entry using
`sonora_devices_insert` on a selected existing track. For example, add Utility, inspect `sonora_parameters_get`, then
send `{parameterId: "Gain", name: "Gain", value: 0.5}` via `sonora_parameters_set`. Use the returned new device ID.
Native normalized writes are also supported and use the descriptor's linear range. Read ranges and choices first.
VST3 writes continue to require normalized values.

`sonora_devices_remove` removes an exact top-level device and retains its live state for undo. A second instrument
is rejected rather than silently replacing the first. Default order is MIDI effects → instrument → audio effects.
All mutations retain document/revision/idempotency guards. The native LLM uses the same operations. See
[CONTROL_API.md](CONTROL_API.md) for automation, units, content requirements and remaining coverage gaps.
