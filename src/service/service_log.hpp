#pragma once

#include <mutex>
#include <string>
#include <string_view>

namespace sacdmmvfs {

// Rotating log at data_dir\logs\sacd-mmvfs.log. One backup generation is kept.
class ServiceLog {
public:
    ServiceLog() = default;
    ~ServiceLog();

    ServiceLog(const ServiceLog&) = delete;
    ServiceLog& operator=(const ServiceLog&) = delete;

    bool Open(const std::wstring& path);
    void Info(std::string_view message);
    void Error(std::string_view message);

private:
    void Write(std::string_view level, std::string_view message);
    void RotateIfNeeded();

    std::mutex mutex_;
    std::wstring path_;
    void* file_ = nullptr;
};

}  // namespace sacdmmvfs
