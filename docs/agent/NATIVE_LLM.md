# Sonora AI on macOS

Open **View > Sonora AI** (Cmd+Shift+P). Click **Codex** or **Claude Code**, then type directly into the dock.
Enter sends, Shift+Enter adds a line and Return during IME composition commits the marked text. Prompt shortcuts
insert text for review. You can leave **External MCP** off.

## Codex and Claude Code

Use a current Node.js installation and sign in once with the relevant CLI. This build was tested with Node 26.8.1,
Codex 0.172.0 and Claude Code 2.1.337. Sonora searches common macOS install paths and the app's PATH.
**Open** indicates a running process. **Installed** means Sonora found an executable. Neither guarantees an active
login or identifies a specific desktop window. Sonora starts a dedicated CLI turn and resumes compatible project
chats by session ID. It never types into other windows or reads unrelated chat histories. A missing or expired
provider session may require **New chat**.

Each message shares the prompt, selection IDs, current view and, in DJ view, the loaded decks' analysis and
playback status. DJ context is read-only. Tool calls can disclose project metadata, paths, MIDI and parameter
values to the selected agent. The private MCP connection stays local. The CLI may use a cloud provider, account
quota and its own session storage. Sonora does not need a separate model key for either route.

### Model and approvals

**Model** lists the models reported by the selected CLI. Choose **CLI default** to omit the model override or
**Refresh models…** after a login or CLI change. Discovery sends no chat prompt or project data. The dock remembers
one choice per CLI on this Mac and applies it to the next message, including in resumed conversations. An unlisted
choice stays visible until changed. If your account or resumed session rejects a model, switch back to the default
or try a new chat.

**Approvals** applies to both in-app CLI agents for the current project. Changing the setting can release a
pending request immediately. Switching projects or quitting restores **Ask first**.

| Mode | What runs automatically |
| --- | --- |
| Ask first | Project metadata reads and the excerpt you explicitly send |
| Auto edits | Also undoable edits, including track and device removal. Imports and undo/redo still require review |
| Auto all | Also project audio, other excerpts, file operations, saves, exports, history, transport and recording |

Automatic calls still use the same document, revision and target checks. **Auto all** can share project audio
with the CLI provider and perform actions without undo. It does not enable external MCP access or **Send WAV**
to another provider.

The dock shows read receipts and replies as they arrive. When prompted, review the requested
change, use **Review details…** for the full arguments and choose **Approve once** or **Decline**. Decline ends
the turn. **Stop** cancels remaining work. Neither reverses a completed edit. **Undo agent edit** applies only
to the latest eligible transaction, with intervening-change checks. Live actions such as playback and file
saves cannot be undone this way. A turn has a five-minute limit including approval time, and a 48-call budget.

**Chats** reopens earlier conversations in this project for this agent. **New chat** starts fresh.
For a saved set, Sonora keeps up to eight conversations per file path and agent, each with up to 40 recent
messages and a session ID in owner-only JSON files under `~/Library/Application Support/Sonora/Conversations`.
The files contain plain text. Sonora does not add tool receipts or CLI credentials. Avoid pasting secrets into chat. Close Sonora before removing these files
to clear the local history. This does not remove the CLI's own history. Untitled sets use in-memory history.
Switching files stops a running request. Save As changes the path used for future chats.

## Attach audio

Click **Audio**, drop a file into the message or paste a file copied in Finder. **Selected clip** attaches
the current audio clip without importing or exporting anything. Choose the start in seconds, then send. One excerpt
of up to 12 seconds is included per message. Remove it with ×. Chat history keeps the attachment name and time
range. To share it again on a new turn, attach it again.

The CLI receives timed measurements. It can request the WAV and spectrogram, request another window of an attached
file or ask for a project clip. Other windows and project audio need approval unless you choose **Auto all**. Tested Codex and Claude Code CLIs
used measurements and spectrograms because the model did not receive playable WAV input. A receipt confirms what
Sonora supplied, not which modalities the provider consumed.

For direct listening, configure an audio-capable native **Chat Completions** model such as a compatible Gemini model
and select **Send WAV** on an attachment. This sends an [input_audio WAV block](https://aistudio.google.com/docs/openai#audio-understanding)
to that provider. In CLI mode the checkbox asks the native model for separate listening notes and shares those
notes with the agent. This is an extra provider call. Without the checkbox, the native route gets measurements
only. CLI tools still provide the WAV to the CLI itself. Client and provider retention policies apply.

## Other routes

**External MCP** opens the separate external control endpoint. Other local clients with that grant
can inspect and edit the project without the in-chat review. Switching projects or quitting revokes it.

**Native LLM > Configure…** retains the optional direct provider path. Choose a provider, model and endpoint,
enter the API key and choose **Save & Enable**. The native composer requires a valid configuration and stored
credential. **Disable native LLM** keeps the credential. **Remove saved key** deletes it for that provider and
endpoint. Neither action disables Codex or Claude Code. Native prompts run through the existing native tool loop,
without the CLI approval step. The remaining provider and HTTP limits below apply to Native LLM.

## Provider presets

Defaults checked against official documentation on 2026-10-16. They are editable starting points, not a promise that
every account has access to a model. Custom endpoints must implement tool calling for the chosen protocol.

| Provider | Base URL | Default model | Protocol |
| --- | --- | --- | --- |
| OpenAI | `https://api.openai.com/v1` | `gpt-6.1-sol` | Responses |
| Anthropic | `https://api.anthropic.com/v1` | `claude-sonnet-5-5` | Anthropic Messages |
| Gemini | `https://generativelanguage.googleapis.com/v1beta/openai` | `gemini-3.8-flash` | Chat Completions |
| DeepSeek | `https://api.deepseek.com` | `deepseek-flash` | Chat Completions |
| GLM / Z.ai | `https://api.z.ai/api/paas/v4` | `glm-5.3` | Chat Completions |
| OpenRouter | `https://openrouter.ai/api/v1` | `~openai/gpt-sol-latest` | Chat Completions |
| Custom / OpenAI compatible | Enter your endpoint | Enter its model ID | Chat Completions, editable |

Use the base URL, without `/responses`, `/chat/completions` or `/messages`; Sonora appends the selected protocol's path.
HTTPS is required except for HTTP on loopback. URLs containing credentials, queries or fragments are rejected. Redirects
are refused, so authentication cannot follow a redirect to another service. Editing the endpoint or protocol requires
a credential for that exact configuration; another host's saved key is never silently reused.

OpenAI uses Bearer authentication and Responses with `store:false`, including opaque encrypted continuation items.
Compatible providers use Bearer authentication and Chat Completions; complete assistant messages retain tool IDs,
reasoning continuation and Gemini thought signatures. Gemini's schema adapter maps unsupported JSON Schema keywords
to its supported subset; Sonora retains authoritative argument validation. Anthropic uses its Messages endpoint with
`x-api-key` and `anthropic-version: 2023-06-01`, preserves signed continuation blocks, and groups tool results.
Private reasoning is not displayed or saved as a transcript.

References: [OpenAI tools](https://developers.openai.com/api/docs/guides/function-calling),
[OpenAI reasoning](https://developers.openai.com/api/docs/guides/reasoning),
[Anthropic models](https://platform.claude.com/docs/en/models/overview),
[Anthropic tools](https://platform.claude.com/docs/en/agents-and-tools/tool-use/define-tools),
[Anthropic authentication](https://platform.claude.com/docs/en/manage-claude/authentication),
[Gemini compatibility](https://ai.google.dev/gemini-api/docs/openai),
[Gemini schema](https://ai.google.dev/api/generate-content),
[DeepSeek API](https://api-docs.deepseek.com/),
[Z.ai API](https://docs.z.ai/guides/overview/quick-start),
[OpenRouter](https://openrouter.ai/docs/quickstart).

## Supported work and recovery

Example: `Please make me a supersaw lead chord progression with Serum 2, in D# minor, with 4 bars`.
The qualified tool requires the installed/scanned Serum 2 instrument VST3 2.0.24 or 2.1.5 and 4/4. It creates a new 16-beat clip
with D#m/B/F#/C# chords and an original seven-voice supersaw patch. The model can also inspect clips, edit MIDI notes,
set tempo/track gain, duplicate clips, inspect/filter native/rack/VST3 parameters, set exact parameter batches and undo.
It can discover `sonora_devices_catalog`, insert an implemented native device or scanned VST3 on an existing track,
and remove a top-level device with captured-live undo. Native writes accept processor `value` or linear `normalized`;
VST3 writes accept normalized only. Read descriptors first. Insertion never silently replaces an existing instrument.
See [CONTROL_API.md](CONTROL_API.md) for units, IDs, automation restrictions and remaining coverage gaps.

The 33 native tools use the same request schema and service as MCP. Live-action tools (mixer, transport, launching, recording, device switch, plug-in scan, save) take no revision and are not undoable; the adapter sends them without an idempotency key. The native adapter supplies its bound instance/document
and fresh per-call idempotency keys; the model must supply the inspected revision for writes. A stale revision/document,
undo conflict or uncertain outcome stops the run. No automatic HTTP or write retries occur. The interface displays
actual receipts separately from model prose. Parameter replacement returns a new device ID; subsequent calls must use it.

Native context is bounded: project overview returns up to 32 tracks and four clips per container (nested rack contents and long lists are left out; a focused `trackId` returns them); focused `trackId`
inspection pages up to 64 clips per container using `clipOffset`. `trackOffset` pages tracks. The service's existing
512-summary-per-container ceiling still applies. Parameter reads add case-insensitive `filter`, `offset` and `limit`
(default 64, maximum 128). Note reads retain the shared paged API. Tool output is capped at 128 KiB; oversized committed
receipts retain their revision, undo token and entity IDs with `detailsOmitted`, so an applied write cannot look like a
safe retry. Large reads return an error asking for a narrower page.

Each request permits 12 model rounds, 32 tool calls, eight calls per model turn and 1 MiB of outgoing conversation JSON (4 MiB with an explicit WAV).
Model output is limited to 4096 tokens, HTTP responses to 4 MiB, parsed JSON to depth 64 and individual arguments to
64 KiB. HTTP has a 65-second deadline; a three-minute run budget is checked between requests. This is a bounded
nonstreaming integration. There is no usage/cost estimator yet; provider charges follow your account's terms.

**Stop** cancels HTTP and future calls. An app edit already executing may finish and is reported; it cannot be interrupted
inside a plugin constructor. Already applied edits remain unsaved. Switching projects cancels the run, and every tool
also checks the original document before executing. **Undo agent edit** refuses to erase intervening manual changes.
Use normal application history deliberately if that guard refuses. Closing the app cancels outstanding network work.
The native runtime cannot run arbitrary shell commands. Project creation, opening, Save As, in-place save, save a copy, audio export (new files only, destination must not exist), playback, the mixer, Session launching, view changes, media jobs and audio import (reading named files) are model tools. A native model receives audio only with an explicit Send WAV selection. A model reply is not proof of saved state or audible quality.

## Credential and data handling

Keys are generic-password entries in macOS Keychain under service `org.sonora.daw.native-agent`, scoped by provider,
protocol and normalized base URL. The secure field is never repopulated with a saved secret. Read access may trigger
the normal macOS Keychain authorization. Only provider/model/endpoint/protocol/enabled metadata is written to
`~/Library/Application Support/Sonora/Agent.json` (owner-only permissions). Keys are not in that file, project XML,
tool arguments or model conversations. HTTP provider error bodies are not displayed; matching credentials are redacted
from model/error text. The native LLM transcript is bounded and session-only. Prompts and model replies are not persisted.

Running a native prompt sends that prompt and subsequently queried project data to the configured provider, including
names, MIDI and parameter values needed by its tools. The configuration sheet discloses this before enabling it.
Explicit audio sharing is described above. No plug-in state blobs are sent. `store:false` is a request option, not a
claim about every provider's retention policies. MCP clients have their own model/data policies.

## Verification and limits

```bash
./build/tests/sonora_tests 'agent:'
node scripts/test_agent_router.mjs ./build/tools/control_probe
# Optional live tests use your CLI account quota and a disposable synthetic set
./build/tools/control_probe --agent-audio
./build/tools/control_probe --agent-audio --claude
./build/tools/control_probe --agent-turn --resume-check
./build/tools/control_probe --agent-turn --claude --resume-check
./build/tools/control_probe --keychain
./build/tools/control_probe --native-snapshot
python3 scripts/test_native_agent.py --probe ./build/tools/control_probe
SONORA_CONTROL_PROBE="$PWD/build/tools/control_probe" npm test --prefix packages/mcp-server
```

Use an outer watchdog for probes that instantiate real VST3 plugins. The Keychain probe creates and removes a unique
dummy credential, never using a provider account. The HTTP fixture binds loopback, supplies simulated model turns and
uses the actual native networking/tool loop. Responses, Chat and Anthropic all create a real Serum progression, verify
MIDI/parameters/audio, save/reload and undo/redo in disposable projects. Other cases cover cancellation, document change,
401, redirect refusal, invalid JSON and oversized responses. Protocol unit tests cover hidden continuation, tool outputs,
malformed calls, schema shaping and guarded edits. Native captures cover the default agent chooser, configured composer and settings.

These checks qualify local framing, transport and app execution. Live calls against the six provider services need a real
provider key and were not made. Account/model compatibility, streamed output, cost UI, helper process isolation, broader
VoiceOver/external-display qualification and complete DAW control remain follow-ups. This implementation does not claim
that the model can execute every possible request or recover a hung in-process third-party plugin.
