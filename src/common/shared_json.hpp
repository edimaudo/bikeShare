#pragma once
#include "common.hpp"
#include <string>

namespace bs {
class SharedJson {
public:
    explicit SharedJson(const std::string& name);
    ~SharedJson();
    SharedJson(const SharedJson&) = delete;
    SharedJson& operator=(const SharedJson&) = delete;
    bool valid() const;
    bool publish(const std::string& value);
    std::string read() const;
private:
    int fd_ = -1;
    void* region_ = nullptr;
    std::string name_;
};
}
