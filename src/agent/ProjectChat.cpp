#include "agent/ProjectChat.h"
#include "agent/AgentProtocol.h"
#if ! defined(_WIN32)
#include <sys/stat.h>
#endif

namespace sonora::agent
{
void ProjectChat::open(juce::File path)
{
    file_ = std::move(path);
    recent_.clear();
    if (file_ != juce::File() && file_.existsAsFile() && file_.getSize() <= 2 * 1024 * 1024)
    {
        try
        {
            const auto data = parseJson(file_.loadFileAsString());
            if (const auto* records = data.getArray())
                for (const auto& row : *records)
                    if (row["session"].isString() && row["messages"].isArray() && recent_.size() < 8)
                        recent_.add(row);
        }
        catch (...) {} // A damaged history must never prevent a new chat.
    }
    select(0);
}
void ProjectChat::select(int index)
{
    active_ = juce::isPositiveAndBelow(index, recent_.size()) ? index : -1;
    session.clear();
    messages.clear();
    if (active_ < 0) return;
    const auto record = recent_[active_];
    session = record["session"].toString();
    messages = *record["messages"].getArray();
}
bool ProjectChat::remember(const juce::String& text)
{
    if (text.isNotEmpty()) messages.add(text.substring(0, 32768));
    if (active_ >= 0) recent_.remove(active_);
    while (messages.size() > 40 || (messages.size() > 1 && juce::JSON::toString(messages, true).getNumBytesAsUTF8() > 192 * 1024))
        messages.remove(0);
    recent_.insert(0, control::object({{"session", session}, {"messages", messages}}));
    active_ = 0;
    while (recent_.size() > 8) recent_.removeLast();
    if (file_ == juce::File()) return true; // Untitled set. Keep in memory only.
    juce::TemporaryFile temp(file_);
    if (! temp.getFile().create()) return false;
#if ! defined(_WIN32)
    if (::chmod(temp.getFile().getFullPathName().toRawUTF8(), 0600) != 0) return false;
#endif
    return temp.getFile().appendText(juce::JSON::toString(recent_, true), false, false, nullptr)
        && temp.overwriteTargetFileWithTemporary();
}
juce::StringArray ProjectChat::titles() const
{
    juce::StringArray list;
    for (const auto& record : recent_)
    {
        auto title = record["messages"][0].toString().fromFirstOccurrenceOf("\n", false, false);
        list.add(juce::String(list.size() + 1) + "   " + title.replaceCharacters("\r\n", "  ").substring(0, 52));
    }
    return list;
}
}
