#include "app/LocalAgent.h"
#include "agent/AgentProtocol.h"
#import <Foundation/Foundation.h>
#include <libproc.h>
#include <sys/socket.h>

namespace sonora::app
{
using control::object;
namespace
{
NSString* binary(NSString* name)
{
    auto* fm = NSFileManager.defaultManager;
    auto* paths = [NSMutableArray arrayWithArray:@[@"~/.local/bin", @"/opt/homebrew/bin", @"/usr/local/bin",
        @"~/.volta/bin", @"~/.npm-global/bin", @"/Applications/Codex.app/Contents/Resources",
        @"/Applications/ChatGPT.app/Contents/Resources/codex-cli/CodexCLI.app/Contents/MacOS",
        @"/Applications/ChatGPT.app/Contents/Resources"]];
    if (auto* path = NSProcessInfo.processInfo.environment[@"PATH"])
        [paths addObjectsFromArray:[path componentsSeparatedByString:@":"]];
    for (NSString* dir in paths)
    {
        auto* path = [dir.stringByExpandingTildeInPath stringByAppendingPathComponent:name];
        if (path.isAbsolutePath && [fm isExecutableFileAtPath:path]) return path;
    }
    return nil;
}
NSString* command(int agent) { return agent == 0 ? @"codex" : @"claude"; }
}
LocalAgent::Availability LocalAgent::detect(int agent)
{
    Availability result{binary(@"node") != nil, binary(command(agent)) != nil, false};
    // Process names only. Never inspect arguments, window titles or other conversations.
    pid_t pids[8192];
    const int count = proc_listallpids(pids, sizeof(pids));
    for (int i = 0; i < count && i < 8192; ++i)
    {
        char name[256]{};
        if (proc_name(pids[i], name, sizeof(name)) > 0 && juce::String::fromUTF8(name).equalsIgnoreCase(command(agent).UTF8String))
        { result.running = true; break; }
    }
    return result;
}
struct LocalAgent::State
{
    NSTask* task = [[NSTask alloc] init];
    NSFileHandle* handle = nil;
    dispatch_queue_t writer = dispatch_queue_create("com.sonora.agent.send", DISPATCH_QUEUE_SERIAL);
    std::function<void(const juce::var&)> event;
    std::atomic<bool> active{true};

    void post(const juce::var& data)
    {
        if (active && event) event(data);
    }
};
LocalAgent::LocalAgent() = default;
LocalAgent::~LocalAgent() { stop(); }
void LocalAgent::stop()
{
    if (! state_) return;
    auto state = std::move(state_);
    state->active = false;
    if (state->handle) shutdown(state->handle.fileDescriptor, SHUT_RDWR);
    if (state->task.running) [state->task terminate];
}
void LocalAgent::send(const juce::var& data)
{
    auto state = state_;
    const auto message = data;
    dispatch_async(state->writer, ^{
        const auto bytes = (juce::JSON::toString(message, true) + "\n").toStdString();
        size_t offset = 0;
        while (state->active && offset < bytes.size())
        {
            const auto n = ::write(state->handle.fileDescriptor, bytes.data() + offset, bytes.size() - offset);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            offset += static_cast<size_t>(n);
        }
    });
}
void LocalAgent::reply(int id, const juce::var& result)
{
    if (state_) send(object({{"id", id}, {"result", result}}));
}
void LocalAgent::start(int agent, const juce::String& session, const juce::String& prompt, const juce::var& context,
                       const juce::String& model, Callback event)
{
    launch(agent, object({{"prompt", prompt}, {"context", context}, {"session", session}, {"model", model},
                          {"tools", agent::tools()}}), std::move(event));
}
void LocalAgent::listModels(int agent, Callback event)
{
    launch(agent, object({{"discover", true}}), std::move(event));
}
void LocalAgent::launch(int agent, juce::var request, Callback event)
{
    stop();
    auto* node = binary(@"node");
    auto* cli = binary(command(agent));
#if defined(SONORA_PROBE_UI)
    if (auto* fixture = NSProcessInfo.processInfo.environment[@"SONORA_TEST_CLI"]) cli = fixture;
#endif
    auto* script = [NSBundle.mainBundle pathForResource:@"agent-router" ofType:@"mjs"];
    if (! script && [NSBundle.mainBundle.executablePath.lastPathComponent isEqualToString:@"control_probe"])
        script = [NSBundle.mainBundle.executablePath.stringByDeletingLastPathComponent stringByAppendingPathComponent:@"agent-router.mjs"];
    const auto fail = [&](const char* message) { event(object({{"type", "done"}, {"error", message}})); };
    if (! node || ! cli || ! script) return fail("Install Node.js and the selected CLI, then sign in from Terminal.");
    auto state = std::make_shared<State>();
    auto* task = state->task;
    task.executableURL = [NSURL fileURLWithPath:node];
    task.arguments = @[script];
    auto* work = [NSHomeDirectory() stringByAppendingPathComponent:@"Library/Application Support/Sonora/AgentWorkspace"];
    if (![NSFileManager.defaultManager createDirectoryAtPath:work withIntermediateDirectories:YES
        attributes:@{NSFilePosixPermissions:@0700} error:nil]) return fail("Cannot create the Sonora chat workspace.");
    task.currentDirectoryURL = [NSURL fileURLWithPath:work];
    NSMutableDictionary* env = [NSProcessInfo.processInfo.environment mutableCopy];
    env[@"PATH"] = [NSString stringWithFormat:@"%@:%@:%@", node.stringByDeletingLastPathComponent,
        cli.stringByDeletingLastPathComponent, env[@"PATH"] ? env[@"PATH"] : @"/usr/bin:/bin"];
    for (NSString* key in @[@"NODE_OPTIONS", @"NODE_PATH", @"CLAUDECODE", @"CODEX_THREAD_ID", @"CODEX_SANDBOX"])
        [env removeObjectForKey:key];
    task.environment = env;
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) != 0) return fail("Cannot open the local chat connection.");
    const int yes = 1;
    setsockopt(pair[0], SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
    state->handle = [[NSFileHandle alloc] initWithFileDescriptor:pair[0] closeOnDealloc:YES];
    auto* remote = [[NSFileHandle alloc] initWithFileDescriptor:pair[1] closeOnDealloc:YES];
    task.standardInput = remote;
    task.standardOutput = remote;
    task.standardError = NSFileHandle.fileHandleWithNullDevice;
    if (![task launchAndReturnError:nil]) return fail("Cannot launch the Sonora chat helper.");
    [remote closeFile];
    state->event = std::move(event);
    state_ = state;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
        std::string buffer;
        char chunk[16384];
        while (state->active)
        {
            const auto count = ::read(state->handle.fileDescriptor, chunk, sizeof(chunk));
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) break;
            buffer.append(chunk, static_cast<size_t>(count));
            if (buffer.size() > 2 * 1024 * 1024) break;
            size_t pos;
            while ((pos = buffer.find('\n')) != std::string::npos)
            {
                try
                {
                    const auto data = agent::parseJson(juce::String::fromUTF8(buffer.data(), static_cast<int>(pos)));
                    dispatch_async(dispatch_get_main_queue(), ^{ state->post(data); });
                }
                catch (...) { shutdown(state->handle.fileDescriptor, SHUT_RDWR); break; }
                buffer.erase(0, pos + 1);
            }
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            state->post(object({{"type", "done"}, {"error", "The chat helper disconnected. Check Node.js and CLI installation."}}));
        });
    });
    request.getDynamicObject()->setProperty("agent", command(agent).UTF8String);
    request.getDynamicObject()->setProperty("executable", cli.UTF8String);
    send(request);
}
}
