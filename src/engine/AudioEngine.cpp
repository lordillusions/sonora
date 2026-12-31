#include "engine/Quantisation.h"
#include "engine/AudioEngine.h"

#include <functional>
#include <map>
#include <optional>
#include <set>
#include "devices/NativeDevice.h"
#include "devices/RackProcessor.h"
#include "plugins/PluginDevice.h"

#include "engine/ClipLauncher.h"
#include "engine/MixCheck.h"
#include "devices/native/Utility.h"

#include "core/TimeUtils.h"
#include "core/Edit.h"
#include "midi/MidiClockOut.h"
#include "midi/MidiManager.h"
#include "plugins/PluginHost.h"

namespace sonora::engine
{

AudioEngine::AudioEngine(plugins::PluginHost& host, midi::MidiManager& midi) : host_(host), midi_(midi)
{
    ticksPerMicro_ = (double) juce::Time::getHighResolutionTicksPerSecond() / 1.0e6;
    if (const char* threads = std::getenv("SONORA_ENGINE_THREADS")) // ENG-14e: 1 = serial (A/B), N = N threads in all
        threadsOverride_ = std::max(0, std::atoi(threads));
    liveMidi_.ensureSize(midi::InputBlock::bufferCapacity);
    samples_.setLoaderPool(&loaderPool_);
    startTimerHz(10);
}

AudioEngine::~AudioEngine()
{
    lifetime_->store(false);
    stopTimer();
    deviceManager_.removeAudioCallback(this);
    deviceManager_.closeAudioDevice();
    workers_.stop();
    recorder_.deviceStopped();
    delete pendingPreview_.exchange(nullptr);
    delete retiredPreview_.exchange(nullptr);
    delete currentPreview_;
    delete pending_.exchange(nullptr);
    delete retired_.exchange(nullptr);
    delete current_;
    current_ = nullptr;
}

juce::String AudioEngine::initialiseAudio(const juce::XmlElement* savedState)
{
    // Open inputs only when audio recording is requested (COM-15: not even the saved one).
    std::unique_ptr<juce::XmlElement> outputOnly;
    if (savedState != nullptr) outputOnly = withoutInputs(*savedState, savedInputDevice_, savedInputChannels_);
    auto error = deviceManager_.initialise(0, 2, outputOnly.get(), true);
    deviceManager_.addAudioCallback(this);
    return error;
}

std::unique_ptr<juce::XmlElement> AudioEngine::withoutInputs(const juce::XmlElement& saved, juce::String& inputDevice, juce::String& inputChannels)
{
    auto copy = std::make_unique<juce::XmlElement>(saved);
    inputDevice = copy->getStringAttribute("audioInputDeviceName");
    if (const auto combined = copy->getStringAttribute("audioDeviceName"); combined.isNotEmpty())
    {
        // One device for both directions (older JUCE state): keep it as the output.
        inputDevice = combined;
        copy->setAttribute("audioOutputDeviceName", combined);
    }
    copy->removeAttribute("audioDeviceName");
    inputChannels = copy->getStringAttribute("audioDeviceInChans");
    copy->setAttribute("audioInputDeviceName", juce::String());
    copy->removeAttribute("audioDeviceInChans");
    return copy;
}

std::unique_ptr<juce::XmlElement> AudioEngine::audioStateForSettings() const
{
    auto state = deviceManager_.createStateXml();
    if (state != nullptr && savedInputDevice_.isNotEmpty() && state->getStringAttribute("audioInputDeviceName").isEmpty())
    {
        state->setAttribute("audioInputDeviceName", savedInputDevice_);
        if (savedInputChannels_.isNotEmpty()) state->setAttribute("audioDeviceInChans", savedInputChannels_);
    }
    return state;
}

int AudioEngine::inputChannelCount() const
{
    if (auto* device = deviceManager_.getCurrentAudioDevice()) return device->getInputChannelNames().size();
    return 0;
}

juce::String AudioEngine::enableRecordingInputs(int requiredChannels)
{
    auto setup = deviceManager_.getAudioDeviceSetup();
    if (setup.inputDeviceName.isEmpty())
        if (auto* type = deviceManager_.getCurrentDeviceTypeObject())
        {
            const auto names = type->getDeviceNames(true);
            if (names.contains(savedInputDevice_)) setup.inputDeviceName = savedInputDevice_; // the one chosen last time
            else if (! names.isEmpty()) setup.inputDeviceName = names[0];
        }
    if (setup.inputDeviceName.isEmpty()) return "No audio input device is available";
    setup.useDefaultInputChannels = false;
    // Keep channel indices physical: enable a contiguous prefix, never a compact sparse mapping.
    setup.inputChannels.clear();
    setup.inputChannels.setRange(0, std::clamp(requiredChannels, 1, 64), true);
    return deviceManager_.setAudioDeviceSetup(setup, true);
}

namespace
{
// ENG-17: whether the processor built for `before` also is what `after` builds. Values the running device owns (parameters,
// plug-in state, the on switch, rack chain mixers) are left out: the model takes them from the processor
// (captureDeviceState), and edits of them go through updateTrackDevices. What changes what gets built is compared.
bool sameContent(const std::shared_ptr<const std::string>& a, const std::shared_ptr<const std::string>& b)
{
    return a == b || (a && b && *a == *b);
}

bool sameBuild(const model::Device& a, const model::Device& b)
{
    if (a.kind != b.kind || a.type != b.type || a.id != b.id || a.maxPatch != b.maxPatch || a.maxPatchPath != b.maxPatchPath
        || a.sourceDirectory != b.sourceDirectory || ! sameContent(a.sourceXml, b.sourceXml))
        return false;
    if (a.sidechain.on != b.sidechain.on || a.sidechain.sourceTrackId != b.sidechain.sourceTrackId || a.sidechain.tap != b.sidechain.tap)
        return false;
    if (a.plugin.has_value() != b.plugin.has_value())
        return false;
    if (a.plugin)
    {
        const auto &p = *a.plugin, &q = *b.plugin;
        if (p.name != q.name || p.vst3Uid != q.vst3Uid || p.vst2UniqueId != q.vst2UniqueId || p.auType != q.auType
            || p.auSubType != q.auSubType || p.auManufacturer != q.auManufacturer || p.isInstrument != q.isInstrument)
            return false;
    }
    // Content the device decodes when it is built (wavetables, Hush sessions): the device rewrites it from its own state
    // (a new pointer with what it already plays), so the format decides; another decoded content comes with another id.
    if ((a.nativeContent == nullptr) != (b.nativeContent == nullptr) || (a.nativeContent && a.nativeContent->format != b.nativeContent->format))
        return false;
    if (a.sampleParts.size() != b.sampleParts.size())
        return false;
    for (size_t i = 0; i < a.sampleParts.size(); ++i)
    {
        const auto &x = a.sampleParts[i].sample, &y = b.sampleParts[i].sample;
        if (x.absolutePath != y.absolutePath || x.relativePath != y.relativePath || x.relativePathType != y.relativePathType
            || x.sourceDirectory != y.sourceDirectory)
            return false;
    }
    if (a.chains.size() != b.chains.size())
        return false;
    for (size_t c = 0; c < a.chains.size(); ++c)
    {
        const auto &x = a.chains[c], &y = b.chains[c];
        if (x.devices.size() != y.devices.size() || x.receivingNote != y.receivingNote || x.sendingNote != y.sendingNote
            || x.chokeGroup != y.chokeGroup || x.keyMin != y.keyMin || x.keyMax != y.keyMax || x.velMin != y.velMin
            || x.velMax != y.velMax || x.selMin != y.selMin || x.selMax != y.selMax)
            return false;
        for (size_t d = 0; d < x.devices.size(); ++d)
            if (! sameBuild(x.devices[d], y.devices[d]))
                return false;
    }
    return true;
}

// The first device with `id` that hosts a plug-in, in `list` or the rack chains inside it. A plain function: MSVC 14.52
// overflowed its stack on the recursive generic lambda (inside a lambda, through a std::function) this replaces (COM-7).
const model::Device* findPluginDevice(const std::vector<model::Device>& list, int id)
{
    for (const auto& d : list)
    {
        if (d.id == id && d.plugin) return &d;
        for (const auto& chain : d.chains)
            if (const auto* found = findPluginDevice(chain.devices, id)) return found;
    }
    return nullptr;
}

bool hasSavedState(const model::Device& d)
{
    return d.plugin && (! d.plugin->state.empty() || (d.kind == model::DeviceKind::PluginVst2 && d.plugin->vst2ProgramNumber > 0));
}
} // namespace

std::vector<std::string> AudioEngine::loadSong(const model::Song& song)
{
    return buildAndInstall(song, {}, nullptr, false);
}

std::vector<std::string> AudioEngine::buildAndInstall(const model::Song& song, devices::BuildContext reuse,
                                                      const std::shared_ptr<std::vector<const devices::DeviceProcessor*>>& prepared, bool sameSet)
{
    if (lastSong_.get() != &song)
        lastSong_ = std::make_unique<model::Song>(song);

    // Another set: the previous song's pending loads are no longer needed. The same set still wants them: a carried-over
    // Simpler whose sample is still queued would otherwise never get it.
    if (! sameSet) samples_.cancelQueued();

    devices::BuildContext ctx;
    ctx.pluginHost = &host_;
    ctx.sampleRate = sampleRate_;
    ctx.blockSize = blockSize_;
    ctx.placeholderForMissingInstruments = placeholderInstruments;
    ctx.takeRunningPlugin = std::move(reuse.takeRunningPlugin);
    ctx.takeRunningDevice = std::move(reuse.takeRunningDevice);

    auto result = buildGraph(*lastSong_, ctx, samples_);
    if (prepared) result.graph->alreadyPrepared = *prepared; // filled while the build took them

    transport_.setTempo(song.tempo);
    transport_.setTimeSignature(song.timeSigNumerator, song.timeSigDenominator);
    transport_.setLoop(song.loopOn, song.loopStart, song.loopLength);
    if (! sameSet) transport_.setPosition(0.0); // ENG-18: an edit of the same set keeps playing where it is

    installGraph(std::move(result.graph));
    host_.clearPreloaded(); // instances the build did not claim
    return result.log;
}

std::vector<std::string> AudioEngine::reloadSongKeepingPlugins(const model::Song& song, const KeepRunning& keep)
{
    lastReused_ = 0;
    lastReusedDevices_ = 0;
    lastHoldMs_ = 0.0;
    if (latest_ == nullptr || lastSong_ == nullptr) return loadSong(song);
    const bool running = deviceManager_.getCurrentAudioDevice() != nullptr;
    // ENG-18: an edit of the same set (duplicate, insert, delete, group tracks) starts the plug-ins its new or rebuilt tracks
    // need while the audio still plays: creating an instance and loading its state is the slow part of the build. The build
    // then claims them (PluginHost::instantiate) instead of creating them with the audio held.
    if (! keep.restoreSavedState) preloadNewPlugins(song, keep);
    // Another set: the audio callback is removed for the whole build (it may take seconds; the position starts over). The
    // same set: the callback is only held off (JUCE's callback lock), so the device keeps running and a short build just
    // makes the next callback start late, where removing it played silence and stopped the transport for every edit.
    std::optional<juce::ScopedLock> hold;
    const double holdStart = juce::Time::getMillisecondCounterHiRes();
    if (running && keep.restoreSavedState) deviceManager_.removeAudioCallback(this); // waits for a running callback
    else if (running) hold.emplace(deviceManager_.getAudioCallbackLock()); // waits for a running callback
    if (auto* p = pending_.exchange(nullptr))
    {
        delete current_;
        current_ = p;
    }
    // The new song's devices and tracks by id.
    std::map<std::pair<int, int>, const model::Device*> fresh;
    std::map<model::TrackId, const model::Track*> freshTracks;
    const auto index = [&](const model::Track& t) {
        freshTracks[t.id] = &t;
        for (const auto& d : t.devices) fresh[{t.id, d.id}] = &d;
    };
    for (const auto& t : song.tracks) index(t);
    for (const auto& t : song.returns) index(t);
    index(song.main);
    // Whole devices carry over only when the old graph was prepared the way the new one will be (else they are prepared
    // again like any other device).
    const bool samePrepare = juce::approximatelyEqual(latest_->preparedSampleRate, sampleRate_) && latest_->preparedBlockSize == blockSize_;
    using Key = std::pair<int, int>;
    auto keptDevices = std::make_shared<std::map<Key, std::unique_ptr<devices::DeviceProcessor>>>();
    auto kept = std::make_shared<std::map<Key, std::unique_ptr<juce::AudioPluginInstance>>>();
    const auto harvest = [&](const model::Track& t, int nodeIndex) {
        if (nodeIndex < 0 || (size_t) nodeIndex >= latest_->nodes.size()) return;
        auto& node = latest_->nodes[(size_t) nodeIndex];
        const auto now = freshTracks.find(t.id);
        if (now == freshTracks.end()) return; // deleted: its devices go with the old graph
        // A frozen or deactivated track builds something else than its devices; the edit's own tracks are built again.
        const bool whole = keep.wholeDevices && ! keep.rebuild.count(t.id) && ! t.frozen && ! t.deactivated
                           && ! now->second->frozen && ! now->second->deactivated;
        if (t.frozen || t.deactivated || keep.rebuild.count(t.id)) return;
        for (size_t di = 0; di < t.devices.size() && di < node.processorForModelDevice.size(); ++di)
        {
            auto* processor = node.processorForModelDevice[di];
            if (processor == nullptr) continue;
            const auto& before = t.devices[di];
            const auto found = fresh.find({t.id, before.id});
            if (found == fresh.end()) continue;
            const auto& after = *found->second;
            if (whole && sameBuild(before, after))
            {
                const auto owner = std::find_if(node.devices.begin(), node.devices.end(), [processor](const auto& p) { return p.get() == processor; });
                if (owner == node.devices.end()) continue;
                processor->setSidechain(nullptr, 0.0f); // its old source's tap goes with the old graph; the build links it again
                (*keptDevices)[{t.id, before.id}] = std::move(*owner);
                continue;
            }
            auto* plugin = dynamic_cast<plugins::PluginDevice*>(processor);
            if (plugin == nullptr || ! after.plugin || ! before.plugin || after.kind != before.kind
                || after.plugin->name != before.plugin->name || after.plugin->vst3Uid != before.plugin->vst3Uid)
                continue;
            if (keep.restoreSavedState && ! hasSavedState(after)) continue; // the previous set's state would stay
            auto instance = plugin->releaseInstance();
            if (keep.restoreSavedState && instance)
            {
                // Only where the saved state applies to this format (a VST2 device played by the VST3 build keeps defaults).
                const auto format = instance->getPluginDescription().pluginFormatName;
                const bool applies = (after.kind == model::DeviceKind::PluginVst3 && format == "VST3")
                                     || (after.kind == model::DeviceKind::PluginAu && format == "AudioUnit")
                                     || (after.kind == model::DeviceKind::PluginVst2 && format == "VST");
                if (! applies) continue; // released and destroyed: the new device gets a new instance
            }
            (*kept)[{t.id, before.id}] = std::move(instance);
        }
    };
    const auto& old = *lastSong_;
    for (size_t i = 0; i < old.tracks.size(); ++i) harvest(old.tracks[i], (int) i);
    for (size_t i = 0; i < old.returns.size() && i < latest_->returnNodes.size(); ++i) harvest(old.returns[i], latest_->returnNodes[i]);
    harvest(old.main, latest_->mainNode);

    devices::BuildContext reuse;
    auto prepared = std::make_shared<std::vector<const devices::DeviceProcessor*>>();
    reuse.takeRunningDevice = [keptDevices, prepared, samePrepare, this](int trackId, int deviceId) -> std::unique_ptr<devices::DeviceProcessor> {
        const auto it = keptDevices->find({trackId, deviceId});
        if (it == keptDevices->end()) return nullptr;
        ++lastReusedDevices_;
        auto device = std::move(it->second);
        keptDevices->erase(it);
        if (samePrepare) prepared->push_back(device.get());
        return device;
    };
    reuse.takeRunningPlugin = [kept, &fresh, &keep, this](int trackId, int deviceId) -> std::unique_ptr<juce::AudioPluginInstance> {
        const auto it = kept->find({trackId, deviceId});
        if (it == kept->end()) return nullptr;
        ++lastReused_;
        auto instance = std::move(it->second);
        kept->erase(it);
        if (keep.restoreSavedState)
            if (const auto device = fresh.find({trackId, deviceId}); device != fresh.end() && device->second->plugin)
            {
                juce::String error;
                host_.restoreSavedState(*instance, instance->getPluginDescription(), *device->second->plugin, device->second->kind, error);
            }
        return instance;
    };
    // Built from a copy of `song` taken first, so `fresh` (into `song`) stays valid while the callbacks run.
    auto log = buildAndInstall(song, std::move(reuse), prepared, ! keep.restoreSavedState);
    if (auto* p = pending_.exchange(nullptr)) // the old graph (with emptied plug-in devices) goes now, audio still off
    {
        delete current_;
        current_ = p;
    }
    if (running) lastHoldMs_ = juce::Time::getMillisecondCounterHiRes() - holdStart;
    if (running && keep.restoreSavedState) deviceManager_.addAudioCallback(this);
    hold.reset();
    return log; // instances no device claimed are destroyed with `kept`
}

void AudioEngine::preloadNewPlugins(const model::Song& song, const KeepRunning& keep)
{
    if (lastSong_ == nullptr) return;
    std::map<model::TrackId, const model::Track*> before;
    const auto index = [&](const model::Track& t) { before[t.id] = &t; };
    for (const auto& t : lastSong_->tracks) index(t);
    for (const auto& t : lastSong_->returns) index(t);
    index(lastSong_->main);
    std::function<void(const model::Device&)> preload = [&](const model::Device& device) {
        (void) preloadPlugin(device);
        for (const auto& chain : device.chains)
            for (const auto& child : chain.devices) preload(child);
    };
    const auto visit = [&](const model::Track& t) {
        if (t.frozen || t.deactivated) return; // they play something else than their devices
        const auto old = before.find(t.id);
        const bool fresh = old == before.end() || keep.rebuild.count(t.id) > 0 || old->second->frozen || old->second->deactivated;
        for (const auto& device : t.devices)
        {
            const bool known = ! fresh && std::any_of(old->second->devices.begin(), old->second->devices.end(),
                                                      [&](const model::Device& d) { return d.id == device.id; });
            if (! known) preload(device);
        }
    };
    for (const auto& t : song.tracks) visit(t);
    for (const auto& t : song.returns) visit(t);
    visit(song.main);
}

bool AudioEngine::preloadPlugin(const model::Device& device)
{
    const bool plugin = device.kind == model::DeviceKind::PluginVst3 || device.kind == model::DeviceKind::PluginAu
                        || device.kind == model::DeviceKind::PluginVst2;
    if (! plugin || ! device.plugin) return false;
    const auto match = host_.findMatch(*device.plugin, device.kind);
    return match && host_.preload(*match, *device.plugin, device.kind, sampleRate_, blockSize_);
}

void AudioEngine::installGraph(std::unique_ptr<EngineGraph> graph)
{
    startWorkers(workerConfig_.workgroup); // ENG-14e: first graph, or the block size grew
    graph->prepare(sampleRate_, blockSize_);
    controls_ = graph->controls;
    latest_ = graph.get();

    delete pending_.exchange(graph.release(), std::memory_order_acq_rel);

    if (deviceManager_.getCurrentAudioDevice() == nullptr)
    {
        // No audio thread running: we may swap directly.
        if (auto* p = pending_.exchange(nullptr))
        {
            delete current_;
            current_ = p;
        }
    }
}

void AudioEngine::timerCallback()
{
    recorder_.collectRetiredPreviews();
    delete retired_.exchange(nullptr, std::memory_order_acq_rel);
    delete retiredPreview_.exchange(nullptr, std::memory_order_acq_rel);
}

std::vector<std::string> AudioEngine::updateTrackDevices(int trackIndex, const model::Song& song)
{
    std::vector<std::string> log;
    const auto* track = model::trackAt(song, trackIndex);
    const auto* before = lastSong_ ? model::trackAt(*lastSong_, trackIndex) : nullptr;
    if (! latest_ || ! track || ! before || trackIndex < 0 || (size_t) trackIndex >= latest_->nodes.size()) return log;
    const juce::ScopedValueSetter<bool> changing(changingDevices_, true);
    auto& node = latest_->nodes[(size_t) trackIndex];
    devices::BuildContext context;
    context.song = &song;
    context.samples = &samples_;
    context.pluginHost = &host_;
    context.log = &log;
    context.sampleRate = sampleRate_;
    context.blockSize = blockSize_;
    context.placeholderForMissingInstruments = placeholderInstruments;
    std::vector<std::unique_ptr<devices::DeviceProcessor>> inserted(track->devices.size());
    std::vector<devices::DeviceProcessor*> pointers;
    const auto reusedIndex = [&](const model::Device& device) {
        for (size_t j = 0; j < before->devices.size() && j < node.processorForModelDevice.size(); ++j)
            if (before->devices[j].id == device.id && before->devices[j].type == device.type) return (int) j;
        return -1;
    };
    // DEV-15c: a hosted plug-in that moves into or out of a rack (Group / Ungroup, a rack edit that gives the rack a fresh
    // processor) keeps its running instance: the plug-ins of the devices that are not reused, by device id, go to the new
    // devices with the same id and plug-in. The audio stops first: their old processors must not run once emptied.
    std::map<int, plugins::PluginDevice*> movable;
    lastReused_ = 0;
    {
        std::set<int> reusedOld;
        for (const auto& device : track->devices)
            if (const int j = reusedIndex(device); j >= 0) reusedOld.insert(j);
        std::function<void(const model::Device&, devices::DeviceProcessor*)> harvest = [&](const model::Device& d, devices::DeviceProcessor* proc) {
            if (auto* plugin = dynamic_cast<plugins::PluginDevice*>(proc); plugin && d.plugin) movable[d.id] = plugin;
            if (const auto* rack = dynamic_cast<devices::RackProcessor*>(proc))
                for (size_t ci = 0; ci < d.chains.size() && ci < rack->chains().size(); ++ci)
                {
                    const auto& processors = rack->chains()[ci].processorForModelDevice;
                    for (size_t di = 0; di < d.chains[ci].devices.size() && di < processors.size(); ++di)
                        harvest(d.chains[ci].devices[di], processors[di]);
                }
        };
        for (size_t j = 0; j < before->devices.size() && j < node.processorForModelDevice.size(); ++j)
            if (reusedOld.count((int) j) == 0) harvest(before->devices[j], node.processorForModelDevice[j]);
    }
    std::map<int, std::string> handover; // device id -> plug-in name, for the new devices that take a running instance
    {
        const auto beforeOf = [&](int id) -> const model::Device* {
            return movable.count(id) > 0 ? findPluginDevice(before->devices, id) : nullptr;
        };
        std::function<void(const model::Device&)> want = [&](const model::Device& d) {
            if (d.plugin)
                if (const auto* old = beforeOf(d.id); old && old->kind == d.kind && old->plugin->name == d.plugin->name
                                                      && old->plugin->vst3Uid == d.plugin->vst3Uid)
                    handover[d.id] = d.plugin->name;
            for (const auto& chain : d.chains) for (const auto& child : chain.devices) want(child);
        };
        for (const auto& device : track->devices)
            if (reusedIndex(device) < 0) want(device);
    }
    const bool running = deviceManager_.getCurrentAudioDevice() != nullptr;
    bool stopped = false;
    // ENG-18: the new devices are created and prepared while the audio plays; only the swap below holds the callback off
    // (JUCE's callback lock: the device keeps running and the next callback starts a little late). Removing the callback
    // played silence, stopped the transport and re-prepared the inputs for every inserted effect.
    std::optional<juce::ScopedLock> hold;
    double holdStart = 0.0;
    lastHoldMs_ = 0.0;
    const auto stopAudio = [&] {
        if (stopped) return;
        stopped = true;
        if (running) { holdStart = juce::Time::getMillisecondCounterHiRes(); hold.emplace(deviceManager_.getAudioCallbackLock()); }
        if (auto* pending = pending_.exchange(nullptr))
        {
            delete current_;
            current_ = pending;
        }
    };
    if (! handover.empty())
    {
        stopAudio();
        context.trackId = track->id;
        context.takeRunningPlugin = [&](int, int deviceId) -> std::unique_ptr<juce::AudioPluginInstance> {
            const auto found = movable.find(deviceId);
            if (handover.count(deviceId) == 0 || found == movable.end()) return nullptr;
            auto instance = found->second->releaseInstance();
            movable.erase(found);
            if (instance) ++lastReused_;
            return instance;
        };
    }
    for (size_t i = 0; i < track->devices.size(); ++i)
    {
        const auto& device = track->devices[i];
        const int j = reusedIndex(device);
        devices::DeviceProcessor* reused = j >= 0 ? node.processorForModelDevice[(size_t) j] : nullptr;
        if (! reused)
        {
            inserted[i] = devices::createDevice(device, context);
            if (inserted[i]) inserted[i]->prepare(sampleRate_, blockSize_);
            reused = inserted[i].get();
        }
        else if (device.type == "SonoraMaster" || device.type == "SonoraMasterEq" || device.type == "SonoraMasterBus"
                 || device.type == "SonoraClipper" || device.type == "SonoraMasterLimiter")
        {
            // MAS-2. Preset edits keep device ids and automation targets. Apply
            // their values to the reused instance on apply, undo and redo.
            if (auto* native = dynamic_cast<devices::NativeDevice*>(reused)) native->loadFromModel(device);
        }
        pointers.push_back(reused);
    }
    stopAudio();
    std::vector<std::unique_ptr<devices::DeviceProcessor>> devices;
    for (size_t i = 0; i < pointers.size(); ++i)
    {
        if (inserted[i]) devices.push_back(std::move(inserted[i]));
        else if (pointers[i])
            for (auto& existing : node.devices)
                if (existing.get() == pointers[i]) { devices.push_back(std::move(existing)); break; }
    }
    node.processorForModelDevice = std::move(pointers);
    node.devices = std::move(devices);
    std::erase_if(node.sidechains, [&](const auto& link) {
        return std::find(node.processorForModelDevice.begin(), node.processorForModelDevice.end(), link.device)
                   == node.processorForModelDevice.end();
    });
    // PLG-22: link the sidechains of this track's new or re-routed devices, as buildGraph does for a whole set. Without
    // this a sidechain chosen in the app reached the model but never the device until the set was reopened.
    {
        const int numTracks = (int) song.tracks.size();
        const auto nodeOf = [&](model::TrackId id) {
            for (int i = 0; i < numTracks; ++i) if (song.tracks[(size_t) i].id == id) return i;
            for (size_t i = 0; i < song.returns.size(); ++i) if (song.returns[i].id == id) return numTracks + (int) i;
            return -1;
        };
        bool linked = false;
        for (size_t di = 0; di < track->devices.size() && di < node.processorForModelDevice.size(); ++di)
        {
            const auto& sc = track->devices[di].sidechain;
            auto* proc = node.processorForModelDevice[di];
            if (! sc.routed() || proc == nullptr) continue;
            if (std::any_of(node.sidechains.begin(), node.sidechains.end(), [&](const auto& l) { return l.device == proc; })) continue;
            const int source = nodeOf(sc.sourceTrackId);
            if (source < 0 || source == trackIndex || source >= (int) latest_->nodes.size())
            {
                log.push_back("Sidechain of '" + track->devices[di].displayName + "' listens to a track we cannot find: ignored");
                continue;
            }
            const int tap = sc.tap == model::Sidechain::Tap::PreFx ? 0 : sc.tap == model::Sidechain::Tap::PostFx ? 1 : 2;
            auto& from = latest_->nodes[(size_t) source];
            if (! from.needTap[(size_t) tap]) // the audio callback is detached here: allocating is fine
            {
                from.tap[(size_t) tap].setSize(2, std::max({1, blockSize_, latest_->preparedBlockSize}));
                from.tap[(size_t) tap].clear();
                from.needTap[(size_t) tap] = true;
            }
            node.sidechains.push_back({proc, source, tap, (float) sc.gain});
            proc->setSidechainLevels((float) sc.gain, (float) sc.mix);
            linked = true;
        }
        if (linked) latest_->orderSidechainSources();
    }
    const bool clipsChanged = node.clipsEdited || node.clipSwap->pending.load() != nullptr;
    delete node.clipSwap->pending.exchange(nullptr);
    delete node.clipSwap->retired.exchange(nullptr);
    auto set = buildClipSet(*track, node, song, samples_, log);
    node.sessionAvailability = set->hasSessionClip;
    node.clipSwap->pending.store(set.release());
    auto& controls = (*latest_->controls)[(size_t) node.controlIndex];
    applyPendingClips(node, controls);
    // A newly inserted Mix Check gain must follow the current beat even when stopped.
    // Never inherit a removed processor's hand override or last written value at the same slot.
    for (const auto& binding : node.automation)
    {
        if (binding.kind != AutomationBinding::Kind::DeviceParam || binding.index != devices::Utility::Gain ||
            (size_t) binding.deviceSlot >= track->devices.size() || binding.lane.empty()) continue;
        const auto& device = track->devices[(size_t) binding.deviceSlot];
        if (! mixUtility(device) || reusedIndex(device) >= 0) continue;
        if (binding.deviceSlot < 16)
        {
            const int key = automationOverrideKey(binding.kind, binding.index, binding.deviceSlot);
            setAutomationOverridden(controls, key, false);
            controls.automationWrote.reset((size_t) key);
        }
        applyBindingValue(binding, controls, binding.lane.valueAt(transport_.positionBeats()));
    }
    node.clipsEdited = clipsChanged; // inserting an effect keeps currently sounding instrument voices
    delete node.clipSwap->retired.exchange(nullptr);
    latest_->computeDelayCompensation();
    latest_->schedule = buildRenderSchedule(*latest_); // sidechain links of removed devices are gone
    *model::trackAt(*lastSong_, trackIndex) = *track;
    if (hold) lastHoldMs_ = juce::Time::getMillisecondCounterHiRes() - holdStart;
    hold.reset();
    if (reprepareQueued_)
    {
        reprepareQueued_ = false;
        queueReprepare();
    }
    return log;
}

void AudioEngine::reprepareGraph()
{
    if (changingDevices_) { reprepareQueued_ = true; return; }
    if (! latest_) return;
    const juce::ScopedValueSetter<bool> changing(changingDevices_, true);
    if (beforeReprepare) beforeReprepare();
    const bool running = deviceManager_.getCurrentAudioDevice() != nullptr;
    if (running) deviceManager_.removeAudioCallback(this);
    if (auto* pending = pending_.exchange(nullptr))
    {
        delete current_;
        current_ = pending;
    }
    latest_->prepare(sampleRate_, blockSize_);
    if (running) deviceManager_.addAudioCallback(this);
    if (afterReprepare) afterReprepare();
    if (reprepareQueued_)
    {
        reprepareQueued_ = false;
        queueReprepare();
    }
}

void AudioEngine::previewSample(const std::string& path)
{
    previewSample(PreviewRequest{path, 0, 0, false});
}

void AudioEngine::previewSample(const PreviewRequest& request)
{
    auto preview = std::make_unique<Preview>();
    previewPaused_.store(false, std::memory_order_relaxed); // a new audition always starts playing
    preview->pitchRatio = std::pow(2.0, request.semitones / 12.0);
    if (! request.path.empty()) preview->sample = samples_.request(request.path);
    // SPL-4: build the warped, pitched, looping clip for the synced preview up front (off the audio thread). A blocking
    // decode of the short preview file is fine on the message thread; the stretcher's buffers are allocated here too.
    if (! request.path.empty() && request.syncToProject && request.sourceBpm >= 20 && request.sourceBpm <= 999)
        if (auto data = samples_.load(request.path); data && data->audio.getNumSamples() > 0)
        {
            const double seconds = (double) data->audio.getNumSamples() / data->sampleRate;
            const double loopBeats = seconds * request.sourceBpm / 60.0;
            model::Clip clip;
            clip.kind = model::Clip::Kind::Audio;
            clip.sampleRate = data->sampleRate;
            clip.lengthSamples = data->audio.getNumSamples();
            clip.warped = true;
            clip.warpMode = model::WarpMode::Complex; // general-purpose stretch for an arbitrary loop
            clip.warpMarkers = {{0.0, 0.0}, {seconds, loopBeats}};
            clip.loop = {0, loopBeats, 0, false};
            clip.currentStart = 0;
            clip.currentEnd = loopBeats;
            clip.pitchCoarse = request.semitones;
            preview->clip = prepareClip(clip, SampleSlot::makeReady(data));
            preview->play = std::make_unique<AudioPlayState>();
            preview->play->prepare(sampleRate_, blockSize_);
            preview->scratch.setSize(2, blockSize_);
            preview->loopBeats = loopBeats;
            preview->sync = loopBeats > 0;
        }
    delete retiredPreview_.exchange(nullptr, std::memory_order_acq_rel);
    delete pendingPreview_.exchange(preview.release(), std::memory_order_acq_rel);
}

void AudioEngine::renderPreview(float* const* outputs, int numOutputs, int numSamples, const PreviewSync* sync)
{
    if (retiredPreview_.load(std::memory_order_acquire) == nullptr)
        if (auto* next = pendingPreview_.exchange(nullptr, std::memory_order_acq_rel))
        {
            retiredPreview_.store(currentPreview_, std::memory_order_release);
            currentPreview_ = next;
        }
    auto* preview = currentPreview_;
    if (! preview) { previewPlaying_.store(false); return; }
    if (previewPaused_.load(std::memory_order_relaxed)) { previewPlaying_.store(true, std::memory_order_relaxed); return; } // held
    const float previewGain = previewGain_.load(std::memory_order_relaxed);

    // SPL-4: synced path — a warped, pitched loop that starts on the next bar when the transport is playing.
    if (preview->sync && preview->play && preview->clip.sample && preview->clip.sample->get() != nullptr && sync != nullptr
        && numSamples <= preview->scratch.getNumSamples())
    {
        const double spb = sampleRate_ * 60.0 / std::max(1.0, sync->tempo);
        if (! preview->started)
        {
            if (sync->playing)
            {
                if (preview->startTimelineBeat < 0)
                    preview->startTimelineBeat = std::ceil((sync->currentBeat + 1e-4) / sync->barBeats) * sync->barBeats;
                if (sync->currentBeat + numSamples / spb >= preview->startTimelineBeat) preview->started = true;
                else { previewPlaying_.store(true, std::memory_order_relaxed); return; } // armed, waiting for the bar
            }
            else preview->started = true; // transport stopped: audition immediately
        }
        preview->scratch.clear();
        BlockSegment seg{0, numSamples, preview->beat, spb};
        preview->play->render(preview->clip, seg, sync->tempo, preview->scratch);
        for (int ch = 0; ch < std::min(2, numOutputs); ++ch)
            if (outputs[ch]) juce::FloatVectorOperations::addWithMultiply(outputs[ch], preview->scratch.getReadPointer(ch), previewGain, numSamples);
        preview->beat += numSamples / spb;
        if (preview->loopBeats > 0 && preview->beat >= preview->loopBeats)
        {
            preview->beat -= preview->loopBeats; // seamless-enough loop for audition
            preview->play->reset();
        }
        previewPlaying_.store(true, std::memory_order_relaxed);
        return;
    }

    // Native path: one-shot (or no transport context), transposed by resampling.
    const auto* data = preview->sample ? preview->sample->get() : nullptr;
    if (! data || data->audio.getNumSamples() == 0) { previewPlaying_.store(false); return; }
    const int frames = data->audio.getNumSamples();
    const double ratio = data->sampleRate / sampleRate_ * preview->pitchRatio;
    for (int i = 0; i < numSamples && preview->position < frames; ++i, preview->position += ratio)
    {
        const int a = (int) preview->position, b = std::min(frames - 1, a + 1);
        const float fraction = (float) (preview->position - a);
        for (int ch = 0; ch < std::min(2, numOutputs); ++ch)
            if (outputs[ch])
            {
                const float* samples = data->audio.getReadPointer(ch);
                outputs[ch][i] += 0.5f * previewGain * (samples[a] + fraction * (samples[b] - samples[a]));
            }
    }
    previewPlaying_.store(preview->position < frames, std::memory_order_relaxed);
}

void AudioEngine::audioDeviceAboutToStart(juce::AudioIODevice* device)
{
    const double sr = device->getCurrentSampleRate();
    const int bs = device->getCurrentBufferSizeSamples();
    const bool changed = ! juce::approximatelyEqual(sr, sampleRate_) || bs > blockSize_;
    sampleRate_ = sr;
    metronome_.prepare(sr);
    blockSize_ = juce::jmax(bs, blockSize_);

    const auto activeInputs = device->getActiveInputChannels();
    inputPhysicalChannels_.fill(-1);
    numPhysicalInputs_ = std::min(64, activeInputs.getHighestBit() + 1);
    int callbackIndex = 0;
    for (int channel = 0; channel < numPhysicalInputs_ && callbackIndex < 64; ++channel)
        if (activeInputs[channel]) inputPhysicalChannels_[(size_t) callbackIndex++] = channel;
    std::vector<bool> active((size_t) numPhysicalInputs_);
    for (int channel = 0; channel < numPhysicalInputs_; ++channel) active[(size_t) channel] = activeInputs[channel];
    // ENG-18: the same device restarting (offline render, reprepare) keeps the last minute of input (TRK-4, up to 8 x 60 s of
    // floats: reallocating it took tens of ms each time) and the Main monitor's loudness integration.
    if (! juce::approximatelyEqual(sr, preparedCaptureRate_) || active != preparedCaptureInputs_)
    {
        monitor_.prepare(sr);
        audioCapture_.prepare(active, sr);
        preparedCaptureRate_ = sr;
        preparedCaptureInputs_ = std::move(active);
    }
    startWorkers(device->getWorkgroup()); // ENG-14e: helpers join the device's realtime workgroup (no-op when unchanged)
    if (changed) queueReprepare();
}

void AudioEngine::audioDeviceStopped() { recorder_.deviceStopped(); }

void AudioEngine::queueReprepare()
{
    const std::weak_ptr<std::atomic<bool>> life = lifetime_;
    juce::MessageManager::callAsync([this, life] {
        const auto alive = life.lock();
        if (alive && alive->load() && ! graphPreparedForDevice()) reprepareGraph();
    });
}

// ============================================================================ audio thread

namespace
{
const PreparedTakeLane* auditionedTake(const TrackNode& node)
{
    if (node.auditionLane >= 0)
        for (const auto& take : node.takes) if (take.id == node.auditionLane) return &take;
    return nullptr;
}
const std::vector<PreparedClip>& audibleArrangement(const TrackNode& node)
{
    const auto* take = auditionedTake(node);
    return take ? take->clips : node.clips;
}
}

void AudioEngine::renderClips(TrackNode& node, const BlockSegment* segs, int numSegs, double tempo)
{
    for (int s = 0; s < numSegs; ++s)
        for (const auto& clip : audibleArrangement(node))
        {
            if (clip.kind == model::Clip::Kind::Midi)
                renderMidiClip(clip, segs[s], node.midi, node.refreshMidiControllers, &node.midiControllerOverflow);
            else
                node.audioState.render(clip, segs[s], tempo, node.buffer);
        }
}

void AudioEngine::renderTrackClips(TrackNode& node, TrackControls& c, const BlockSegment* segs, int numSegs, double tempo,
                                   const Transport::BlockStart& bs, int numSamples, devices::HostInfo& trackHost,
                                   const Recorder::CaptureRange* ranges)
{
    if (bs.justStopped)
    {
        if (! c.arrangementOn.load(std::memory_order_relaxed))
            c.generatorPlayback.store(false, std::memory_order_relaxed);
        // Stopping the transport stops every session clip (the arrangement stays overridden until
        // "Back to Arrangement", like in Live).
        node.sessionElapsed = 0;
        c.sessionElapsed.store(0, std::memory_order_relaxed);
        c.playingSlot.store(TrackControls::kNoSlot, std::memory_order_relaxed);
        const int queued = c.queuedSlot.load(std::memory_order_acquire);
        if (queued >= 0)
            c.queuedSlot.store(TrackControls::kNothingQueued, std::memory_order_relaxed);
        c.repeatSlot.store(TrackControls::kNoSlot, std::memory_order_release);
    }

    // A take owns its clock/voices while recording or auditioning; a held button must not restart it.
    if (node.auditionLane >= 0 || recorder_.audioCapturesTrack(node.controlIndex))
        c.repeatSlot.store(TrackControls::kNoSlot, std::memory_order_release);

    // A pending launch / stop takes effect at the next quantisation boundary inside this block.
    int launchOffset = -1, newSlot = TrackControls::kNoSlot;
    const int queued = c.queuedSlot.load(std::memory_order_acquire);
    if (! bs.playing && (queued == TrackControls::kQueuedStop || queued == TrackControls::kQueuedArrangement))
    {
        c.generatorPlayback.store(queued == TrackControls::kQueuedArrangement, std::memory_order_relaxed);
        c.queuedSlot.store(TrackControls::kNothingQueued, std::memory_order_release);
    }
    trackHost.trackPlayback = c.generatorPlayback.load(std::memory_order_relaxed);
    const float queuedGain = c.queuedLaunchGain.load(std::memory_order_relaxed);
    const int repeatSlot = c.repeatSlot.load(std::memory_order_acquire);
    const double repeatQuant = c.repeatQuant.load(std::memory_order_relaxed);
    bool repeatPending = queued >= 0 && queued == repeatSlot;
    if (queued != TrackControls::kNothingQueued && bs.playing && numSegs > 0)
    {
        const double quant = c.queuedQuant.load(std::memory_order_relaxed);
        for (int s = 0; s < numSegs; ++s)
        {
            const int frame = quantisedSample(segs[s], quant, transport_.loopEnabled(), transport_.loopStart(),
                                               transport_.loopStart() + transport_.loopLength());
            if (frame >= 0 && frame < segs[s].numSamples)
            {
                launchOffset = segs[s].sampleOffset + frame;
                break;
            }
        }
        if (launchOffset >= 0)
            newSlot = queued < 0 ? TrackControls::kNoSlot : queued;
    }

    int slot = c.playingSlot.load(std::memory_order_relaxed);
    double launchBeat = c.launchBeat.load(std::memory_order_relaxed);
    const uint64_t route = c.inputRoute.load(std::memory_order_relaxed);
    const int monitor = c.monitoring.load(std::memory_order_relaxed);
    const auto source = model::inputKind(route);
    const bool validInput = source == model::InputKind::Midi || source == model::InputKind::AudioMono || source == model::InputKind::AudioStereo;
    const bool baseMonitor = validInput && (monitor == 0 || (monitor == 1 && c.armed.load(std::memory_order_relaxed)));
    auto& mask = node.inputMonitorMask;
    std::fill_n(mask.begin(), numSamples, baseMonitor ? 1 : 0);
    if (node.inputMonitored && (! baseMonitor || node.lastInputRoute != route))
    {
        for (int channel = 1; channel <= 16; ++channel) node.midi.addEvent(juce::MidiMessage::allNotesOff(channel), 0);
        releaseMidiControllers(node.midi, 0);
    }
    node.lastInputRoute = route;
    const bool renderEnabled = monitor != 0;
    auto inhibitInput = [&](const PreparedClip& clip, const BlockSegment& segment, double offset, bool releaseInput = true) {
        if (! baseMonitor || monitor != 1) return;
        const double start = clip.currentStart + offset, end = clip.currentEnd + offset;
        if (start >= segment.endBeats() || end <= segment.startBeats) return;
        const int first = segment.sampleOffset + (int) std::floor(std::clamp((start - segment.startBeats) * segment.samplesPerBeat, 0.0, (double) segment.numSamples));
        const int last = segment.sampleOffset + (int) std::ceil(std::clamp((end - segment.startBeats) * segment.samplesPerBeat, 0.0, (double) segment.numSamples));
        if (first < last)
        {
            const bool wasOn = mask[(size_t) first] != 0 && (first > 0 ? mask[(size_t) first - 1] != 0 : node.inputMonitored);
            if (wasOn && releaseInput)
            {
                for (int channel = 1; channel <= 16; ++channel) node.midi.addEvent(juce::MidiMessage::allNotesOff(channel), first);
                releaseMidiControllers(node.midi, first);
            }
            std::fill(mask.begin() + first, mask.begin() + last, 0);
        }
    };

    auto renderPlayback = [&](const BlockSegment& seg, int part, double partLaunch, bool arrangementActive, bool inhibitMonitoring = true) {
        if (! renderEnabled || seg.numSamples <= 0)
            return;
        if (node.auditionLane >= 0)
        {
            if (inhibitMonitoring) for (const auto& clip : audibleArrangement(node)) inhibitInput(clip, seg, 0);
            renderClips(node, &seg, 1, tempo);
        }
        else if (part >= 0 && (size_t) part < node.sessionClips.size() && node.hasSessionClip[(size_t) part] != 0)
        {
            const auto& clip = node.sessionClips[(size_t) part];
            if (inhibitMonitoring) inhibitInput(clip, seg, partLaunch, ! recorder_.hasOverdubPreview(node.controlIndex, part, clip.probabilitySeed));
            // No lead: the session clock is continuous across Arrangement wraps.
            const BlockSegment shifted{seg.sampleOffset, seg.numSamples, seg.startBeats - partLaunch, seg.samplesPerBeat};
            if (clip.kind == model::Clip::Kind::Midi)
            {
                const Recorder::CaptureRange* range = nullptr;
                if (ranges) for (int i = 0; i < numSegs; ++i)
                    if ((ranges[i].offset < seg.sampleOffset + seg.numSamples && ranges[i].offset + ranges[i].count > seg.sampleOffset)
                        || (ranges[i].punchEnd && ranges[i].offset + ranges[i].count >= seg.sampleOffset
                            && ranges[i].offset + ranges[i].count < seg.sampleOffset + seg.numSamples))
                    { range = &ranges[i]; break; }
                if (! recorder_.renderOverdub(node.controlIndex, part, clip, shifted, node.inputMidi, range, node.midi,
                                              node.refreshMidiControllers, &node.midiControllerOverflow, node.sessionLaunchGain))
                    renderMidiClip(clip, shifted, node.midi, node.refreshMidiControllers, &node.midiControllerOverflow,
                                   nullptr, nullptr, node.sessionLaunchGain);
            }
            else
            {
                node.audioState.render(clip, shifted, tempo, node.buffer);
                if (node.sessionLaunchGain < 1.0f)
                    node.buffer.applyGain(seg.sampleOffset, seg.numSamples, node.sessionLaunchGain);
            }
        }
        else if (arrangementActive)
        {
            if (inhibitMonitoring) for (const auto& clip : audibleArrangement(node)) inhibitInput(clip, seg, 0);
            renderClips(node, &seg, 1, tempo);
        }
        node.refreshMidiControllers = false;
    };
    auto renderPart = [&](const BlockSegment& seg, int part, double partLaunch, bool arrangementActive) {
        if (part >= 0) partLaunch = seg.startBeats - node.sessionElapsed;
        auto advanceSession = [&] {
            if (part >= 0)
            {
                const double elapsed = seg.numSamples / seg.samplesPerBeat;
                node.sessionElapsed += elapsed;
                if (part == repeatSlot) node.repeatRemaining -= elapsed;
            }
        };
        const int end = seg.sampleOffset + seg.numSamples;
        int recordStart = -1, recordEnd = -1;
        if (ranges) for (int i = 0; i < numSegs; ++i)
            if (ranges[i].count > 0 && ranges[i].offset < end && ranges[i].offset + ranges[i].count > seg.sampleOffset)
            { recordStart = ranges[i].offset; recordEnd = recordStart + ranges[i].count; break; }
        if (recordStart < 0 || recordEnd <= seg.sampleOffset || recordStart >= end)
        { renderPlayback(seg, part, partLaunch, arrangementActive); advanceSession(); return; }
        const int first = std::max(seg.sampleOffset, recordStart), last = std::min(end, recordEnd);
        const bool overdubbing = recorder_.overdubsTrack(node.controlIndex);
        if (recorder_.audioSessionRecording(node.controlIndex))
        {
            recorder_.beginSessionContent(node.controlIndex, node.sessionElapsed + (first - seg.sampleOffset) / seg.samplesPerBeat);
            if (! overdubbing)
            {
                c.arrangementOn.store(false, std::memory_order_relaxed);
                c.playingSlot.store(TrackControls::kNoSlot, std::memory_order_relaxed);
                slot = TrackControls::kNoSlot;
            }
        }
        auto leadAt = [&](int offset) { return offset == seg.sampleOffset ? seg.lead : 0.0; }; // first non-empty piece
        renderPlayback({seg.sampleOffset, first - seg.sampleOffset, seg.startBeats, seg.samplesPerBeat, seg.lead}, part, partLaunch, arrangementActive);
        if (overdubbing)
        {
            renderPlayback({first, last - first, seg.startBeats + (first - seg.sampleOffset) / seg.samplesPerBeat, seg.samplesPerBeat, leadAt(first)}, part, partLaunch, arrangementActive, false);
            if (baseMonitor) std::fill(mask.begin() + first, mask.begin() + last, 1);
        }
        const bool inputWasAudible = baseMonitor && (first > 0 ? mask[(size_t) first - 1] != 0 : node.inputMonitored);
        if (! overdubbing && node.kind == model::TrackKind::Midi && ! inputWasAudible && (! node.recordingClipSuppressed || first > 0))
            for (int channel = 1; channel <= 16; ++channel)
                node.midi.addEvent(juce::MidiMessage::allNotesOff(channel), first);
        if (! recorder_.audioSessionRecording(node.controlIndex) || overdubbing)
            renderPlayback({last, end - last, seg.startBeats + (last - seg.sampleOffset) / seg.samplesPerBeat, seg.samplesPerBeat, leadAt(last)}, part, partLaunch, arrangementActive);
        advanceSession();
    };

    for (int s = 0; s < numSegs; ++s)
    {
        const auto& seg = segs[s];
        const int end = seg.sampleOffset + seg.numSamples;
        int cursor = seg.sampleOffset;
        while (cursor < end)
        {
            int boundary = end;
            bool launching = launchOffset >= cursor && launchOffset < end;
            if (launching) boundary = launchOffset;
            const double interval = std::max(repeatQuant, 1.0 / seg.samplesPerBeat);
            if (! repeatPending && slot >= 0 && slot == repeatSlot && repeatQuant > 0.0)
            {
                // Preserve fractional-sample overshoot: repeated launches must not accumulate drift.
                const int remaining = (int) std::ceil(std::clamp(node.repeatRemaining * seg.samplesPerBeat - 1e-8,
                                                                0.0, (double) (end - cursor)));
                if (cursor + remaining < boundary)
                { boundary = cursor + remaining; launching = false; }
            }
            const double position = seg.startBeats + (cursor - seg.sampleOffset) / seg.samplesPerBeat;
            renderPart({cursor, boundary - cursor, position, seg.samplesPerBeat, cursor == seg.sampleOffset ? seg.lead : 0.0}, slot, launchBeat,
                       c.arrangementOn.load(std::memory_order_relaxed));
            if (boundary == end) break;

            // switch: release whatever the old clip was playing, then continue with the new state
            if (renderEnabled) { for (int channel = 1; channel <= 16; ++channel) node.midi.addEvent(juce::MidiMessage::allNotesOff(channel), boundary); releaseMidiControllers(node.midi, boundary); }
            node.audioState.reset();
            node.refreshMidiControllers = true;
            // Legato: the new clip continues at the position the previous one had reached.
            // A held Repeat retrigger always restarts the content, including when Legato is enabled.
            const bool legato = launching && slot >= 0 && newSlot >= 0 && (size_t) newSlot < node.sessionClips.size()
                                && node.hasSessionClip[(size_t) newSlot] != 0 && node.sessionClips[(size_t) newSlot].legato;
            const double carried = legato ? node.sessionElapsed : 0.0;
            node.sessionElapsed = carried;
            if (launching)
            {
                const bool generatorPlayback = queued != TrackControls::kQueuedStop;
                if (generatorPlayback != trackHost.trackPlayback)
                {
                    c.generatorPlayback.store(generatorPlayback, std::memory_order_relaxed);
                    trackHost.trackPlaybackChange = boundary;
                }
                slot = newSlot;
                node.sessionLaunchGain = queuedGain;
                node.repeatRemaining = repeatQuant;
                repeatPending = false;
                c.queuedSlot.store(TrackControls::kNothingQueued, std::memory_order_release);
                launchOffset = -1;
            }
            else
                node.repeatRemaining += interval;
            // The clip's beat 0 is the sample the launch lands on (not the exact boundary, which can
            // lie a fraction of a sample earlier and would clip the clip's first note).
            launchBeat = seg.startBeats + (boundary - seg.sampleOffset) / seg.samplesPerBeat - carried;
            c.playingSlot.store(slot, std::memory_order_relaxed);
            c.launchBeat.store(launchBeat, std::memory_order_relaxed);
            if (slot >= 0)
                c.arrangementOn.store(false, std::memory_order_relaxed);
            cursor = boundary;
        }
    }
    c.sessionElapsed.store(node.sessionElapsed, std::memory_order_relaxed);
    node.inputMonitored = numSamples > 0 && mask[(size_t) numSamples - 1] != 0;
    node.recordingClipSuppressed = ranges && numSegs > 0 && ranges[numSegs - 1].count > 0
                                  && ranges[numSegs - 1].offset + ranges[numSegs - 1].count >= numSamples;
}

void AudioEngine::applyPendingClips(TrackNode& node, TrackControls& controls)
{
    auto& swap = *node.clipSwap;
    if (swap.retired.load(std::memory_order_acquire) != nullptr)
        return; // the message thread has not released the previously replaced set yet
    if (auto* set = swap.pending.exchange(nullptr, std::memory_order_acq_rel))
    {
        // Retired bindings cannot restore a value later, so release active envelope overrides first.
        auto restore = [&](std::vector<ClipEnvelopeBinding>& bindings) {
            for (auto& b : bindings) if (b.active) { applyBindingValue(b.target, controls, b.baseValue); b.active = false; }
        };
        if (! set->takesOnly || node.auditionLane != set->auditionLane) restore(node.clipEnvelopes);
        for (auto& take : node.takes) restore(take.envelopes);
        if (! set->takesOnly || node.auditionLane != set->auditionLane) restore(node.sessionEnvelopes);
        const bool audibleChanged = ! set->takesOnly || node.auditionLane >= 0 || set->auditionLane >= 0;
        // Scene rows moved: renumber the slots, and remember which clip is sounding so it can carry on.
        const int before = controls.playingSlot.load(std::memory_order_relaxed);
        int after = before;
        bool stopped = false;
        for (const auto& s : set->shifts)
        {
            const int playing = after;
            auto move = [&](std::atomic<int>& slot) {
                const int old = slot.load(std::memory_order_acquire);
                if (old < 0) return;
                const int moved = model::shiftedSlot(s.shift, s.inserted, s.track, playing, old);
                slot.store(moved >= 0 ? moved : TrackControls::kNoSlot, std::memory_order_release);
            };
            if (const int queued = controls.queuedSlot.load(std::memory_order_acquire); queued >= 0)
            {
                const int moved = model::shiftedSlot(s.shift, s.inserted, s.track, playing, queued);
                controls.queuedSlot.store(moved >= 0 ? moved : TrackControls::kNothingQueued, std::memory_order_release);
            }
            move(controls.repeatSlot);
            if (playing >= 0) after = model::shiftedSlot(s.shift, s.inserted, s.track, playing, playing);
            stopped |= playing >= 0 && after < 0;
        }
        if (after != before) controls.playingSlot.store(after >= 0 ? after : TrackControls::kNoSlot, std::memory_order_relaxed);
        const bool seamless = set->seamless && ! stopped && ! set->takesOnly;
        const PreparedClip* soundingSession = seamless && before >= 0 && (size_t) before < node.sessionClips.size()
                                                  ? &node.sessionClips[(size_t) before] : nullptr;
        const PreparedClip* oldArrangement = node.clips.data();
        const size_t arrangementCount = node.clips.size();
        if (! set->takesOnly)
        {
            std::swap(node.clips, set->arrangement);
            std::swap(node.automation, set->automation);
            std::swap(node.midiControllers, set->midiControllers);
            std::swap(node.sessionClips, set->session);
            std::swap(node.hasSessionClip, set->hasSessionClip);
            std::swap(node.sessionEnvelopes, set->sessionEnvelopes);
            std::swap(node.clipEnvelopes, set->envelopes);
        }
        std::swap(node.takes, set->takes);
        node.auditionLane = set->auditionLane;
        controls.auditionLane.store(node.auditionLane, std::memory_order_relaxed);
        if (seamless)
        {
            if (soundingSession != nullptr && (size_t) after < node.sessionClips.size())
            {
                const auto& clip = node.sessionClips[(size_t) after];
                node.audioState.retarget(*soundingSession, clip);
                // Note chance follows the clip's identity, so the copy may skip a note-off the original owes.
                node.clipsEdited |= std::any_of(clip.notes.begin(), clip.notes.end(),
                                                [](const auto& note) { return note.probability < 1.0f; });
            }
            for (size_t i = 0; i < std::min(arrangementCount, node.clips.size()); ++i)
                node.audioState.retarget(oldArrangement[i], node.clips[i]);
        }
        else if (audibleChanged)
        {
            node.clipsEdited = true;
            node.audioState.reset(); // a sounding clip may belong to the retired set
        }
        swap.retired.store(set, std::memory_order_release);
    }
}

void AudioEngine::updateTrackClips(int trackIndex, const model::Song& song, bool takesOnly, const SlotShift* shift)
{
    auto* graph = latest_;
    const model::Track* track = nullptr;
    const int nt = (int) song.tracks.size(), nr = (int) song.returns.size();
    if (trackIndex >= 0 && trackIndex < nt)
        track = &song.tracks[(size_t) trackIndex];
    else if (trackIndex >= nt && trackIndex < nt + nr)
        track = &song.returns[(size_t) (trackIndex - nt)];
    else if (trackIndex == nt + nr)
        track = &song.main;
    if (graph == nullptr || track == nullptr || (size_t) trackIndex >= graph->nodes.size())
        return;

    if (lastSong_)
        if (auto* savedTrack = model::trackAt(*lastSong_, trackIndex))
            *savedTrack = *track;

    auto& node = graph->nodes[(size_t) trackIndex];
    auto& controls = (*graph->controls)[(size_t) node.controlIndex];
    controls.inputRoute.store(model::packInput(model::parseInput(*track)), std::memory_order_relaxed);
    controls.monitoring.store(track->monitoring, std::memory_order_relaxed);
    auto& swap = *node.clipSwap;
    // Coalescing a lane edit with an unpublished main edit must preserve that main edit.
    auto* previous = swap.pending.exchange(nullptr, std::memory_order_acq_rel);
    if (previous && ! previous->takesOnly) takesOnly = false;
    std::vector<SlotShift> shifts;
    bool seamless = shift != nullptr;
    if (previous)
    {
        shifts = std::move(previous->shifts);
        seamless &= previous->seamless;
    }
    if (shift) shifts.push_back(*shift);
    delete previous;
    delete swap.retired.exchange(nullptr, std::memory_order_acq_rel);
    std::vector<std::string> log;
    auto set = buildClipSet(*track, node, song, samples_, log, takesOnly);
    if (! takesOnly) node.sessionAvailability = set->hasSessionClip;
    set->shifts = std::move(shifts);
    set->seamless = seamless;
    delete swap.pending.exchange(set.release(), std::memory_order_acq_rel);

}

void AudioEngine::applyClipEnvelopes(TrackNode& node, TrackControls& c, double beat)
{
    auto handle = [&](ClipEnvelopeBinding& b) {
        const PreparedClip* clip = nullptr;
        double timeInClip = 0.0;
        if (b.session)
        {
            if (node.auditionLane < 0 && c.playingSlot.load(std::memory_order_relaxed) == b.clipIndex && (size_t) b.clipIndex < node.sessionClips.size())
            {
                clip = &node.sessionClips[(size_t) b.clipIndex];
                timeInClip = c.sessionElapsed.load(std::memory_order_relaxed);
            }
        }
        else if ((node.auditionLane >= 0 || c.arrangementOn.load(std::memory_order_relaxed)) && (size_t) b.clipIndex < audibleArrangement(node).size())
        {
            const auto& candidate = audibleArrangement(node)[(size_t) b.clipIndex];
            if (beat >= candidate.currentStart && beat < candidate.currentEnd)
            {
                clip = &candidate;
                timeInClip = beat - candidate.currentStart;
            }
        }

        if (clip != nullptr)
        {
            // Envelope time is in the clip's content (loop region) beats.
            const double content = model::clipContentPosition(timeInClip, 0.0, clip->loop.loopStart, clip->loop.loopEnd,
                                                              clip->loop.startRelative, clip->loop.enabled);
            applyBindingValue(b.target, c, b.target.lane.valueAt(content));
            b.active = true;
        }
        else if (b.active)
        {
            applyBindingValue(b.target, c, b.baseValue); // the clip stopped: the parameter goes back
            b.active = false;
        }
    };
    // Returning to main restores targets that were driven only by the auditioned take.
    auto* take = const_cast<PreparedTakeLane*>(auditionedTake(node));
    for (auto& b : node.clipEnvelopes)
        if (! take) handle(b);
        else if (b.active) { applyBindingValue(b.target, c, b.baseValue); b.active = false; }
    for (auto& lane : node.takes) for (auto& b : lane.envelopes)
        if (&lane == take) handle(b);
        else if (b.active) { applyBindingValue(b.target, c, b.baseValue); b.active = false; }
    for (auto& b : node.sessionEnvelopes)
        handle(b);
}

void AudioEngine::copyTap(juce::AudioBuffer<float>& tap, const juce::AudioBuffer<float>& src, int n)
{
    for (int ch = 0; ch < 2; ++ch)
        tap.copyFrom(ch, 0, src, ch, 0, n);
}

// Points every sidechain-capable device of `node` at the tapped audio of the track it listens to.
void AudioEngine::feedSidechains(EngineGraph& g, TrackNode& node, int numSamples)
{
    for (const auto& link : node.sidechains)
    {
        const auto& source = g.nodes[(size_t) link.sourceNode];
        const auto* tap = source.needTap[(size_t) link.tap] ? &source.tap[(size_t) link.tap] : nullptr;
        link.device->setSidechain(tap, link.device->sidechainGainLevel());
        // PLG-22: what arrives, for the Sidechain panel's meter and the devices' displays.
        if (tap != nullptr && tap->getNumSamples() >= numSamples && numSamples > 0)
            link.device->noteSidechainPeak(tap->getMagnitude(0, numSamples) * link.device->sidechainGainLevel());
    }
}

void AudioEngine::processNode(TrackNode& node, const TrackControls& ctl, int n, const devices::HostInfo& host, MasterTap* tap)
{
    // The node buffer is allocated for the largest block; devices must only see (and process) the
    // `n` samples of this callback. Handing them the whole buffer made every device run its filters
    // over uninitialised samples whenever the audio device used a smaller buffer than that.
    juce::AudioBuffer<float> view(node.buffer.getArrayOfWritePointers(), 2, n);
    if (tap && ! tap->first) tap->capture(view, n);
    const auto process = [&](devices::DeviceProcessor* d) {
        if (tap && d == tap->first) tap->capture(view, n);
        d->setHostInfo(host);
        const float inMag = debugCheckDevices ? std::max(view.getMagnitude(0, 0, n), view.getMagnitude(1, 0, n)) : 0.0f;
        d->process(view, node.midi);
        d->outputMeter.measure(view, n); // UI-55 chain meter after this device
        if (debugCheckDevices) // diagnostics only: not for production use on the audio thread
        {
            const float m = std::max(view.getMagnitude(0, 0, n), view.getMagnitude(1, 0, n));
            if (! std::isfinite(m) || m > 50.0f)
            {
                if (onBadAudio)
                    onBadAudio(node.name, d->name(), inMag, m);
                view.clear();
            }
        }
    };
    if (tap && offlineMaster_)
        for (auto* d : offlineMaster_->processors) process(d);
    else
        for (auto& d : node.devices) process(d.get());

    if (offlinePreMixer_ && offlineStemSlot_)
    {
        const int slot = (*offlineStemSlot_)[(size_t) node.controlIndex];
        if (slot >= 0) copyTap(offlineStemBuffers_[(size_t) slot], node.buffer, n);
    }
    if (node.needTap[1]) // sidechain tap: post-FX, before the mixer
        copyTap(node.tap[1], node.buffer, n);

    if (tap && offlineMaster_ && offlineMaster_->preFader) return;

    // Pan: balance-style law, the far channel is attenuated and the near one stays at unity
    // (matches Live for stereo tracks; TODO(ENG-4b): confirm against Live-rendered audio).
    // The gain ramps linearly across the block so fader/pan moves and automation don't zipper.
    const auto gains = panGains(ctl.volume.load(std::memory_order_relaxed), ctl.pan.load(std::memory_order_relaxed));
    const float gainL = gains.left, gainR = gains.right;
    if (node.lastGainL < 0.0f)
        node.lastGainL = gainL, node.lastGainR = gainR;
    node.buffer.applyGainRamp(0, 0, n, node.lastGainL, gainL);
    node.buffer.applyGainRamp(1, 0, n, node.lastGainR, gainR);
    if (tap)
    {
        tap->before.applyGainRamp(0, 0, n, node.lastGainL, gainL);
        tap->before.applyGainRamp(1, 0, n, node.lastGainR, gainR);
    }
    node.lastGainL = gainL;
    node.lastGainR = gainR;
}

// ============================================================================ render jobs (ENG-14e)

struct AudioEngine::BlockContext
{
    AudioEngine* engine = nullptr;
    EngineGraph* graph = nullptr;
    ControlBank* controls = nullptr;
    const BlockSegment* segs = nullptr;
    int numSegs = 0;
    Transport::BlockStart bs{};
    double tempo = 120.0;
    devices::HostInfo host{};
    bool anySolo = false, releaseAll = false, automate = false;
    const float* const* inputs = nullptr;
    int numInputs = 0, numSamples = 0;
};

void AudioEngine::runJob(void* context, int job)
{
    const auto& b = *static_cast<const BlockContext*>(context);
    const auto& entry = b.graph->schedule.jobs[(size_t) job];
    auto& node = b.graph->nodes[(size_t) entry.node];
    const auto start = juce::Time::getHighResolutionTicks();
    if (entry.isReturn) b.engine->renderReturnJob(b, job);
    else b.engine->renderTrackJob(b, job);
    node.blockTicks = juce::Time::getHighResolutionTicks() - start;
}

// Arrangement automation and clip envelopes of one node, evaluated once per block at the block start (ENG-11).
void AudioEngine::automate(const BlockContext& b, TrackNode& node)
{
    auto& controls = (*b.controls)[(size_t) node.controlIndex];
    // Only hand edits made while playing override a lane: after a stop (or a locate while stopped) the next start rewrites everything.
    if (! b.bs.playing)
        controls.automationWrote.reset();
    if (! b.automate)
        return;
    if (! node.automation.empty())
    {
        applyAutomation(node.automation, controls, b.bs.position);
        if (! b.bs.playing)
            controls.automationWrote.reset();
    }
    if (! node.clipEnvelopes.empty() || ! node.sessionEnvelopes.empty() || ! node.takes.empty())
        applyClipEnvelopes(node, controls, b.bs.position);
}

// `source`'s output (delay compensated) into its parent group or Main. Called by the job that owns `target`, sources in the
// serial order, so every bus sums its inputs in the same order on any number of threads.
void AudioEngine::emitOutput(const BlockContext& b, TrackNode& source, juce::AudioBuffer<float>& target, int nodeIndex)
{
    const int n = b.numSamples;
    const int stemSlot = offlineStemSlot_ != nullptr ? (*offlineStemSlot_)[(size_t) nodeIndex] : -1;
    if (stemSlot >= 0 && ! offlinePreMixer_)
    {
        auto& stem = offlineStemBuffers_[(size_t) stemSlot]; // the delayed signal is captured, then added to the parent as usual
        stem.clear(0, n);
        if (source.blockEmitStem)
        {
            source.outDelay.addDelayed(source.buffer, stem, n, 1.0f);
            for (int ch = 0; ch < 2; ++ch)
                target.addFrom(ch, 0, stem, ch, 0, n);
        }
        else
            source.outDelay.pushSilence(n);
    }
    else if (source.blockEmit)
        source.outDelay.addDelayed(source.buffer, target, n, 1.0f);
    else
        source.outDelay.pushSilence(n);
}

// `source`'s post-fader send `r` into that return's buffer (called by the return's job, tracks in the serial order).
void AudioEngine::emitSend(const BlockContext& b, TrackNode& source, size_t r, juce::AudioBuffer<float>& target)
{
    const auto& c = (*b.controls)[(size_t) source.controlIndex];
    if (r >= c.sends.size() || r >= source.sendDelays.size()) return;
    const float amount = c.sends[r].load(std::memory_order_relaxed);
    if (! source.blockAudible || amount <= 0.000317f) // Live's -inf (-70 dB)
        source.sendDelays[r].pushSilence(b.numSamples); // keep the delay line in step
    else
        source.sendDelays[r].addDelayed(source.buffer, target, b.numSamples, amount);
}

void AudioEngine::renderTrackJob(const BlockContext& b, int job)
{
    auto& g = *b.graph;
    auto& ctl = *b.controls;
    const auto& entry = g.schedule.jobs[(size_t) job];
    const int idx = entry.node;
    auto& node = g.nodes[(size_t) idx];
    auto& c = ctl[(size_t) node.controlIndex];
    const auto& bs = b.bs;
    const auto* segs = b.segs;
    const int numSegs = b.numSegs, numSamples = b.numSamples;
    const bool releaseAll = b.releaseAll;

    for (const int child : entry.sources) // a group's children, already rendered, in the serial order
        emitOutput(b, g.nodes[(size_t) child], node.buffer, child);

    node.midiControllerOverflow = false;
    if (bs.playing && ! node.midiWasPlaying) node.refreshMidiControllers = true;
    node.midiWasPlaying = bs.playing;
    automate(b, node);
    if (node.clipsEdited)
    {
        const int scene = c.playingSlot.load(std::memory_order_relaxed);
        const PreparedClip* replacement = scene >= 0 && (size_t) scene < node.sessionClips.size() && node.hasSessionClip[(size_t) scene]
                                          ? &node.sessionClips[(size_t) scene] : nullptr;
        if (recorder_.commitOverdub(node.controlIndex, scene, replacement, node.sessionElapsed, node.midi) && ! releaseAll)
        {
            node.clipsEdited = false; node.inputMonitored = false; node.refreshMidiControllers = true;
        }
    }
    if (releaseAll || node.clipsEdited)
    {
        node.clipsEdited = false; node.refreshMidiControllers = true;
        releaseMidiControllers(node.midi, 0);
        for (int channel = 1; channel <= 16; ++channel) node.midi.addEvent(juce::MidiMessage::allNotesOff(channel), 0);
        node.audioState.reset();
    }
    if (! recorder_.audioCapturesTrack(idx) && c.playingSlot.load(std::memory_order_relaxed) < 0 && c.queuedSlot.load(std::memory_order_relaxed) < 0) for (int i = 1; i < numSegs; ++i)
    {
        for (int channel = 1; channel <= 16; ++channel) node.midi.addEvent(juce::MidiMessage::allNotesOff(channel), segs[i].sampleOffset);
        releaseMidiControllers(node.midi, segs[i].sampleOffset);
        node.refreshMidiControllers = true;
    }

    const uint64_t route = c.inputRoute.load(std::memory_order_relaxed);
    const auto kind = model::inputKind(route);
    const bool recording = recorder_.audioCapturesTrack(idx);
    if (kind == model::InputKind::Midi && node.kind == model::TrackKind::Midi)
        inputMidiBlock_.addTo(node.inputMidi, model::inputMidiPort(route), model::inputChannel(route));
    if (bs.playing && c.arrangementOn.load(std::memory_order_relaxed) && c.monitoring.load(std::memory_order_relaxed) != 0)
        for (int i = 0; i < numSegs; ++i)
            if (! renderMidiControllers(node.midiControllers, segs[i], node.midi, node.refreshMidiControllers || i > 0)) node.midiControllerOverflow = true;
    auto trackHost = b.host;
    renderTrackClips(node, c, segs, numSegs, b.tempo, bs, numSamples, trackHost,
                     recording ? recorder_.rangesForTrack(idx) : nullptr);
    if (kind == model::InputKind::Midi && node.kind == model::TrackKind::Midi)
    {
        for (const auto event : node.inputMidi)
            if (event.samplePosition >= 0 && event.samplePosition < numSamples && node.inputMonitorMask[(size_t) event.samplePosition])
                node.midi.addEvent(event.data, event.numBytes, event.samplePosition);
    }
    if (node.kind == model::TrackKind::Midi)
    {
        const int pitch = c.previewPitch.load(std::memory_order_relaxed);
        if (pitch != node.previewPitch || (releaseAll && pitch >= 0))
        {
            if (node.previewPitch >= 0) node.midi.addEvent(juce::MidiMessage::noteOff(1, node.previewPitch), 0);
            if (pitch >= 0 && pitch <= 127) node.midi.addEvent(juce::MidiMessage::noteOn(1, pitch, (juce::uint8) 100), 0);
            node.previewPitch = pitch;
        }
    }
    if (node.midiControllerOverflow)
    {
        for (int channel = 1; channel <= 16; ++channel) node.midi.addEvent(juce::MidiMessage::allNotesOff(channel), numSamples - 1);
        releaseMidiControllers(node.midi, numSamples - 1);
        node.refreshMidiControllers = true;
        c.midiControllerOverflow.store(true, std::memory_order_relaxed);
    }
    if (node.kind == model::TrackKind::Audio && b.inputs
        && (kind == model::InputKind::AudioMono || kind == model::InputKind::AudioStereo))
        for (int ch = 0; ch < 2; ++ch)
        {
            const int channel = model::inputChannel(route) + (kind == model::InputKind::AudioMono ? 0 : ch);
            if (channel < b.numInputs && b.inputs[channel])
                for (int sample = 0; sample < numSamples; ++sample)
                    if (node.inputMonitorMask[(size_t) sample]) node.buffer.addSample(ch, sample, b.inputs[channel][sample]);
        }

    feedSidechains(g, node, numSamples);
    if (node.needTap[0])
        copyTap(node.tap[0], node.buffer, numSamples);
    if (! node.midi.isEmpty()) c.midiActivity.fetch_add(1, std::memory_order_relaxed);
    processNode(node, c, numSamples, trackHost); // devices, then post-FX tap, then volume / pan
    if (node.needTap[2])
        copyTap(node.tap[2], node.buffer, numSamples);
    if (node.trackDelaySamples > 0)
    {
        juce::AudioBuffer<float> view(node.buffer.getArrayOfWritePointers(), 2, numSamples);
        node.trackDelay.processInPlace(view, numSamples);
    }

    // The meter keeps measuring a muted track; the UI draws it grey while the mix leaves the track out (Live).
    c.peakL.store(node.buffer.getMagnitude(0, 0, numSamples), std::memory_order_relaxed);
    c.peakR.store(node.buffer.getMagnitude(1, 0, numSamples), std::memory_order_relaxed);

    // Decided here, as the serial render did: a group's own automation (its activator) has not run yet this block.
    node.blockAudible = isTrackAudible(g, ctl, node, b.anySolo);
    node.blockEmitStem = node.blockAudible && node.outputEnabled;
    if (b.bs.playing && node.blockEmitStem && ! offline_)
        c.bandMeter.push(node.buffer.getReadPointer(0), node.buffer.getReadPointer(1), numSamples, sampleRate_);
    node.blockEmit = (node.blockAudible || feedsParentWhileSilenced(g, ctl, node, b.anySolo)) && node.outputEnabled;
    if (entry.lateParent >= 0) // a routing loop (always rendered serially): the group already ran, add to it as before
        emitOutput(b, node, g.nodes[(size_t) entry.lateParent].buffer, idx);
}

void AudioEngine::renderReturnJob(const BlockContext& b, int job)
{
    auto& g = *b.graph;
    const auto& entry = g.schedule.jobs[(size_t) job];
    auto& node = g.nodes[(size_t) entry.node];
    auto& c = (*b.controls)[(size_t) node.controlIndex];
    for (const int source : entry.sources) // every track's send to this return, in the serial order
        emitSend(b, g.nodes[(size_t) source], (size_t) entry.returnIndex, node.buffer);
    automate(b, node);
    processNode(node, c, b.numSamples, b.host);
    c.peakL.store(node.buffer.getMagnitude(0, 0, b.numSamples), std::memory_order_relaxed);
    c.peakR.store(node.buffer.getMagnitude(1, 0, b.numSamples), std::memory_order_relaxed);
    const bool returnOn = c.active.load(std::memory_order_relaxed) || c.solo.load(std::memory_order_relaxed); // solo wins, as on tracks
    node.blockAudible = node.blockEmit = node.blockEmitStem = returnOn;
}

void AudioEngine::renderMain(const BlockContext& b)
{
    auto& g = *b.graph;
    auto& main = g.nodes[(size_t) g.mainNode];
    const auto start = juce::Time::getHighResolutionTicks();
    for (const int source : g.schedule.mainSources) // top-level tracks, then the returns: the serial order
        emitOutput(b, g.nodes[(size_t) source], main.buffer, source);
    for (const auto& job : g.schedule.jobs)
        if (job.isReturn)
            emitOutput(b, g.nodes[(size_t) job.node], main.buffer, job.node);
    auto& mc = (*b.controls)[(size_t) main.controlIndex];
    automate(b, main);
    auto* tap = offlineMaster_ ? &offlineMaster_->tap : ! offline_ && monitor_.enabled() ? &g.mastering : nullptr;
    if (tap && b.releaseAll) tap->delay.reset();
    processNode(main, mc, b.numSamples, b.host, tap);
    mc.peakL.store(main.buffer.getMagnitude(0, 0, b.numSamples), std::memory_order_relaxed);
    mc.peakR.store(main.buffer.getMagnitude(1, 0, b.numSamples), std::memory_order_relaxed);
    main.blockTicks = juce::Time::getHighResolutionTicks() - start;
}

// Audio thread, end of a block: per-track cost for the CPU meter details (UI-82) and the work the next block's
// serial/parallel choice looks at; engine load only for real-time blocks (an offline render is not paced).
void AudioEngine::publishLoad(EngineGraph& g, int64_t blockTicks, int numSamples, int threads, bool parallel)
{
    const double blockMicros = 1.0e6 * numSamples / sampleRate_;
    const double alpha = std::clamp(blockMicros / 300000.0, 0.001, 1.0); // ~0.3 s
    auto& ctl = *g.controls;
    double work = 0;
    for (auto& node : g.nodes)
    {
        const double micros = (double) node.blockTicks / ticksPerMicro_;
        work += micros;
        node.cpuAverageMicros += alpha * (micros - node.cpuAverageMicros);
        ctl[(size_t) node.controlIndex].cpuMicros.store((float) node.cpuAverageMicros, std::memory_order_relaxed);
    }
    // Rises at once (the next heavy block already gets the helpers), falls slowly.
    workAverageMicros_ = work > workAverageMicros_ ? work : workAverageMicros_ + 0.02 * (work - workAverageMicros_);
    if (offline_) return;

    if (resetLoad_.exchange(false, std::memory_order_acq_rel))
    {
        loadPeak_.store(0, std::memory_order_relaxed);
        overruns_.store(0, std::memory_order_relaxed);
        loadBlocks_.store(0, std::memory_order_relaxed);
    }
    const auto load = (float) ((double) blockTicks / ticksPerMicro_ / blockMicros);
    loadCurrent_.store(load, std::memory_order_relaxed);
    if (load > loadRecent_.load(std::memory_order_relaxed)) loadRecent_.store(load, std::memory_order_relaxed);
    const float average = loadAverage_.load(std::memory_order_relaxed);
    loadAverage_.store(average + (float) std::clamp(blockMicros / 1.0e6, 0.001, 1.0) * (load - average), std::memory_order_relaxed);
    if (load > loadPeak_.load(std::memory_order_relaxed)) loadPeak_.store(load, std::memory_order_relaxed);
    if (load > 1.0f) overruns_.fetch_add(1, std::memory_order_relaxed);
    loadBlocks_.fetch_add(1, std::memory_order_relaxed);
    bufferMicros_.store((float) blockMicros, std::memory_order_relaxed);
    threadsUsed_.store(threads, std::memory_order_relaxed);
    parallelUsed_.store(parallel, std::memory_order_relaxed);
}

AudioEngine::LoadStats AudioEngine::loadStats() const
{
    LoadStats s;
    const float recent = loadRecent_.exchange(0, std::memory_order_relaxed); // highest block since the last call
    s.current = recent > 0 ? recent : loadCurrent_.load(std::memory_order_relaxed);
    s.average = loadAverage_.load(std::memory_order_relaxed);
    s.peak = loadPeak_.load(std::memory_order_relaxed);
    s.overruns = overruns_.load(std::memory_order_relaxed);
    s.blocks = loadBlocks_.load(std::memory_order_relaxed);
    s.bufferMicros = bufferMicros_.load(std::memory_order_relaxed);
    s.threads = threadsUsed_.load(std::memory_order_relaxed);
    s.workers = workers_.count();
    s.multiCore = multiCore_.load(std::memory_order_relaxed);
    s.parallel = parallelUsed_.load(std::memory_order_relaxed);
    s.workgroup = workers_.joinedWorkgroup();
    return s;
}

void AudioEngine::startWorkers(const juce::AudioWorkgroup& workgroup)
{
    const int wanted = ! multiCore_.load() ? 0 : threadsOverride_ > 0 ? threadsOverride_ - 1 : EngineWorkers::defaultCount();
    auto& cfg = workerConfig_;
    if (wanted == cfg.count && juce::approximatelyEqual(cfg.sampleRate, sampleRate_) && cfg.blockSize == blockSize_
        && workgroup == cfg.workgroup)
        return;
    workers_.start(wanted, sampleRate_, blockSize_, workgroup);
    cfg.count = wanted;
    cfg.sampleRate = sampleRate_;
    cfg.blockSize = blockSize_;
    cfg.workgroup = workgroup;
}

// Both only take effect at once when the helpers were already started (a graph or a device); otherwise at the first one.
void AudioEngine::setMultiCore(bool on)
{
    multiCore_.store(on);
    if (workerConfig_.count >= 0) startWorkers(workerConfig_.workgroup);
}

void AudioEngine::setEngineThreads(int threads)
{
    threadsOverride_ = std::max(0, threads);
    if (workerConfig_.count >= 0) startWorkers(workerConfig_.workgroup);
}

void AudioEngine::audioDeviceIOCallbackWithContext(const float* const* inputs, int numInputs, float* const* outputs, int numOutputs,
                                                   int numSamples, const juce::AudioIODeviceCallbackContext&)
{
    std::array<const float*, 64> physical{};
    for (int channel = 0; channel < std::min(64, numInputs); ++channel)
        if (const int index = inputPhysicalChannels_[(size_t) channel]; index >= 0 && inputs)
            physical[(size_t) index] = inputs[channel];
    renderBlock(outputs, numOutputs, numSamples, physical.data(), numPhysicalInputs_);
    reference_.render(outputs, numOutputs, numSamples, sampleRate_, transport_.isPlaying());
    dj_.render(outputs, numOutputs, numSamples, sampleRate_);
    audioCapture_.write(physical.data(), numPhysicalInputs_, numSamples); // live device input only, never offline renders
    voiceTap_.process(physical.data(), numPhysicalInputs_, outputs, numOutputs, numSamples, sampleRate_); // after Main: never exported
}

void AudioEngine::renderBlock(float* const* outputs, int numOutputs, int numSamples,
                              const float* const* inputs, int numInputs)
{
    if (numSamples <= 0) return;
    juce::ScopedNoDenormals noDenormals;
    const auto renderStart = juce::Time::getHighResolutionTicks();

    if (retired_.load(std::memory_order_acquire) == nullptr)
        if (auto* p = pending_.exchange(nullptr, std::memory_order_acq_rel))
        {
            retired_.store(current_, std::memory_order_release);
            current_ = p;
        }

    for (int ch = 0; ch < numOutputs; ++ch)
        if (outputs[ch] != nullptr)
            juce::FloatVectorOperations::clear(outputs[ch], numSamples);

    liveMidi_.clear();
    midi_.popForAudio(liveMidi_, numSamples, sampleRate_, &inputMidiBlock_);

    auto* g = current_;
    if (g == nullptr || numSamples > g->nodes.front().buffer.getNumSamples())
    {
        renderPreview(outputs, numOutputs, numSamples);
        return;
    } // graph not ready or prepared for a smaller block (rebuild is pending)

    recorder_.beginBlock();
    auto& ctl = *g->controls;
    for (auto& node : g->nodes)
        applyPendingClips(node, ctl[(size_t) node.controlIndex]);

    const auto bs = transport_.beginBlock(numSamples, sampleRate_ * 60.0 / transport_.tempo());
    if (bs.justStopped) recorder_.requestStop();
    // Tempo automation (main track) is evaluated at the block start.
    if (bs.playing || bs.jumped)
    {
        const auto& mainTrack = g->nodes[(size_t) g->mainNode];
        for (const auto& b : mainTrack.automation)
            if (b.kind == AutomationBinding::Kind::Tempo)
                applyTempoAutomation(b, ctl[(size_t) mainTrack.controlIndex], transport_, bs.position);
    }
    const double tempo = transport_.tempo();
    const double samplesPerBeat = sampleRate_ * 60.0 / tempo;
    devices::HostInfo host{tempo, bs.position, bs.playing, sampleRate_};
    host.timeSigNumerator = transport_.timeSigNumerator(); host.timeSigDenominator = transport_.timeSigDenominator();
    host.looping = transport_.loopEnabled();
    host.loopStart = transport_.loopStart(); host.loopEnd = transport_.loopStart() + transport_.loopLength();

    // ---- split the block at the loop end
    constexpr int maxSegments = RecordingManager::maxSegments; // bounded even for pathological sub-sample loop regions (ENG-14)
    BlockSegment segs[maxSegments];
    bool wraps[maxSegments]{};
    int numSegs = 0;
    double endPos = bs.position;
    if (bs.playing)
    {
        const double loopStart = transport_.loopStart();
        const double loopEnd = loopStart + transport_.loopLength();
        const bool looping = transport_.loopEnabled() && bs.position <= loopEnd + 1e-9;
        int offset = bs.playOffset;
        double beat = bs.position;
        // The previous block ended on a wrap: its lead belongs to this block's first segment.
        const bool resumes = ! (bs.position < wrapLeadAt_) && ! (wrapLeadAt_ < bs.position); // exact: our own advanceTo()
        double lead = ! bs.jumped && resumes ? wrapLead_ : 0.0;
        if (looping && beat >= loopEnd - 1e-9) { beat = loopStart; lead = 0; }
        while (offset < numSamples && numSegs < maxSegments)
        {
            int count = numSamples - offset;
            if (looping)
                count = (int) std::ceil(std::clamp((loopEnd - beat) * samplesPerBeat - 1e-8, 1.0, (double) count));
            segs[numSegs] = {offset, count, beat, samplesPerBeat, lead};
            lead = 0;
            offset += count; beat += count / samplesPerBeat;
            if (looping && beat >= loopEnd - 1e-9)
            {
                wraps[numSegs] = true;
                const double span = transport_.loopLength();
                double phase = std::fmod(std::max(0.0, beat - loopEnd), span);
                if (phase < 1e-9 || span - phase < 1e-9) phase = 0; // modulo can round an exact boundary to span
                beat = loopStart + phase;
                lead = phase; // the overshoot past the loop end: events in [loopStart, beat) go on the wrap sample
            }
            ++numSegs;
        }
        endPos = beat;
        wrapLead_ = lead; wrapLeadAt_ = endPos;
        if (offset < numSamples) { recorder_.requestStop(); transport_.stop(); } // capacity guard, no allocation/logging
    }

    if (! bs.playing) wrapLead_ = 0;
    recorder_.prepareBlock(segs, numSegs, bs.playing, bs.jumped);

    if (auto* clock = clockOut_.load(std::memory_order_relaxed))
    {
        const double blockStart = juce::Time::getMillisecondCounterHiRes() * 0.001;
        clock->transportBlock({bs.playing, bs.justStopped, bs.position}, blockStart + bs.playOffset / sampleRate_);
        if (bs.playing)
            for (int s = 0; s < numSegs; ++s)
                clock->clockSegment(segs[s].startBeats, segs[s].sampleOffset, segs[s].numSamples, samplesPerBeat,
                                    sampleRate_, blockStart);
    }

    bool anySolo = false;
    for (size_t i = 0; i < ctl.size(); ++i)
        anySolo |= ctl[i].solo.load(std::memory_order_relaxed);

    for (auto& node : g->nodes)
    {
        node.buffer.clear(0, numSamples);
        node.midi.clear();
        node.inputMidi.clear();
    }

    recorder_.beginPreviewBlock(*g);
    auto& main = g->nodes[(size_t) g->mainNode];

    // ---- tracks (children before their groups), then returns: jobs of g->schedule on one or several threads (ENG-14e)
    BlockContext block;
    block.engine = this;
    block.graph = g;
    block.controls = &ctl;
    block.segs = segs;
    block.numSegs = numSegs;
    block.bs = bs;
    block.tempo = tempo;
    block.host = host;
    block.anySolo = anySolo;
    block.releaseAll = bs.justStopped || bs.jumped;
    block.automate = bs.playing || bs.jumped; // automation overwrites the controls while playing and right after a locate (ENG-11)
    block.inputs = inputs;
    block.numInputs = numInputs;
    block.numSamples = numSamples;

    auto& schedule = g->schedule;
    const int numJobs = (int) schedule.jobs.size();
    int helpers = 0;
    if (! offlineJobs_ && multiCore_.load(std::memory_order_relaxed) && workers_.count() > 0 && schedule.parallelSafe && schedule.width >= 2
        && ! debugCheckDevices && ! recorder_.hasPreviewBank())
    {
        // Waking helpers costs a few microseconds: light blocks stay on this thread (the output is the same either way).
        double threshold = parallelThresholdMicros_.load(std::memory_order_relaxed);
        if (threshold < 0) threshold = std::min(250.0, 0.1e6 * numSamples / sampleRate_);
        if (threshold <= 0 || workAverageMicros_ > threshold) parallelNow_ = true;
        else if (workAverageMicros_ < 0.5 * threshold) parallelNow_ = false;
        // Automatic: about one helper per 0.4 ms of work, so a light block does not wake twelve realtime threads.
        const bool automatic = parallelThresholdMicros_.load(std::memory_order_relaxed) < 0;
        const int byWork = automatic ? std::max(1, (int) (workAverageMicros_ / 400.0)) : workers_.count();
        if (parallelNow_) helpers = std::min({workers_.count(), schedule.width - 1, byWork});
    }
    int threads = 1;
    if (offlineJobs_)
    {
        for (int j : *offlineJobs_) runJob(&block, j);
        // The requested pre-mixer buffers have been captured. Neither Main
        // nor the live preview, metronome or recorder feed this bounce.
        if (bs.playing) transport_.advanceTo(endPos);
        return;
    }
    if (helpers > 0)
    {
        recorder_.freezePreviewBanks(); // no overdub preview bank exchange from a track's job
        threads = workers_.run(schedule, &AudioEngine::runJob, &block, helpers);
    }
    else
        for (int j = 0; j < numJobs; ++j) runJob(&block, j);

    // ---- main
    renderMain(block);

    // Internal resampling needs the completed Main signal; external recording remains pre-FX/pre-mixer.
    if (numSegs == 0) recorder_.capture(inputs, numInputs, liveMidi_, bs.position, samplesPerBeat, numSamples,
                                      bs.playing && bs.countInSamples == 0, bs.jumped, false, g);
    else for (int i = 0; i < numSegs; ++i)
        recorder_.capture(inputs, numInputs, liveMidi_, segs[i].startBeats, samplesPerBeat, segs[i].numSamples,
                          bs.playing, i == 0 && bs.jumped, wraps[i], g, segs[i].sampleOffset);

    for (int ch = 0; ch < juce::jmin(2, numOutputs); ++ch)
        if (outputs[ch] != nullptr)
            juce::FloatVectorOperations::copy(outputs[ch], main.buffer.getReadPointer(ch), numSamples);
    if (! offline_ && monitor_.enabled())
    {
        const auto& before = g->mastering.before;
        monitor_.push(main.buffer.getReadPointer(0), main.buffer.getReadPointer(1), numSamples,
                      before.getReadPointer(0), before.getReadPointer(1));
        monitor_.comparison.render(outputs, numOutputs, before, numSamples, sampleRate_);
    }
    else if (! offline_) monitor_.comparison.reset();

    // Metronome: after the main bus, only while the transport runs.
    if ((bs.countInSamples > 0 || (bs.playing && transport_.metronomeOn())) && numOutputs >= 2 && outputs[0] != nullptr && outputs[1] != nullptr)
    {
        const int num = transport_.timeSigNumerator(), den = transport_.timeSigDenominator();
        BlockSegment clicks[maxSegments + 1];
        int count = 0;
        if (bs.countInSamples > 0) clicks[count++] = {0, bs.countInSamples, bs.countInStart, samplesPerBeat};
        if (transport_.metronomeOn()) for (int i = 0; i < numSegs; ++i) clicks[count++] = segs[i];
        metronome_.render(clicks, count, num * 4.0 / std::max(1, den), numSamples,
                          outputs[0], outputs[1], 4.0 / std::max(1, den));
    }

    {
        const int num = transport_.timeSigNumerator(), den = transport_.timeSigDenominator();
        const PreviewSync previewSync{tempo, bs.position, num * 4.0 / std::max(1, den), bs.playing}; // SPL-4: next-bar start
        renderPreview(outputs, numOutputs, numSamples, &previewSync);
    }
    if (bs.playing)
        transport_.advanceTo(endPos);
    publishLoad(*g, juce::Time::getHighResolutionTicks() - renderStart, numSamples, threads, helpers > 0);
}

// ============================================================================ offline render (Export)

bool AudioEngine::beginOffline()
{
    if (offline_ || latest_ == nullptr)
        return false;
    offline_ = true;
    offlineSaved_.deviceWasRunning = deviceManager_.getCurrentAudioDevice() != nullptr;
    if (offlineSaved_.deviceWasRunning)
        deviceManager_.removeAudioCallback(this); // waits for a running callback to finish
    if (auto* pending = pending_.exchange(nullptr))
    {
        delete current_;
        current_ = pending;
    }
    offlineNodes_.clear();
    if (current_)
        for (const auto& node : current_->nodes)
        {
            const auto& control = (*current_->controls)[(size_t) node.controlIndex];
            OfflineNodeState state;
            state.volume = control.volume.load(); state.pan = control.pan.load();
            state.active = control.active.load(); state.solo = control.solo.load();
            for (size_t send = 0; send < state.sends.size(); ++send) state.sends[send] = control.sends[send].load();
            for (const auto& device : node.devices)
            {
                std::vector<float> values;
                for (int i = 0; i < (int) device->parameters().size(); ++i) values.push_back(device->getParameter(i));
                state.parameters.push_back(std::move(values));
                state.bypass.push_back(device->isBypassed());
            }
            offlineNodes_.push_back(std::move(state));
        }
    offlineSaved_.position = transport_.positionBeats();
    offlineSaved_.tempo = transport_.tempo();
    offlineSaved_.loopOn = transport_.loopEnabled();
    offlineSaved_.loopStart = transport_.loopStart();
    offlineSaved_.loopLength = transport_.loopLength();
    offlineSaved_.metronome = transport_.metronomeOn();
    transport_.setLoopEnabled(false);
    transport_.setMetronome(false);
    // Consume a pending Stop / seek now, or the first rendered block would swallow the Play request.
    transport_.stopNow();
    std::array<float, 16> l{}, r{};
    float* out[2] = {l.data(), r.data()};
    renderBlock(out, 2, (int) l.size());
    return true;
}

void AudioEngine::endOffline()
{
    if (! offline_)
        return;
    offlineStemSlot_ = nullptr;
    offlineStemBuffers_.clear();
    transport_.stopNow();
    transport_.seekNow(offlineSaved_.position);
    transport_.setTempo(offlineSaved_.tempo);
    transport_.setLoop(offlineSaved_.loopOn, offlineSaved_.loopStart, offlineSaved_.loopLength);
    transport_.setMetronome(offlineSaved_.metronome);
    if (latest_ != nullptr)
        for (auto& node : latest_->nodes)
            node.audioState.reset();
    // A render evaluates automation; restore hand-set controls before the next model capture.
    if (current_)
        for (size_t index = 0; index < current_->nodes.size() && index < offlineNodes_.size(); ++index)
        {
            auto& node = current_->nodes[index]; auto& state = offlineNodes_[index];
            auto& control = (*current_->controls)[(size_t) node.controlIndex];
            control.volume.store(state.volume); control.pan.store(state.pan);
            control.active.store(state.active); control.solo.store(state.solo);
            for (size_t send = 0; send < state.sends.size(); ++send) control.sends[send].store(state.sends[send]);
            for (size_t device = 0; device < node.devices.size() && device < state.parameters.size(); ++device)
            {
                auto& processor = *node.devices[device];
                if (processor.isBypassed() != state.bypass[device]) processor.setBypassed(state.bypass[device]);
                for (size_t param = 0; param < state.parameters[device].size(); ++param)
                {
                    const auto saved = state.parameters[device][param];
                    if (! juce::exactlyEqual(processor.getParameter((int) param), saved))
                        processor.setParameter((int) param, saved);
                }
            }
        }
    offlineNodes_.clear();
    offline_ = false;
    if (offlineSaved_.deviceWasRunning)
        deviceManager_.addAudioCallback(this);
    else
    {
        // headless (tools, tests): consume the stop/seek like the next callback would
        std::array<float, 64> l{}, r{};
        float* out[2] = {l.data(), r.data()};
        renderBlock(out, 2, 64);
    }
}

namespace
{
// EXP-1b. Work backwards from the pre-mixer taps. A group needs its children,
// and an effect can read a sidechain anywhere in the graph. Keep the normal
// serial order even for feedback via a previous block's sidechain tap.
std::vector<int> bounceJobs(const EngineGraph& graph, const std::vector<int>& stems)
{
    if (! graph.schedule.parallelSafe) return {}; // late-parent routes need the full render
    const auto& jobs = graph.schedule.jobs;
    std::vector<int> byNode(graph.nodes.size(), -1), pending = stems, selected;
    std::vector<bool> needed(jobs.size());
    for (size_t i = 0; i < jobs.size(); ++i) byNode[(size_t) jobs[i].node] = (int) i;
    while (! pending.empty())
    {
        const int node = pending.back();
        pending.pop_back();
        if ((size_t) node >= byNode.size() || byNode[(size_t) node] < 0) return {}; // includes Main
        const auto job = (size_t) byNode[(size_t) node];
        if (needed[job]) continue;
        needed[job] = true;
        const auto& sources = jobs[job].sources;
        pending.insert(pending.end(), sources.begin(), sources.end());
        for (const auto& link : graph.nodes[(size_t) node].sidechains)
            pending.push_back(link.sourceNode);
    }
    for (size_t j = 0; j < jobs.size(); ++j)
        if (needed[j]) selected.push_back((int) j);
    return selected;
}
} // namespace

bool AudioEngine::renderOffline(double startBeat, const std::vector<int>& stemNodes,
                                const std::function<int(double, double, int)>& nextBlockSize,
                                const std::function<void(const OfflineBlock&)>& onBlock, bool preMixer, int sessionScene,
                                OfflineMasterRoute* route)
{
    if (! offline_ || current_ == nullptr || current_->nodes.empty() || ! std::isfinite(startBeat))
        return false;
    const auto jobs = preMixer && ! route ? bounceJobs(*current_, stemNodes) : std::vector<int>{};
    const juce::ScopedValueSetter<const std::vector<int>*> scopedJobs(offlineJobs_, jobs.empty() ? nullptr : &jobs);
    const juce::ScopedValueSetter<OfflineMasterRoute*> scopedRoute(offlineMaster_, route);
    const int maxBlock = std::min(blockSize_, current_->nodes.front().buffer.getNumSamples());

    if (maxBlock <= 0) return false;
    const juce::ScopedValueSetter<bool> scopedPreMixer(offlinePreMixer_, preMixer);
    offlineStemSlotStorage_.assign(current_->nodes.size(), -1);
    offlineStemBuffers_.clear();
    offlineStemBuffers_.reserve(stemNodes.size());
    std::vector<std::array<const float*, 2>> stemPointers;
    for (int node : stemNodes)
        if (node >= 0 && (size_t) node < current_->nodes.size() && offlineStemSlotStorage_[(size_t) node] < 0)
        {
            offlineStemSlotStorage_[(size_t) node] = (int) offlineStemBuffers_.size();
            offlineStemBuffers_.emplace_back(2, maxBlock);
            offlineStemBuffers_.back().clear();
        }
    stemPointers.resize(offlineStemBuffers_.size());
    for (size_t i = 0; i < offlineStemBuffers_.size(); ++i)
        stemPointers[i] = {offlineStemBuffers_[i].getReadPointer(0), offlineStemBuffers_[i].getReadPointer(1)};

    if (stemPointers.size() != stemNodes.size()) return false;
    // Each render starts from a deterministic stopped graph, including Session passes.
    const auto resetNode = [this](TrackNode& node) {
        node.audioState.reset(); node.outDelay.reset(); node.trackDelay.reset();
        for (auto& delay : node.sendDelays) delay.reset();
        for (auto& device : node.devices) device->reset();
        node.lastGainL = node.lastGainR = -1;
        (*current_->controls)[(size_t) node.controlIndex].generatorPlayback.store(true, std::memory_order_relaxed);
    };
    if (offlineJobs_)
    {
        for (int j : jobs) resetNode(current_->nodes[(size_t) current_->schedule.jobs[(size_t) j].node]);
    }
    else
        for (auto& node : current_->nodes) resetNode(node);
    // Session clips must not leak into the arrangement render.
    backToArrangement(*current_);

    transport_.seekNow(startBeat);
    // Offline owns the clock. Publish the starting beat before the exporter's first size/warp
    // query, while retaining the pending seek so renderBlock still resets notes and automation.
    transport_.advanceTo(startBeat);
    if (sessionScene >= 0)
        for (int node : stemNodes)
        {
            launchClip(*current_, transport_, node, sessionScene, 0.0);
            if (current_->nodes[(size_t) node].kind == model::TrackKind::Group)
                for (int child : current_->trackOrder)
                {
                    int parent = current_->nodes[(size_t) child].outputNode;
                    for (size_t depth = 0; parent >= 0 && depth < current_->nodes.size(); ++depth)
                    {
                        if (parent == node) { launchClip(*current_, transport_, child, sessionScene, 0.0); break; }
                        parent = current_->nodes[(size_t) parent].outputNode;
                    }
                }
        }
    transport_.playNow();
    const juce::ScopedValueSetter<const std::vector<int>*> scopedStems(offlineStemSlot_, &offlineStemSlotStorage_);

    std::vector<float> left((size_t) maxBlock), right((size_t) maxBlock);
    float* out[2] = {left.data(), right.data()};
    for (;;)
    {
        const double tempo = transport_.tempo();
        const double samplesPerBeat = sampleRate_ * 60.0 / tempo;
        const auto position = transport_.positionBeats();
        if (! std::isfinite(samplesPerBeat) || samplesPerBeat <= 0) return false;
        const int n = std::min(maxBlock, nextBlockSize(position, samplesPerBeat, maxBlock));
        if (n <= 0)
            break;
        renderBlock(out, 2, n);
        // A stray Stop, seek or loop must not render the same block forever
        // and fill the scratch disk. Never publish partial output on failure.
        const double next = transport_.positionBeats();
        if (! std::isfinite(next) || next <= position) return false;
        OfflineBlock block;
        block.numFrames = n;
        block.mainL = left.data();
        block.mainR = right.data();
        block.stems = &stemPointers;
        onBlock(block);
    }
    return true;
}

} // namespace sonora::engine
