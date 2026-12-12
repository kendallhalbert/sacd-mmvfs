#include "core/config.hpp"
#include "service/nas_connection.hpp"
#include "service/service_log.hpp"
#include "vfs/tag_write_session.hpp"
#include "vfs/winfsp_host.hpp"

#include <windows.h>
#include <winternl.h>

#ifndef PNTSTATUS
typedef NTSTATUS* PNTSTATUS;
#endif

#include <winfsp/winfsp.h>

#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

struct App {
    std::unique_ptr<sacdmmvfs::WinFspHost> host;
    sacdmmvfs::NasSession nas;
};

std::wstring ConfigArgument(ULONG argc, PWSTR* argv) {
    for (ULONG index = 0; index + 1 < argc; ++index) {
        const wchar_t* arg = argv[index];
        if (wcscmp(arg, L"--config") == 0 || wcscmp(arg, L"-config") == 0) {
            return argv[index + 1];
        }
    }
    return sacdmmvfs::DefaultDataDirectory() + L"\\config.json";
}

std::string ReadUtf8File(const std::wstring& path) {
    const HANDLE handle = CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        throw std::runtime_error("could not open the configuration file");
    }
    LARGE_INTEGER size{};
    if (GetFileSizeEx(handle, &size) == FALSE || size.QuadPart < 0 || size.QuadPart > 1024 * 1024) {
        CloseHandle(handle);
        throw std::runtime_error("configuration file is missing or too large");
    }
    std::string text(static_cast<std::size_t>(size.QuadPart), '\0');
    DWORD read = 0;
    const BOOL ok = text.empty() ? TRUE : ReadFile(handle, text.data(), static_cast<DWORD>(text.size()), &read, nullptr);
    CloseHandle(handle);
    if (ok == FALSE || read != text.size()) {
        throw std::runtime_error("could not read the configuration file");
    }
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        text.erase(0, 3);
    }
    return text;
}

void NoteStartup(const std::wstring& data_dir, bool error, std::string_view message) {
    sacdmmvfs::ServiceLog log;
    if (!log.Open(data_dir + L"\\logs\\sacd-mmvfs.log")) {
        return;
    }
    if (error) {
        log.Error(message);
    } else {
        log.Info(message);
    }
}

NTSTATUS OnStart(FSP_SERVICE* service, ULONG argc, PWSTR* argv) {
    std::wstring data_dir = sacdmmvfs::DefaultDataDirectory();
    try {
        const std::wstring path = ConfigArgument(argc, argv);
        sacdmmvfs::ServiceConfig config = sacdmmvfs::DeserializeConfig(ReadUtf8File(path));
        sacdmmvfs::ValidateConfig(config);
        data_dir = config.data_dir;
        NoteStartup(data_dir, false, "service start");
        auto app = std::make_unique<App>();
        const std::wstring nas_error = app->nas.ConnectFromSecret(config.iso_roots);
        if (!nas_error.empty()) {
            throw std::runtime_error("a network ISO folder could not be opened");
        }
        app->host = std::make_unique<sacdmmvfs::WinFspHost>();
        app->host->Mount(config);
        service->UserContext = app.release();
        return 0;
    } catch (const std::exception& error) {
        NoteStartup(data_dir, true, error.what());
        std::fprintf(stderr, "sacd-mmvfs: %s\n", error.what());
        return static_cast<NTSTATUS>(sacdmmvfs::kNtUnsuccessful);
    }
}

NTSTATUS OnStop(FSP_SERVICE* service) {
    const std::unique_ptr<App> app(static_cast<App*>(service->UserContext));
    service->UserContext = nullptr;
    if (app && app->host) {
        app->host->Unmount();
    }
    if (app) {
        app->nas.Disconnect();
    }
    return 0;
}

}  // namespace

int main() {
    // The WinFsp DLL lives in the WinFsp install directory, not on PATH.
    // Delay-load it, then FspLoad resolves that directory from the registry.
    if (FspLoad(nullptr) < 0) {
        NoteStartup(sacdmmvfs::DefaultDataDirectory(), true, "WinFsp is not installed");
        std::fprintf(stderr, "sacd-mmvfs: WinFsp is not installed\n");
        return 1;
    }
    wchar_t service_name[] = L"sacd-mmvfs";
    return static_cast<int>(FspServiceRun(service_name, OnStart, OnStop, nullptr));
}
