#pragma once

#include <algorithm>
#include <string>
#include <vector>

namespace sonora::app
{
// ENG-28. Compare the driver's cached *outputs*, never its inputs or default
// device. Require two observations before offering a newly connected endpoint.
class AudioOutputWatch
{
public:
    using Names = std::vector<std::string>;
    void observe(const std::string& driver, Names names)
    {
        if (! initialised_ || driver_ != driver)
        {
            initialised_ = true;
            driver_ = driver;
            previous_ = names;
            pending_.clear();
        }
        std::erase_if(pending_, [&](const auto& n) { return ! contains(names, n); });
        for (const auto& n : names)
            if (! n.empty() && ! contains(previous_, n) && ! contains(pending_, n)) pending_.push_back(n);
        stable_ = previous_ == names;
        previous_ = std::move(names);
    }
    std::string next(const std::string& current, bool busy)
    {
        std::erase(pending_, current);
        if (busy || ! stable_ || pending_.empty()) return {};
        auto name = pending_.front();
        pending_.erase(pending_.begin());
        return name;
    }
    bool available(const std::string& driver, const std::string& output) const
    {
        return driver == driver_ && contains(previous_, output);
    }
private:
    static bool contains(const Names& names, const std::string& name)
    {
        return std::find(names.begin(), names.end(), name) != names.end();
    }
    bool initialised_ = false, stable_ = false;
    std::string driver_;
    Names previous_, pending_;
};
} // namespace sonora::app
