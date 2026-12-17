#include "control/ControlService.h"
#include "control/AudioPreview.h"
#include "agent/AgentRunner.h"
#include "control/LocalEndpoint.h"
#include "core/Op.h"
#include "control/SerumLead.h"
#include "control/HostedParameters.h"
#include "control/DeviceControl.h"
#include "engine/AudioEngine.h"
#include "engine/Exporter.h"
#include "io/als/AlsNewSet.h"
#include "io/als/AlsReader.h"
#include "io/als/AlsWriter.h"
#include "io/als/AlsTemplates.h"
#include "io/als/SampleDrop.h"
#include "midi/MidiManager.h"
#include "plugins/PluginDevice.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <csignal>
#include <CoreFoundation/CoreFoundation.h>
#if SONORA_PROBE_UI
#include "app/AssistantDock.h"
#endif

using namespace sonora;
namespace
{
volatile std::sig_atomic_t interrupted = 0;
void interrupt(int) { interrupted = 1; }
}
int main(int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    const juce::StringArray args(argv + 1, argc - 1);
    const auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("sonora-control-" + juce::Uuid().toString());
    folder.createDirectory();
    const auto source = folder.getChildFile("Source.als"); std::string error;
    if (const int at = args.indexOf("--write-set"); at >= 0 && at + 1 < args.size())
    {
        // A disposable fresh set for the real-app smoke run (packages/mcp-server/app-smoke.mjs); nothing else runs.
        const juce::File destination(args[at + 1]);
        const bool written = destination.getParentDirectory().isDirectory() && ! destination.exists() && io::writeAlsDom(*io::createNewSetDom(), destination, error);
        folder.deleteRecursively();
        return written ? 0 : 1;
    }
    if (! io::writeAlsDom(*io::createNewSetDom(), source, error)) return 1;
    auto loaded = io::loadAls(source); if (! loaded) return 1;
    auto song = std::move(loaded.song);
    plugins::PluginHost host; host.loadCache(); midi::MidiManager midi;
    engine::AudioEngine engine(host, midi); engine.loadSong(*song);
    model::EditHistory history;
    int handEdits = 0; // mixer moves are live values: they advance the revision like the app's fingerprint does
    auto document = juce::Uuid().toString().toStdString();
    control::Backend backend;
    backend.state = [&] { control::State s; s.song = song.get(); s.documentId = document;
        s.revision = std::to_string(history.version()) + ":" + std::to_string(handEdits);
        s.path = song->sourcePath; s.dirty = history.isDirty();
        s.history = {history.canUndo(), history.canRedo(), history.undoLabel(), history.redoLabel()};
        if (auto controls = engine.controls())
            for (size_t i = 0; i < controls->size(); ++i)
            {
                const auto& c = (*controls)[i]; control::LiveMixer m;
                m.volume = c.volume.load(); m.pan = c.pan.load(); m.active = c.active.load(); m.solo = c.solo.load(); m.armed = c.armed.load();
                m.monitoring = c.monitoring.load();
                for (size_t send = 0; send < song->returns.size() && send < c.sends.size(); ++send) m.sends.push_back(c.sends[send].load());
                s.liveMixer.push_back(std::move(m)); s.liveGains.push_back(c.volume.load());
            }
        return s; };
    backend.apply = [&](model::EditCommand command) {
        history.perform(*song, std::move(command));
        for (const auto& note : engine.loadSong(*song)) std::fprintf(stderr, "Graph: %s\n", note.c_str());
        return control::ApplyResult::success();
    };
    backend.undo = [&] { history.undo(*song); engine.loadSong(*song); return control::ApplyResult::success(); };
    // AGT-7e: the hooks a headless engine can honour. They exist so the MCP tests exercise the live-action family end to end.
    const auto syncMixer = [&] {
        auto controls = engine.controls(); if (! controls) return;
        size_t index = 0;
        const auto sync = [&](model::Track& t) {
            if (index >= controls->size()) return;
            const auto& c = (*controls)[index++];
            t.mixer.volume = c.volume.load(); t.mixer.pan = c.pan.load(); t.mixer.speakerOn = c.active.load(); t.mixer.solo = c.solo.load();
        };
        for (auto& t : song->tracks) sync(t);
        for (auto& t : song->returns) sync(t);
        sync(song->main);
    };
    backend.syncModel = syncMixer;
    backend.historyStep = [&](bool undo, std::string& label) {
        label = undo ? history.undoLabel() : history.redoLabel();
        if (undo) history.undo(*song); else history.redo(*song);
        engine.loadSong(*song); return control::ApplyResult::success();
    };
    backend.status = [&] {
        auto& transport = engine.transport();
        return control::object({{"transport", control::object({{"playing", transport.isPlaying()}, {"positionBeats", transport.positionBeats()},
            {"tempo", transport.tempo()}, {"metronome", transport.metronomeOn()},
            {"loop", control::object({{"enabled", transport.loopEnabled()}, {"startBeat", transport.loopStart()}, {"lengthBeats", transport.loopLength()}})}})},
            {"recording", control::object({{"recording", false}, {"requested", false}})},
            {"export", control::object({{"running", false}, {"progress", 0.0}})}, {"pluginScan", control::object({{"running", false}})}});
    };
    backend.live["mixer.set"] = [&](const juce::var& a, juce::var& receipt) {
        auto controls = engine.controls(); const int index = a["trackIndex"];
        if (! controls || index < 0 || static_cast<size_t>(index) >= controls->size()) return control::ApplyResult::failure("target_replaced", "No mixer for that track");
        auto& c = (*controls)[static_cast<size_t>(index)];
        const auto linear = [](double db) { return db <= -70.0 ? 0.0f : static_cast<float>(std::pow(10.0, db / 20.0)); };
        const auto db = [](float v) { return v <= 0.000316f ? -70.0 : 20.0 * std::log10(static_cast<double>(v)); };
        const auto previous = control::object({{"gainDb", db(c.volume.load())}, {"pan", static_cast<double>(c.pan.load())}, {"muted", ! c.active.load()}});
        if (a.hasProperty("gainDb")) c.volume.store(linear(a["gainDb"]));
        if (a.hasProperty("pan")) c.pan.store(static_cast<float>(static_cast<double>(a["pan"])));
        if (a.hasProperty("muted")) c.active.store(! static_cast<bool>(a["muted"]));
        if (a.hasProperty("solo")) c.solo.store(static_cast<bool>(a["solo"]));
        if (a.hasProperty("armed")) c.armed.store(static_cast<bool>(a["armed"]));
        if (const auto* sends = a["sends"].getArray())
            for (const auto& send : *sends) { const auto slot = static_cast<size_t>(static_cast<int>(send["sendIndex"])); if (slot < c.sends.size()) c.sends[slot].store(linear(send["gainDb"])); }
        ++handEdits;
        receipt = control::object({{"previous", previous}, {"undoable", false}});
        return control::ApplyResult::success();
    };
    backend.live["transport.set"] = [&](const juce::var& a, juce::var& receipt) {
        auto& transport = engine.transport();
        if (a.hasProperty("metronome")) transport.setMetronome(static_cast<bool>(a["metronome"]));
        if (a.hasProperty("positionBeats")) transport.setPosition(static_cast<double>(a["positionBeats"]));
        receipt = control::object({{"requested", a}, {"undoable", false}});
        return control::ApplyResult::success();
    };
    backend.live["project.save"] = [&](const juce::var&, juce::var& receipt) {
        syncMixer();
        const auto saved = io::saveAls(*song, source);
        if (! saved.ok) return control::ApplyResult::failure("save_failed", saved.error);
        history.markSaved(); receipt = control::object({{"saved", true}, {"path", source.getFullPathName()}});
        return control::ApplyResult::success();
    };
    backend.importAudio = [&](const std::vector<std::string>& paths, int trackId, double startBeat, int scene, juce::var& receipt) {
        juce::AudioFormatManager formats; formats.registerBasicFormats(); std::vector<io::DroppedSample> samples;
        for (const auto& path : paths)
        {
            const std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(juce::File(juce::String::fromUTF8(path.c_str()))));
            samples.push_back({path, reader ? reader->sampleRate : 0.0, reader ? static_cast<int64_t>(reader->lengthInSamples) : 0});
        }
        int trackIndex = -1;
        for (size_t i = 0; i < song->tracks.size(); ++i) if (song->tracks[i].id == trackId) trackIndex = static_cast<int>(i);
        auto plan = io::placeSamples(*song, samples, io::SampleDropTarget{trackIndex, startBeat, scene, false});
        if (! plan.command.apply) return control::ApplyResult::failure("invalid_request", plan.error);
        const int placed = plan.placed;
        history.perform(*song, std::move(plan.command)); engine.loadSong(*song);
        receipt = control::object({{"placed", placed}});
        return control::ApplyResult::success();
    };
    backend.prepareSerum = [&](model::Device& device, juce::var& report) {
        return control::prepareSerumLead(host, engine.sampleRate(), engine.blockSize(), device, report);
    };
    control::configureDeviceBackend(backend, host, engine, [&] { return song.get(); });
    control::ControlService service(std::move(backend));
    if (args.contains("--keychain"))
    {
        agent::Settings settings(folder.getChildFile("Agent-test.json")); auto config = agent::preset("custom");
        config.baseUrl = "http://127.0.0.1:18081/" + juce::Uuid().toString(); config.model = "fixture"; config.enabled = true;
        const auto dummy = "dummy-test-" + juce::Uuid().toString();
        const auto saved = settings.save(config, dummy); juce::String read;
        const bool stored = saved.ok && settings.readKey(config, read).ok && read == dummy;
        auto other = config; other.baseUrl += "/different";
        const bool isolated = ! settings.hasKey(other);
        const bool noFileKey = ! folder.getChildFile("Agent-test.json").loadFileAsString().contains(dummy);
        const bool removed = settings.removeKey(config).ok && ! settings.hasKey(config);
        std::printf("Keychain: stored/read=%d endpoint-isolated=%d no-file-key=%d removed=%d\n", stored, isolated, noFileKey, removed);
        if (! saved.ok) std::fprintf(stderr, "%s\n", saved.message.c_str());
        return stored && isolated && noFileKey && removed ? 0 : 41;
    }
    // UI-3b: locators through the shared service: add/update/delete batches, guarded undo, colour and ids saved/reloaded.
    const auto verifyLocators = [&](const model::Song& edited) -> int {
        const auto file = folder.getChildFile("Locators.als");
        if (! io::saveAls(edited, file).ok) return 60;
        auto reloaded = io::loadAls(file); if (! reloaded) return 61;
        const auto& before = edited.locators; const auto& after = reloaded.song->locators;
        if (before.size() != after.size() || before.empty()) return 62;
        for (size_t i = 0; i < before.size(); ++i)
            if (before[i].id != after[i].id || before[i].name != after[i].name || std::abs(before[i].time - after[i].time) > 1e-9
                || before[i].colorIndex != after[i].colorIndex || before[i].isSongStart != after[i].isSongStart) return 63;
        std::printf("PASS: locators saved and reloaded (%zu; ids, names, beats, colours, song start)\n%s\n", after.size(), file.getFullPathName().toRawUTF8());
        return 0;
    };
    // AGT-7d: clip.create / clip.copy and volume + native filter automation through the service, then saved and reloaded.
    const auto verifyAgentEdits = [&](const model::Song& edited) -> int {
        const auto file = folder.getChildFile("AgentEdits.als");
        if (! io::saveAls(edited, file).ok) return 70;
        auto reloaded = io::loadAls(file); if (! reloaded) return 71;
        const auto& tracks = reloaded.song->tracks;
        int fills = 0, copies = 0, volumeLanes = 0, filterLanes = 0;
        for (const auto& track : tracks)
        {
            for (const auto& clip : track.arrangementClips)
            {
                if (clip.name == "Fill" && clip.notes.size() == 2 && std::abs(clip.currentStart - 32) < 1e-9) ++fills;
                if (clip.name == "Fill" && std::abs(clip.currentStart - 64) < 1e-9) ++copies;
            }
            for (const auto& lane : track.automation)
            {
                const auto info = model::describeAutomationTarget(track, lane.targetId);
                if (info.kind == "volume" && lane.points.size() >= 3 && std::abs(lane.points.back().value) < 1e-9) ++volumeLanes;
                if (info.kind == "device" && info.parameter == "Filter_Frequency" && lane.points.size() >= 3) ++filterLanes;
            }
        }
        if (fills != 1 || copies != 1 || volumeLanes != 1 || filterLanes != 1)
        {
            std::fprintf(stderr, "fills=%d copies=%d volume=%d filter=%d\n", fills, copies, volumeLanes, filterLanes);
            return 72;
        }
        std::printf("PASS: agent clip create/copy and volume/filter automation saved and reloaded\n%s\n", file.getFullPathName().toRawUTF8());
        return 0;
    };
    if (args.contains("--agent-edits"))
    {
        const auto run = [&](const char* operation, juce::var arguments, const char* key) {
            return service.execute(control::object({{"apiVersion", "1.0"}, {"operation", operation}, {"arguments", arguments},
                {"target", control::object({{"instanceId", service.instanceId()}, {"documentId", document}})},
                {"expectedRevision", service.inspect()["revision"]}, {"idempotencyKey", key}}));
        };
        const auto edit = [&](juce::Array<juce::var> commands, const char* key) { return run("edits.apply", control::object({{"commands", commands}}), key); };
        int midiTrack = -1, other = -1, audio = -1;
        for (const auto& track : song->tracks)
        {
            if (track.kind == model::TrackKind::Midi) (midiTrack < 0 ? midiTrack : other) = track.id;
            if (track.kind == model::TrackKind::Audio && audio < 0) audio = track.id;
        }
        if (midiTrack < 0 || other < 0 || audio < 0) return 73;
        const auto note = [](int pitch, double start) { return control::object({{"pitch", pitch}, {"startBeat", start}, {"durationBeats", 1}, {"velocity", 100}}); };
        const auto created = edit({control::object({{"type", "clip.create"}, {"trackId", midiTrack}, {"startBeat", 32}, {"lengthBeats", 8}, {"name", "Fill"},
                                                    {"notes", juce::Array<juce::var>{note(60, 0), note(67, 4)}}})}, "agent-create");
        if (! static_cast<bool>(created["ok"])) { std::fprintf(stderr, "%s\n", juce::JSON::toString(created).toRawUTF8()); return 74; }
        const int uid = created["data"]["clips"][0]["clipId"];
        const auto copied = edit({control::object({{"type", "clip.copy"}, {"trackId", midiTrack}, {"clipId", uid}, {"toTrackId", other}, {"destinationBeat", 64}})}, "agent-copy");
        if (! static_cast<bool>(copied["ok"])) return 75;
        const auto inserted = run("devices.insert", control::object({{"trackId", audio}, {"catalogId", "native:AutoFilter2"}}), "agent-filter");
        if (! static_cast<bool>(inserted["ok"])) { std::fprintf(stderr, "%s\n", juce::JSON::toString(inserted).toRawUTF8()); return 76; }
        const int filter = inserted["data"]["deviceId"];
        const auto point = [](double beat, const char* key, double value) { return control::object({{"beat", beat}, {key, value}}); };
        const auto automated = edit({
            control::object({{"type", "automation.set"}, {"trackId", audio}, {"target", "volume"},
                             {"points", juce::Array<juce::var>{point(16, "gainDb", 0), point(32, "gainDb", -80)}}}),
            control::object({{"type", "automation.set"}, {"trackId", audio}, {"target", "device"}, {"deviceId", filter}, {"parameterId", "Filter_Frequency"},
                             {"rangeStartBeat", 16}, {"rangeEndBeat", 48}, {"points", juce::Array<juce::var>{point(16, "value", 20000), point(44, "value", 40)}}})}, "agent-automation");
        if (! static_cast<bool>(automated["ok"])) { std::fprintf(stderr, "%s\n", juce::JSON::toString(automated).toRawUTF8()); return 77; }
        const auto outOfRange = edit({control::object({{"type", "automation.set"}, {"trackId", audio}, {"target", "device"}, {"deviceId", filter},
                                                       {"parameterId", "Filter_Frequency"}, {"points", juce::Array<juce::var>{point(0, "value", 99999)}}})}, "agent-range");
        if (static_cast<bool>(outOfRange["ok"])) return 78;
        std::printf("PASS: clip.create/copy, device insert and volume/filter automation through the control service\n");
        return verifyAgentEdits(*song);
    }
    if (args.contains("--locators"))
    {
        const auto edit = [&](juce::Array<juce::var> commands, const char* key) {
            return service.execute(control::object({{"apiVersion", "1.0"}, {"operation", "edits.apply"},
                {"arguments", control::object({{"commands", commands}})},
                {"target", control::object({{"instanceId", service.instanceId()}, {"documentId", document}})},
                {"expectedRevision", service.inspect()["revision"]}, {"idempotencyKey", key}}));
        };
        const auto added = edit({control::object({{"type", "locator.add"}, {"beat", 16}, {"name", "Drop"}, {"color", 14}}),
                                 control::object({{"type", "locator.add"}, {"beat", 0}, {"name", "Intro"}})}, "locators-add");
        if (! static_cast<bool>(added["ok"]) || added["data"]["locatorIds"].size() != 2) { std::fprintf(stderr, "%s\n", juce::JSON::toString(added).toRawUTF8()); return 50; }
        const int drop = added["data"]["locatorIds"][0], intro = added["data"]["locatorIds"][1];
        const auto changed = edit({control::object({{"type", "locator.update"}, {"locatorId", drop}, {"beat", 32}, {"songStart", true}}),
                                   control::object({{"type", "locator.update"}, {"locatorId", intro}, {"color", 3}})}, "locators-update");
        if (! static_cast<bool>(changed["ok"])) return 51;
        const auto removed = edit({control::object({{"type", "locator.delete"}, {"locatorId", intro}})}, "locators-delete");
        if (! static_cast<bool>(removed["ok"]) || song->locators.size() != 1) return 52;
        if (! static_cast<bool>(service.submit("undo")["ok"]) || song->locators.size() != 2 || song->locators[0].colorIndex != 3) return 53;
        const auto listed = service.inspect()["data"]["locators"];
        if (listed.size() != 2 || static_cast<int>(listed[1]["locatorId"]) != drop || ! static_cast<bool>(listed[1]["songStart"])) return 54;
        std::printf("PASS: locator add/update/delete batches and guarded undo through the control service\n");
        return verifyLocators(*song);
    }
    if (args.contains("--serve"))
    {
        control::LocalEndpoint endpoint;
        const auto started = endpoint.enable(service.instanceId(), document, [&](const auto& request, control::AudioWork& work) { return service.execute(request, &work); });
        if (! started.ok) { std::fprintf(stderr, "%s\n", started.message.c_str()); return 1; }
        std::printf("%s\n", endpoint.registryFile().getFullPathName().toRawUTF8()); std::fflush(stdout);
        std::signal(SIGTERM, interrupt); std::signal(SIGINT, interrupt);
        // A headless process has no NSApplication to run; pump the main CF loop for JUCE callbacks.
        while (! interrupted) CFRunLoopRunInMode(kCFRunLoopDefaultMode, .1, true);
        if (args.contains("--verify-devices-on-exit"))
        {
            auto& track = song->tracks[0]; if (track.devices.size() != 2) return 44;
            auto* graph = engine.latestGraph();
            for (size_t d = 0; d < track.devices.size(); ++d) devices::captureDeviceState(track.devices[d], graph->nodes[0].processorForModelDevice[d]);
            const auto file = folder.getChildFile("McpDevices.als"); if (! io::saveAls(*song, file).ok) return 45;
            auto reloaded = io::loadAls(file); if (! reloaded || reloaded.song->tracks[0].devices.size() != 2) return 46;
            engine.loadSong(*reloaded.song); graph = engine.latestGraph();
            auto* plugin = graph->nodes[0].processorForModelDevice[0]; auto* utility = graph->nodes[0].processorForModelDevice[1];
            if (! plugin || ! utility || std::abs(utility->getParameter(0) - .3f) > 1e-5f) return 47;
            const int volume = plugin->findParameterByHostId(0, "Main Vol");
            if (volume < 0 || std::abs(plugin->getParameter(volume) - .27f) > 1e-5f) return 48;
            std::printf("PASS: MCP native and generic VST3 insertion/removal/edit/undo saved and reloaded\n");
        }
        if (args.contains("--verify-agent-edits-on-exit"))
            if (const int failed = verifyAgentEdits(*song)) return failed;
        if (args.contains("--verify-locators-on-exit"))
        {
            if (song->locators.size() != 2 || song->locators[1].name != "Chorus" || song->locators[1].colorIndex != 22) return 64;
            if (const int failed = verifyLocators(*song)) return failed;
        }
        if (args.contains("--verify-edits-on-exit"))
        {
            if (song->tracks.size() != 5) return 20;
            auto& track = song->tracks.back();
            if (track.arrangementClips[0].notes.size() != 12 || track.arrangementClips[0].notes[0].velocity != 62.5f) return 21;
            auto* processor = engine.latestGraph()->nodes[4].processorForModelDevice[0];
            const int volume = processor->findParameterByHostId(0, "Main Vol");
            if (std::abs(processor->getParameter(volume) - .27f) > 1e-4f) return 22;
            if (! dynamic_cast<plugins::PluginDevice*>(processor)->captureState(track.devices[0])) return 23;
            const auto editedFile = folder.getChildFile("McpEdited.als");
            if (! io::saveAls(*song, editedFile).ok) return 24;
            auto reloaded = io::loadAls(editedFile); if (! reloaded) return 25;
            const auto& notes = reloaded.song->tracks.back().arrangementClips[0].notes;
            if (notes.size() != 12 || notes[0].velocity != 62.5f
                || std::none_of(notes.begin(), notes.end(), [](const auto& n) { return n.pitch == 75 && std::abs(n.start - .5) < 1e-9; })) return 26;
            engine.loadSong(*reloaded.song);
            processor = engine.latestGraph()->nodes[4].processorForModelDevice[0];
            if (std::abs(processor->getParameter(processor->findParameterByHostId(0, "Main Vol")) - .27f) > 1e-4f) return 27;
            std::printf("PASS: MCP MIDI and VST3 edits save/reload verified\n");
        }
        return 0;
    }
#if SONORA_PROBE_UI
    const int approvalMode = args.contains("--auto-all") ? 2 : args.contains("--auto-edits") ? 1 : 0;
    if (args.contains("--agent-audio"))
    {
        // Tones are generated here. The opt-in live probe never reads a user's set or media.
        const auto wav = folder.getChildFile("Reference.wav");
        {
            juce::AudioBuffer<float> tones(1, 3 * 44100);
            for (int i = 0; i < tones.getNumSamples(); ++i)
            {
                const int hz = i < 44100 ? 880 : i < 88200 ? 440 : 220;
                tones.setSample(0, i, static_cast<float>(.5 * std::sin(juce::MathConstants<double>::twoPi * hz * i / 44100)));
            }
            std::unique_ptr<juce::OutputStream> stream = wav.createOutputStream();
            auto writer = juce::WavAudioFormat().createWriterFor(stream, juce::AudioFormatWriterOptions{}
                .withSampleRate(44100).withNumChannels(1).withBitsPerSample(16));
            if (! writer || ! writer->writeFromAudioSampleBuffer(tones, 0, tones.getNumSamples())) return 1;
        }
        auto& track = song->tracks.back();
        model::Clip clip;
        clip.kind = model::Clip::Kind::Audio; clip.uid = 4242; clip.name = "Cut"; clip.warped = false;
        clip.loop = {0, 3, 1, false}; clip.currentStart = 8; clip.currentEnd = 8 + song->tempo / 60.;
        clip.gain = .5; clip.sample.absolutePath = wav.getFullPathName().toStdString();
        track.arrangementClips.push_back(clip);
        const auto address = control::object({{"trackId", track.id}, {"clipId", clip.uid}});
        juce::DocumentWindow window("Sonora audio test", juce::Colours::darkgrey, juce::DocumentWindow::allButtons);
        auto* dock = new app::AssistantDock(false);
        dock->setControlService(service);
        window.setContentOwned(dock, false); window.centreWithSize(420, 780); window.setVisible(true);
        dock->setApprovalMode(approvalMode);
        dock->probeAgent(args.contains("--claude"), "Compare the attached file via sonora_attachment_listen with the project audio via sonora_clip_listen mode clip " +
            juce::JSON::toString(address, true) + ". Use both tools. What are the tone frequencies in order for each? Report measured Hz and peak levels briefly. No edits.", wav);
        bool approved = false, additional = false, passed = false;
        std::function<void()> poll;
        poll = [&] {
            const auto state = dock->probeState();
            const auto pending = state["pending"];
            if (pending.isObject())
            {
                if (pending["name"].toString() == "sonora_attachment_listen")
                {
                    const bool allow = ! additional && std::abs(static_cast<double>(pending["args"]["offsetSeconds"]) - 2.) < .001;
                    additional = true;
                    dock->approve(allow);
                }
                else
                {
                    approved = ! approved && pending["name"].toString() == "sonora_clip_listen"
                        && static_cast<int>(pending["args"]["trackId"]) == track.id
                        && static_cast<int>(pending["args"]["clipId"]) == clip.uid;
                    dock->writeSnapshot(folder.getChildFile("audio-approval.png"));
                    dock->approve(approved);
                }
            }
            if (static_cast<bool>(state["busy"])) { juce::Timer::callAfterDelay(100, poll); return; }
            const auto log = state["log"].toString();
            const auto messages = state["messages"];
            const auto reply = messages[messages.size() - 1].toString();
            const auto measured = [&](double hz) {
                for (const auto& word : juce::StringArray::fromTokens(reply, " \t\n,|/~(*", ""))
                    if (std::abs(word.getDoubleValue() - hz) < 1.) return true;
                return false;
            };
            const bool expected = approvalMode == 2 ? ! approved && ! additional && log.contains("Auto-approved  /  clips.listen")
                && log.contains("Auto-approved  /  attachment.listen") : approved;
            passed = expected && ! log.contains("Failed:") && log.contains("Audio preview")
                && measured(440) && measured(880) && measured(220);
            dock->writeSnapshot(folder.getChildFile("audio-result.png"));
            std::fprintf(stderr, "%s\nAudio test %s\n%s\n", log.toRawUTF8(), passed ? "PASS" : "FAIL", folder.getFullPathName().toRawUTF8());
            juce::MessageManager::getInstance()->stopDispatchLoop();
        };
        juce::Timer::callAfterDelay(100, poll);
        juce::MessageManager::getInstance()->runDispatchLoop();
        return passed ? 0 : 1;
    }
    if (args.contains("--agent-turn") || args.contains("--models-only"))
    {
        // Opt-in only. Use the actual dock, approving just one synthetic tempo change.
        const bool claude = args.contains("--claude");
        juce::DocumentWindow window("Sonora agent test", juce::Colours::darkgrey, juce::DocumentWindow::allButtons);
        auto* dock = new app::AssistantDock(false);
        dock->setControlService(service);
        window.setContentOwned(dock, false); window.centreWithSize(420, 780); window.setVisible(true);
        dock->setApprovalMode(approvalMode);
        bool selectingModel = args.contains("--picker") || args.contains("--models-only");
        const auto startTurn = [&] {
            dock->probeAgent(claude, "Use sonora_project_inspect then sonora_edits_apply to set tempo to 137 BPM. One tempo.set only. Confirm briefly.");
        };
        if (selectingModel) dock->probeModels(claude);
        else startTurn();
        juce::String session;
        bool approved = false, passed = false;
        const bool decline = args.contains("--decline"), cancel = args.contains("--stop"), change = args.contains("--switch");
        const bool prevent = decline || cancel || change;
        const auto initial = song->tempo;
        std::function<void()> poll;
        poll = [&] {
            if (selectingModel)
            {
                const int count = dock->probeModelSelection();
                if (count < 0) { juce::Timer::callAfterDelay(50, poll); return; }
                dock->writeSnapshot(folder.getChildFile("model-picker.png"));
                std::fprintf(stderr, "%d models in %s\n", count, folder.getFullPathName().toRawUTF8());
                if (count == 0 || args.contains("--models-only"))
                {
                    passed = count > 0;
                    juce::MessageManager::getInstance()->stopDispatchLoop();
                    return;
                }
                selectingModel = false;
                startTurn();
            }
            const auto state = dock->probeState();
            const auto pending = state["pending"];
            if (pending.isObject())
            {
                const auto edits = pending["args"]["commands"];
                const bool allow = ! approved && std::abs(song->tempo - initial) < .001
                    && pending["name"].toString() == "sonora_edits_apply" && edits.size() == 1
                    && edits[0]["type"].toString() == "tempo.set" && std::abs(static_cast<double>(edits[0]["bpm"]) - 137) < .001;
                dock->writeSnapshot(folder.getChildFile("approval.png"));
                if (change) document = juce::Uuid().toString().toStdString();
                if (cancel) dock->stop();
                else if (args.contains("--change-mode") && allow) dock->setApprovalMode(1);
                else dock->approve(allow && ! decline);
                approved = allow;
            }
            if (static_cast<bool>(state["busy"]))
            {
                juce::Timer::callAfterDelay(100, poll);
                return;
            }
            const auto log = state["log"].toString();
            const auto messages = state["messages"];
            const auto id = state["session"].toString();
            const bool expected = approvalMode == 0 ? approved : ! approved && log.contains("Auto-approved  /  edits.apply");
            passed = expected && (! args.contains("--change-mode") || log.contains("Auto-approved")) && id.isNotEmpty() && log.contains("project.inspect") && ! log.contains("Failed:")
                && messages.size() >= 2 && ! messages[messages.size() - 1].toString().startsWith("You\n")
                && std::abs(song->tempo - 137) < .001;
            if (prevent)
            {
                passed = approved && std::abs(song->tempo - initial) < .001 && ! history.canUndo();
                std::fprintf(stderr, "Pending change blocked %s\n", passed ? "PASS" : "FAIL");
                juce::MessageManager::getInstance()->stopDispatchLoop();
                return;
            }
            if (passed && args.contains("--resume-check") && session.isEmpty())
            {
                session = id;
                dock->probeAgent(claude, "What tempo did you just set? Verify by calling sonora_project_inspect again. Reply with the number only.");
                juce::Timer::callAfterDelay(100, poll);
                return;
            }
            if (session.isNotEmpty()) passed = passed && session == id && messages[messages.size() - 1].toString().contains("137");
            dock->writeSnapshot(folder.getChildFile("chat.png"));
            if (passed) dock->undo();
            if (approvalMode != 0)
            {
                document = juce::Uuid().toString().toStdString();
                dock->setControlService(service);
                passed = passed && static_cast<int>(dock->probeState()["mode"]) == 0;
            }
            passed = passed && std::abs(song->tempo - initial) < .001;
            std::fprintf(stderr, "%s\nAgent approval + edit + undo %s\n%s\n", log.toRawUTF8(), passed ? "PASS" : "FAIL",
                folder.getFullPathName().toRawUTF8());
            juce::MessageManager::getInstance()->stopDispatchLoop();
        };
        juce::Timer::callAfterDelay(100, poll);
        juce::MessageManager::getInstance()->runDispatchLoop();
        return passed ? 0 : 1;
    }
    if (args.contains("--native-snapshot"))
    {
        juce::DocumentWindow window("Sonora Assistant verification", juce::Colours::darkgrey, juce::DocumentWindow::allButtons);
        auto* dock = new app::AssistantDock(false); dock->setControlService(service);
        window.setUsingNativeTitleBar(true); window.setContentOwned(dock, false); window.centreWithSize(420, 780); window.setVisible(true);
        const auto image = folder.getChildFile("assistant-native.png");
        bool captured = false;
        juce::Timer::callAfterDelay(500, [&] {
            const bool input = dock->verifyNativeInput() && dock->verifyPanelModes();
            captured = dock->writeSnapshot(image) && input;
            window.centreWithSize(420, 560);
            captured = dock->writeSnapshot(folder.getChildFile("assistant-small.png")) && captured;
            window.centreWithSize(420, 780);
            dock->previewNativeConfiguration(true);
            captured = dock->writeSnapshot(folder.getChildFile("agent-control-native-llm.png")) && captured;
            dock->previewNativeConfiguration(false);
            std::printf("Native marked-text / Unicode / Return / Shift+Return: %s\n", input ? "PASS" : "FAIL");
            dock->configure();
            juce::Timer::callAfterDelay(400, [&] {
                captured = dock->writeConfigurationSnapshot(folder.getChildFile("agent-control-settings.png")) && captured;
                dock->closeConfiguration();
                juce::MessageManager::getInstance()->stopDispatchLoop();
            });
        });
        juce::MessageManager::getInstance()->runDispatchLoop();
        std::printf("%s\n", image.getFullPathName().toRawUTF8()); return captured ? 0 : 1;
    }
#endif
    if (args.contains("--vital"))
    {
        // A second vendor proves the general path has no Serum-specific parameter IDs or state assumptions.
        const auto types = host.knownPlugins().getTypes();
        const auto found = std::find_if(types.begin(), types.end(), [](const auto& d) { return d.name == "Vital" && d.pluginFormatName == "VST3"; });
        if (found == types.end()) return 30;
        juce::String pluginError;
        auto instance = host.formats().createPluginInstance(*found, engine.sampleRate(), engine.blockSize(), pluginError);
        if (! instance) return 31;
        plugins::PluginDevice initial(std::move(instance)); initial.prepare(engine.sampleRate(), engine.blockSize());
        juce::String parameterId, parameterName; float oldValue = 0;
        for (auto* p : initial.instance().getParameters())
            if (auto* hosted = dynamic_cast<juce::HostedAudioProcessorParameter*>(p);
                hosted && p->getName(256).containsIgnoreCase("volume") && p->isAutomatable() && ! p->isDiscrete()
                    && (static_cast<int>(p->getCategory()) >> 16) != 2)
            { parameterId = hosted->getParameterID(); parameterName = p->getName(256); oldValue = p->getValue(); break; }
        if (parameterId.isEmpty()) return 32;
        model::Device device; device.kind = model::DeviceKind::PluginVst3; device.type = "PluginDevice";
        device.displayName = found->name.toStdString(); device.plugin.emplace();
        device.plugin->name = found->name.toStdString(); device.plugin->vendor = found->manufacturerName.toStdString(); device.plugin->isInstrument = true;
        if (! initial.captureState(device)) return 33;
        model::Song staged = *song; int endId = staged.nextPointeeId;
        auto track = io::createMidiTrack(staged, "Generic Vital verification", 16, endId); staged.nextPointeeId = endId;
        model::allocateDeviceIds(staged, device); device.sourceXml = std::make_shared<const std::string>(io::deviceTemplate(device));
        track.devices.push_back(device); const int trackId = track.id, deviceId = device.id;
        history.perform(*song, model::insertTracks({track}, staged.nextPointeeId, "Verification fixture"));
        song->nextDeviceId = staged.nextDeviceId; engine.loadSong(*song);
        const float requested = oldValue > .5f ? .25f : .75f;
        const auto receipt = service.execute(control::object({{"apiVersion", "1.0"}, {"operation", "devices.parameters.set"},
            {"target", control::object({{"instanceId", service.instanceId()}, {"documentId", document}})},
            {"expectedRevision", service.inspect()["revision"]}, {"idempotencyKey", "vital-parameters"},
            {"arguments", control::object({{"trackId", trackId}, {"deviceId", deviceId}, {"parameters", juce::Array<juce::var>{
                control::object({{"parameterId", parameterId}, {"name", parameterName}, {"normalized", requested}})}}})}}));
        if (! static_cast<bool>(receipt["ok"])) { std::fprintf(stderr, "%s\n", juce::JSON::toString(receipt).toRawUTF8()); return 34; }
        const auto saved = folder.getChildFile("VitalEdited.als"); if (! io::saveAls(*song, saved).ok) return 35;
        auto reload = io::loadAls(saved); if (! reload) return 36; engine.loadSong(*reload.song);
        const auto readback = [&]() {
            const auto values = control::describeHostedParameters(engine.latestGraph()->nodes[4].processorForModelDevice[0]);
            for (const auto& value : *values.getArray()) if (value["parameterId"].toString() == parameterId) return static_cast<float>(value["normalized"]);
            return -1.0f;
        };
        if (std::abs(readback() - requested) > 1e-4f) return 37;
        if (! static_cast<bool>(service.submit("undo")["ok"]) || std::abs(readback() - oldValue) > 1e-4f) return 38;
        if (! io::saveAls(*song, folder.getChildFile("VitalUndone.als")).ok) return 39;
        history.redo(*song); engine.loadSong(*song); if (std::abs(readback() - requested) > 1e-4f) return 40;
        std::printf("PASS: generic %s %s VST3 parameter '%s' [%s], %.6f -> %.6f, save/reload and undo/redo.\n",
            found->name.toRawUTF8(), found->version.toRawUTF8(), parameterName.toRawUTF8(), parameterId.toRawUTF8(),
            static_cast<double>(oldValue), static_cast<double>(requested)); return 0;
    }
    juce::var nativeReceipt;
    if (args.contains("--agent-runner"))
    {
        auto config = agent::preset("openai"); config.enabled = true;
        if (args.contains("--chat")) config = agent::preset("gemini");
        if (args.contains("--anthropic")) config = agent::preset("anthropic");
        config.enabled = true;
        const int httpIndex = args.indexOf("--agent-http");
        if (httpIndex >= 0 && httpIndex + 1 < args.size()) { config.baseUrl = args[httpIndex + 1]; config.provider = "custom"; config.model = "fixture"; }
        int round = 0, toolEvents = 0; bool finished = false; juce::String revision, completion;
        agent::Transport transport = [&](const auto&, const auto&, const juce::var& payload, const auto&) -> agent::HttpResult {
            if (round > 0)
            {
                const auto items = config.protocol == agent::Protocol::Responses ? payload["input"] : payload["messages"];
                const auto last = items[items.size() - 1];
                const auto encoded = config.protocol == agent::Protocol::Responses ? last["output"].toString()
                    : config.protocol == agent::Protocol::Anthropic ? last["content"][0]["content"].toString() : last["content"].toString();
                revision = juce::JSON::parse(encoded)["revision"].toString();
            }
            juce::String name; juce::var arguments = control::object({});
            if (round == 0) name = "sonora_project_inspect";
            if (round == 1) name = "sonora_capabilities_get";
            if (round == 2)
            {
                name = "sonora_serum_supersaw";
                arguments = control::object({{"root", "D#"}, {"mode", "minor"}, {"bars", 4}, {"startBeat", 0}, {"expectedRevision", revision}});
            }
            const auto id = "fixture-" + juce::String(round++);
            if (config.protocol == agent::Protocol::Responses)
            {
                const auto item = name.isEmpty()
                    ? control::object({{"type", "message"}, {"role", "assistant"}, {"content", juce::Array<juce::var>{control::object({{"type", "output_text"}, {"text", "Created and verified the requested progression."}})}}})
                    : control::object({{"type", "function_call"}, {"call_id", id}, {"name", name}, {"arguments", juce::JSON::toString(arguments, true)}});
                return {control::object({{"status", "completed"}, {"output", juce::Array<juce::var>{item}}}), {}};
            }
            if (config.protocol == agent::Protocol::Anthropic)
            {
                const auto item = name.isEmpty() ? control::object({{"type", "text"}, {"text", "Created the progression."}})
                    : control::object({{"type", "tool_use"}, {"id", id}, {"name", name}, {"input", arguments}});
                return {control::object({{"stop_reason", name.isEmpty() ? "end_turn" : "tool_use"}, {"content", juce::Array<juce::var>{item}}}), {}};
            }
            auto message = control::object({{"role", "assistant"}, {"content", "Created the progression."}});
            if (name.isNotEmpty()) message.getDynamicObject()->setProperty("tool_calls", juce::Array<juce::var>{control::object({
                {"id", id}, {"type", "function"}, {"function", control::object({{"name", name}, {"arguments", juce::JSON::toString(arguments, true)}})}})});
            return {control::object({{"choices", juce::Array<juce::var>{control::object({{"finish_reason", name.isEmpty() ? "stop" : "tool_calls"}, {"message", message}})}}}), {}};
        };
        if (httpIndex >= 0) transport = agent::post;
        agent::Runner runner(std::move(transport));
        agent::Runner::Events events;
        events.tool = [&](const juce::String& operation, const juce::var& result) {
            ++toolEvents; if (operation == "workflow.serum_supersaw") nativeReceipt = result.clone();
        };
        events.finished = [&](const juce::String& outcome) { completion = outcome; std::printf("Native runner: %s\n", outcome.toRawUTF8()); finished = true; };
        juce::var audio;
        if (args.contains("--audio-payload"))
        {
            const auto file = folder.getChildFile("Tone.wav");
            juce::AudioBuffer<float> tone(1, 12 * 48000);
            for (int i = 0; i < tone.getNumSamples(); ++i)
                tone.setSample(0, i, static_cast<float>(.25 * std::sin(juce::MathConstants<double>::twoPi * 330 * i / 48000)));
            std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
            auto writer = juce::WavAudioFormat().createWriterFor(stream, juce::AudioFormatWriterOptions{}
                .withSampleRate(48000).withNumChannels(1).withBitsPerSample(16));
            if (! writer || ! writer->writeFromAudioSampleBuffer(tone, 0, tone.getNumSamples())) return 1;
            writer.reset();
            const auto preview = control::audioPreview(file, 0, 12, control::object({{"ok", true}}))();
            if (! static_cast<bool>(preview["ok"])) return 1;
            audio = preview["data"];
        }
        const auto started = runner.start(service, config, "dummy-fixture-key", "Please make me a supersaw lead chord progression with Serum 2, in D# minor, with 4 bars", std::move(events), audio);
        auto timerActive = std::make_shared<std::atomic<bool>>(true);
        if (args.contains("--agent-cancel")) juce::Timer::callAfterDelay(100, [timerActive, &runner] { if (*timerActive) runner.cancel(); });
        if (args.contains("--agent-document-change")) juce::Timer::callAfterDelay(100, [timerActive, &document] { if (*timerActive) document = juce::Uuid().toString().toStdString(); });
        const auto deadline = juce::Time::getMillisecondCounterHiRes() + 80000;
        while (started.ok && ! finished && juce::Time::getMillisecondCounterHiRes() < deadline) CFRunLoopRunInMode(kCFRunLoopDefaultMode, .01, true);
        *timerActive = false;
        if (args.contains("--agent-cancel") || args.contains("--agent-document-change") || args.contains("--agent-error"))
        {
            const bool stopped = started.ok && finished && song->tracks.size() == 4 && ! history.canUndo() && completion.startsWith("Stopped");
            std::printf("Native stopped-request guard: %s\n", stopped ? "PASS" : "FAIL"); return stopped ? 0 : 43;
        }
        if (! started.ok || ! finished || toolEvents != 3 || ! static_cast<bool>(nativeReceipt["ok"]))
        { runner.cancel(); std::fprintf(stderr, "Native runner acceptance failed\n"); return 42; }
        std::printf("PASS: native %s tool loop reached real Serum through the shared API.\n", agent::protocolName(config.protocol).toRawUTF8());
    }
    const auto receipt = nativeReceipt.isVoid() ? service.submit("Please make me a supersaw lead chord progression with Serum 2, in D# minor, with 4 bars") : nativeReceipt;
    std::printf("%s\n", juce::JSON::toString(receipt, false).toRawUTF8());
    if (! static_cast<bool>(receipt["ok"])) return 1;
    if (song->tracks.size() != 5 || song->tracks.back().arrangementClips[0].notes.size() != 12) return 2;
    auto* graph = engine.latestGraph();
    if (! graph || ! dynamic_cast<plugins::PluginDevice*>(graph->nodes[4].processorForModelDevice[0])) return 3;
    juce::AudioBuffer<float> flush(2, engine.blockSize());
    for (int block = 0; block < 4; ++block) engine.renderBlock(flush.getArrayOfWritePointers(), 2, engine.blockSize());
    const auto* instrument = graph->nodes[4].processorForModelDevice[0];
    const int unison = instrument->findParameterByHostId(1000024, "A Unison");
    if (unison < 0 || std::abs(instrument->getParameter(unison) - .4f) > 1e-4f)
    { std::fprintf(stderr, "Restored unison readback: index=%d value=%.6f\n", unison, static_cast<double>(instrument->getParameter(unison))); return 3; }
    const auto preset = song->tracks.back().devices[0].plugin->state;
    const auto saved = folder.getChildFile("Supersaw.als");
    const auto save = io::saveAls(*song, saved);
    if (! save.ok) { std::fprintf(stderr, "save: %s\n", save.error.c_str()); return 4; }
    auto reload = io::loadAls(saved);
    if (! reload || reload.song->tracks.size() != 5 || reload.song->tracks.back().devices[0].plugin->state != preset
        || reload.song->tracks.back().arrangementClips[0].notes.size() != 12) return 5;
    engine.loadSong(*reload.song);
    const auto* restored = engine.latestGraph()->nodes[4].processorForModelDevice[0];
    for (const auto& parameter : *receipt["data"]["parameters"].getArray())
    {
        const int index = restored->findParameterByHostId(parameter["parameterId"].toString().getIntValue(), parameter["name"].toString().toStdString());
        if (index < 0 || std::abs(restored->getParameter(index) - static_cast<float>(parameter["normalized"])) > 1e-4f) return 5;
    }
    engine::ExportOptions options; options.startBeat = 0; options.endBeat = 16; options.tailSeconds = .5;
    options.destination = folder.getChildFile("Supersaw.wav"); options.bitDepth = 32; options.dither = false;
    if (! engine.beginOffline()) return 6;
    engine::Exporter exporter(engine, *reload.song);
    std::atomic<float> progress{0}; std::atomic<bool> cancel{false};
    const auto render = exporter.run(options, progress, cancel); engine.endOffline();
    if (! render.ok || ! std::isfinite(render.samplePeakDb) || render.samplePeakDb < -60 || render.samplePeakDb > 0) return 7;
    juce::AudioFormatManager formats; formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> audio(formats.createReaderFor(options.destination));
    if (! audio || audio->numChannels != 2 || std::abs(static_cast<double>(audio->lengthInSamples) - render.seconds * audio->sampleRate) > 1) return 7;
    double barEnergy[4]{};
    juce::AudioBuffer<float> samples(2, 4096);
    for (int64_t position = 0; position < audio->lengthInSamples; position += 4096)
    {
        const int count = static_cast<int>(std::min<int64_t>(4096, audio->lengthInSamples - position));
        if (! audio->read(&samples, 0, count, position, true, true)) return 7;
        for (int i = 0; i < count; ++i)
            for (int ch = 0; ch < 2; ++ch)
            {
                const double sample = samples.getSample(ch, i);
                if (! std::isfinite(sample)) return 7;
                const int bar = static_cast<int>((static_cast<double>(position + i) / audio->sampleRate) / (240 / song->tempo));
                if (bar < 4) barEnergy[bar] += sample * sample;
            }
    }
    for (const double energy : barEnergy) if (energy < .01) return 7;
    // No model or live-control changes intervened, so guarded undo must remove only the newly authored track.
    if (! static_cast<bool>(service.submit("undo")["ok"]) || song->tracks.size() != 4) return 8;
    history.redo(*song);
    if (song->tracks.size() != 5 || song->tracks.back().devices[0].plugin->state != preset) return 9;
    const auto undoSaved = folder.getChildFile("AfterUndoRedo.als");
    if (! io::saveAls(*song, undoSaved).ok) return 10;
    engine.loadSong(*song);
    const auto request = [&](const char* operation, juce::var arguments, const char* key) {
        return control::object({{"apiVersion", "1.0"}, {"operation", operation}, {"arguments", arguments},
            {"target", control::object({{"instanceId", service.instanceId()}, {"documentId", document}})},
            {"expectedRevision", service.inspect()["revision"]}, {"idempotencyKey", key}});
    };
    const int trackId = song->tracks.back().id, clipId = song->tracks.back().arrangementClips[0].uid;
    auto noteArgs = control::object({{"commands", juce::Array<juce::var>{
        control::object({{"type", "notes.update"}, {"trackId", trackId}, {"clipId", clipId},
            {"updates", juce::Array<juce::var>{control::object({{"noteIndex", 0}, {"velocity", 62.5}, {"durationBeats", 2.5}, {"probability", .75}})}}}),
        control::object({{"type", "notes.add"}, {"trackId", trackId}, {"clipId", clipId},
            {"notes", juce::Array<juce::var>{control::object({{"pitch", 75}, {"startBeat", .5}, {"durationBeats", 1.25}, {"velocity", 77}})}}}),
        control::object({{"type", "notes.delete"}, {"trackId", trackId}, {"clipId", clipId}, {"noteIndices", juce::Array<juce::var>{1}}})}}});
    auto edited = service.execute(request("edits.apply", noteArgs, "probe-notes"));
    if (! static_cast<bool>(edited["ok"]) || song->tracks.back().arrangementClips[0].notes.size() != 12) return 11;
    if (! static_cast<bool>(service.submit("undo")["ok"]) || std::abs(song->tracks.back().arrangementClips[0].notes[0].velocity - 88.0f) > 1e-5f) return 12;
    history.redo(*song); engine.loadSong(*song);
    auto* live = dynamic_cast<plugins::PluginDevice*>(engine.latestGraph()->nodes[4].processorForModelDevice[0]);
    // Prove undo captures actual editor state rather than the older model state (.35).
    live->setParameter(live->findParameterByHostId(0, "Main Vol"), .31f);
    for (int block = 0; block < 4; ++block) engine.renderBlock(flush.getArrayOfWritePointers(), 2, engine.blockSize());
    auto& deviceModel = song->tracks.back().devices[0];
    model::PluginParam storedVolume; storedVolume.parameterId = 0; storedVolume.name = "Main Vol";
    storedVolume.value = .35; storedVolume.automationTargetId = song->nextPointeeId++;
    deviceModel.pluginParams.push_back(storedVolume);
    auto xml = juce::parseXML(juce::String(*deviceModel.sourceXml));
    auto* list = xml->getChildByName("ParameterList"); if (! list) list = xml->createNewChildElement("ParameterList");
    auto* pp = list->createNewChildElement("PluginFloatParameter"); pp->setAttribute("Id", 0);
    pp->createNewChildElement("ParameterId")->setAttribute("Value", 0);
    pp->createNewChildElement("ParameterName")->setAttribute("Value", "Main Vol");
    auto* pv = pp->createNewChildElement("ParameterValue"); pv->createNewChildElement("Manual")->setAttribute("Value", .35);
    pv->createNewChildElement("AutomationTarget")->setAttribute("Id", storedVolume.automationTargetId);
    deviceModel.sourceXml = std::make_shared<const std::string>(xml->toString().toStdString());
    const int deviceId = song->tracks.back().devices[0].id;
    auto parameterArgs = control::object({{"trackId", trackId}, {"deviceId", deviceId}, {"parameters", juce::Array<juce::var>{
        control::object({{"parameterId", "0"}, {"name", "Main Vol"}, {"normalized", .27}}),
        control::object({{"parameterId", "1000024"}, {"name", "A Unison"}, {"normalized", .2}})}}});
    auto parameterRequest = request("devices.parameters.set", parameterArgs, "probe-parameters");
    const auto parameterReceipt = service.execute(parameterRequest);
    if (! static_cast<bool>(parameterReceipt["ok"]))
    { std::fprintf(stderr, "Parameter edit: %s\n", juce::JSON::toString(parameterReceipt).toRawUTF8()); return 13; }
    if (! static_cast<bool>(service.execute(parameterRequest)["ok"])) return 14;
    // Save can refresh source XML identities; the older command must still undo correctly afterward.
    const auto committedFile = folder.getChildFile("ParametersCommitted.als");
    if (! io::saveAls(*song, committedFile).ok) return 14;
    const auto committedReload = io::loadAls(committedFile);
    if (! committedReload || committedReload.song->tracks.back().devices[0].pluginParams.empty()
        || std::abs(committedReload.song->tracks.back().devices[0].pluginParams[0].value - .27) > 1e-4) return 14;
    if (! static_cast<bool>(service.submit("undo")["ok"])) return 15;
    auto* undone = engine.latestGraph()->nodes[4].processorForModelDevice[0];
    if (std::abs(undone->getParameter(undone->findParameterByHostId(0, "Main Vol")) - .31f) > 1e-4f) return 16;
    const auto undoneFile = folder.getChildFile("ParametersUndone.als");
    if (! io::saveAls(*song, undoneFile).ok) return 16;
    auto undoneReload = io::loadAls(undoneFile); if (! undoneReload) return 16;
    if (undoneReload.song->tracks.back().devices[0].pluginParams.empty()
        || std::abs(undoneReload.song->tracks.back().devices[0].pluginParams[0].value - .31) > 1e-4) return 16;
    engine.loadSong(*undoneReload.song); undone = engine.latestGraph()->nodes[4].processorForModelDevice[0];
    if (std::abs(undone->getParameter(undone->findParameterByHostId(0, "Main Vol")) - .31f) > 1e-4f) return 16;
    history.redo(*song); engine.loadSong(*song);
    const auto editedFile = folder.getChildFile("Edited.als");
    if (! io::saveAls(*song, editedFile).ok) return 17;
    auto editedReload = io::loadAls(editedFile); if (! editedReload) return 18;
    if (editedReload.song->tracks.back().devices[0].pluginParams.empty()
        || std::abs(editedReload.song->tracks.back().devices[0].pluginParams[0].value - .27) > 1e-4) return 18;
    const auto& editedNotes = editedReload.song->tracks.back().arrangementClips[0].notes;
    if (editedNotes.size() != 12 || editedNotes[0].velocity != 62.5f || editedNotes[0].duration != 2.5
        || editedNotes[0].probability != .75f || editedNotes[2].pitch != 75) return 18;
    engine.loadSong(*editedReload.song); const auto* finalPlugin = engine.latestGraph()->nodes[4].processorForModelDevice[0];
    if (std::abs(finalPlugin->getParameter(finalPlugin->findParameterByHostId(0, "Main Vol")) - .27f) > 1e-4f
        || std::abs(finalPlugin->getParameter(finalPlugin->findParameterByHostId(1000024, "A Unison")) - .2f) > 1e-4f) return 19;
    std::printf("PASS: general MIDI and arbitrary VST3 API edits, captured-live undo, redo and edited/undone save/reload.\n%s\n", editedFile.getFullPathName().toRawUTF8());
    std::printf("PASS: real Serum VST3, 12 notes, 16 beats, state save/reload, finite non-silent render %.2f dBFS / %.2f s, undo/redo.\n%s\n%s\n",
        static_cast<double>(render.samplePeakDb), render.seconds, saved.getFullPathName().toRawUTF8(), options.destination.getFullPathName().toRawUTF8());
    return 0;
}
