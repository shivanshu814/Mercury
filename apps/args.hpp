#pragma once

#include <cstdio>
#include <cstdlib>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>

namespace mercury::apps {

// --name value pairs; get() falls back to the default and records it for --help.
class Args {
public:
    Args(int argc, char** argv, std::string usage) : usage_(std::move(usage)) {
        for (int i = 1; i < argc; ++i) {
            std::string_view a = argv[i];
            if (a == "-h" || a == "--help") {
                help_ = true;
                continue;
            }
            if (!a.starts_with("--") || i + 1 >= argc) throw std::invalid_argument("expected --name value, got " + std::string(a));
            values_[std::string(a.substr(2))] = argv[++i];
        }
    }

    std::string get(const std::string& name, const std::string& def, const std::string& what) {
        doc_ += "  --" + name + " (default " + (def.empty() ? "\"\"" : def) + ")  " + what + "\n";
        const auto it = values_.find(name);
        if (it == values_.end()) return def;
        std::string v = it->second;
        values_.erase(it);
        return v;
    }
    double num(const std::string& name, double def, const std::string& what) {
        char buf[64];
        std::snprintf(buf, sizeof buf, "%g", def);
        return std::stod(get(name, buf, what));
    }

    // Exits after printing help, or on unknown options.
    void finish() const {
        if (help_) {
            std::printf("%s\n\nOptions:\n%s", usage_.c_str(), doc_.c_str());
            std::exit(0);
        }
        if (!values_.empty()) throw std::invalid_argument("unknown option --" + values_.begin()->first);
    }

private:
    std::string usage_;
    std::string doc_;
    std::map<std::string, std::string> values_;
    bool help_ = false;
};

}  // namespace mercury::apps
