#include <windows.h>
#include <tlhelp32.h>

#include <string>

namespace {

constexpr wchar_t kServiceName[] = L"sacd-mmvfs";
constexpr wchar_t kImageName[] = L"sacd-mmvfs.exe";

std::wstring SystemMessage(DWORD code) {
    wchar_t* buffer = nullptr;
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    const DWORD length = FormatMessageW(flags, nullptr, code, 0, reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
    std::wstring message = length ? std::wstring(buffer, length) : L"Windows error " + std::to_wstring(code);
    if (buffer) {
        LocalFree(buffer);
    }
    while (!message.empty() && (message.back() == L'\r' || message.back() == L'\n' || message.back() == L' ')) {
        message.pop_back();
    }
    return message;
}

bool ServiceListed(DWORD* error) {
    *error = ERROR_SUCCESS;
    const SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!manager) {
        *error = GetLastError();
        return true;
    }
    const SC_HANDLE service = OpenServiceW(manager, kServiceName, SERVICE_QUERY_STATUS);
    if (service) {
        CloseServiceHandle(service);
        CloseServiceHandle(manager);
        *error = ERROR_SERVICE_EXISTS;
        return true;
    }
    *error = GetLastError();
    CloseServiceHandle(manager);
    return *error != ERROR_SERVICE_DOES_NOT_EXIST;
}

void EndImageProcesses() {
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return;
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (CompareStringOrdinal(entry.szExeFile, -1, kImageName, -1, TRUE) != CSTR_EQUAL) {
                continue;
            }
            const HANDLE process = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, entry.th32ProcessID);
            if (!process) {
                continue;
            }
            TerminateProcess(process, 1);
            WaitForSingleObject(process, 10000);
            CloseHandle(process);
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
}

void StopAndDeleteService() {
    const SC_HANDLE manager = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!manager) {
        return;
    }
    const SC_HANDLE service = OpenServiceW(
        manager, kServiceName, SERVICE_QUERY_STATUS | SERVICE_STOP | DELETE);
    if (!service) {
        CloseServiceHandle(manager);
        return;
    }

    SERVICE_STATUS_PROCESS status{};
    DWORD bytes = 0;
    if (QueryServiceStatusEx(service, SC_STATUS_PROCESS_INFO, reinterpret_cast<BYTE*>(&status), sizeof(status), &bytes)
        && status.dwCurrentState != SERVICE_STOPPED) {
        if (status.dwCurrentState != SERVICE_STOP_PENDING) {
            SERVICE_STATUS ignored{};
            ControlService(service, SERVICE_CONTROL_STOP, &ignored);
        }
        if (status.dwProcessId != 0) {
            const HANDLE process = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, status.dwProcessId);
            if (process) {
                if (WaitForSingleObject(process, 5000) != WAIT_OBJECT_0) {
                    TerminateProcess(process, 1);
                    WaitForSingleObject(process, 10000);
                }
                CloseHandle(process);
            }
        }
    }
    DeleteService(service);
    CloseServiceHandle(service);
    CloseServiceHandle(manager);
}

bool RemoveService(std::wstring& error) {
    DWORD scm_error = ERROR_SUCCESS;
    for (int attempt = 0; attempt < 40 && ServiceListed(&scm_error); ++attempt) {
        StopAndDeleteService();
        EndImageProcesses();
        StopAndDeleteService();
        if (ServiceListed(&scm_error)) {
            Sleep(250);
        }
    }
    if (ServiceListed(&scm_error)) {
        error = L"sacd-mmvfs is still listed in Services. Close Services, then run setup again.";
        if (scm_error != ERROR_SUCCESS && scm_error != ERROR_SERVICE_EXISTS) {
            error += L" " + SystemMessage(scm_error);
        }
        return false;
    }
    return true;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    std::wstring error;
    if (RemoveService(error)) {
        return 0;
    }
    MessageBoxW(nullptr, error.c_str(), L"sacd-mmvfs setup", MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
    return 1;
}
