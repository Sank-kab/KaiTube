#pragma once
#include <functional>
#include <string>

namespace brls {
class Image {
public:
    using Callback = std::function<void(const std::string&, size_t)>;
    void setImageAsync(std::function<void(Callback)> fn) {
        if (fn) {
            fn([this](const std::string& data, size_t size) {
                last_bytes = data;
                last_size = size;
            });
        }
    }
    std::string last_bytes;
    size_t last_size = 0;
};
}  // namespace brls
