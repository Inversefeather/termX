#include "ShellProtocol.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <memory>

namespace tx {

namespace {

constexpr DWORD_PTR kProcThreadAttributePseudoconsole = 0x00020016;

// FARPROC and function pointers have identical representation on Windows;
// memcpy avoids -Wcast-function-type while producing the same value.
template <typename Fn>
Fn getProcAs(HMODULE module, const char* name)
{
    FARPROC raw = ::GetProcAddress(module, name);
    Fn fn = nullptr;
    if (raw != nullptr)
        std::memcpy(&fn, &raw, sizeof(fn));
    return fn;
}

using PFN_CreatePseudoConsole = HRESULT (WINAPI *)(COORD, HANDLE, HANDLE, DWORD, HPCON*);
using PFN_ResizePseudoConsole = HRESULT (WINAPI *)(HPCON, COORD);
using PFN_ClosePseudoConsole = void (WINAPI *)(HPCON);
using PFN_InitializeProcThreadAttributeList =
    BOOL (WINAPI *)(LPPROC_THREAD_ATTRIBUTE_LIST, DWORD, DWORD, PSIZE_T);
using PFN_UpdateProcThreadAttribute =
    BOOL (WINAPI *)(LPPROC_THREAD_ATTRIBUTE_LIST, DWORD, DWORD_PTR, PVOID, SIZE_T, PVOID, PSIZE_T);
using PFN_DeleteProcThreadAttributeList = void (WINAPI *)(LPPROC_THREAD_ATTRIBUTE_LIST);

struct ConPtyApi {
    PFN_CreatePseudoConsole create = nullptr;
    PFN_ResizePseudoConsole resize = nullptr;
    PFN_ClosePseudoConsole close = nullptr;
    PFN_InitializeProcThreadAttributeList initAttr = nullptr;
    PFN_UpdateProcThreadAttribute updateAttr = nullptr;
    PFN_DeleteProcThreadAttributeList deleteAttr = nullptr;
    bool available = false;

    static const ConPtyApi& instance()
    {
        static const ConPtyApi api = load();
        return api;
    }

private:
    static ConPtyApi load()
    {
        ConPtyApi api;
        HMODULE kernel32 = ::GetModuleHandleW(L"kernel32.dll");
        if (kernel32 == nullptr)
            return api;

        api.create = getProcAs<PFN_CreatePseudoConsole>(kernel32, "CreatePseudoConsole");
        api.resize = getProcAs<PFN_ResizePseudoConsole>(kernel32, "ResizePseudoConsole");
        api.close = getProcAs<PFN_ClosePseudoConsole>(kernel32, "ClosePseudoConsole");
        api.initAttr = getProcAs<PFN_InitializeProcThreadAttributeList>(
            kernel32, "InitializeProcThreadAttributeList");
        api.updateAttr = getProcAs<PFN_UpdateProcThreadAttribute>(
            kernel32, "UpdateProcThreadAttribute");
        api.deleteAttr = getProcAs<PFN_DeleteProcThreadAttributeList>(
            kernel32, "DeleteProcThreadAttributeList");

        api.available = api.create && api.resize && api.close &&
                        api.initAttr && api.updateAttr && api.deleteAttr;
        return api;
    }
};

std::wstring utf8ToWide(const std::string& value)
{
    if (value.empty())
        return std::wstring();
    const int needed = ::MultiByteToWideChar(CP_UTF8, 0, value.c_str(), -1, nullptr, 0);
    if (needed <= 0)
        return std::wstring();
    std::wstring result(static_cast<size_t>(needed), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, value.c_str(), -1, &result[0], needed);
    result.resize(static_cast<size_t>(needed) - 1);
    return result;
}

bool createPipePair(HANDLE& readEnd, HANDLE& writeEnd)
{
    SECURITY_ATTRIBUTES security{};
    security.nLength = sizeof(security);
    security.bInheritHandle = TRUE;
    security.lpSecurityDescriptor = nullptr;
    return ::CreatePipe(&readEnd, &writeEnd, &security, 0) != FALSE;
}

void clearInheritance(HANDLE handle)
{
    if (handle != nullptr)
        ::SetHandleInformation(handle, HANDLE_FLAG_INHERIT, 0);
}

void safeCloseHandle(HANDLE& handle)
{
    if (handle != nullptr && handle != INVALID_HANDLE_VALUE) {
        ::CloseHandle(handle);
        handle = nullptr;
    }
}

} // namespace

bool ShellProtocol::connect(const SessionProfile& profile, std::string& err)
{
    close();

    const std::wstring command = profile.shellPath.empty()
        ? std::wstring(L"C:\\Windows\\System32\\cmd.exe")
        : utf8ToWide(profile.shellPath);
    const std::wstring workingDir = utf8ToWide(profile.workingDir);
    if (command.empty()) {
        err = "invalid shell path";
        return false;
    }

    const ConPtyApi& api = ConPtyApi::instance();
    if (profile.useConPty && api.available && startConPty(command, workingDir, err)) {
        // Some environments (service sessions, restricted desktops, certain
        // MSYS2 hosts) cannot attach a child to the pseudo console; the child
        // then dies with STATUS_DLL_INIT_FAILED and produces no output. Wait
        // briefly for either a first screen of output or an early exit before
        // committing to ConPTY mode.
        bool conPtyReady = false;
        for (int i = 0; i < 50; ++i) {
            DWORD available = 0;
            if (hOutRead_ != nullptr &&
                ::PeekNamedPipe(hOutRead_, nullptr, 0, nullptr, &available, nullptr) &&
                available > 0) {
                conPtyReady = true;
                break;
            }
            DWORD code = STILL_ACTIVE;
            if (hProcess_ != nullptr && ::GetExitCodeProcess(hProcess_, &code) &&
                code != STILL_ACTIVE) {
                break;
            }
            ::Sleep(10);
        }
        if (conPtyReady) {
            conPty_ = true;
            closed_.store(false);
            return true;
        }
        cleanupAfterFailure();
    }

    // A failed ConPTY attempt leaves no live handles (cleanupAfterFailure is
    // called internally), so a plain-pipe fallback is safe here.
    if (startPipes(command, workingDir, err)) {
        conPty_ = false;
        closed_.store(false);
        return true;
    }
    return false;
}

bool ShellProtocol::startConPty(const std::wstring& command,
                                const std::wstring& workingDir,
                                std::string& err)
{
    const ConPtyApi& api = ConPtyApi::instance();
    if (!api.available) {
        err = "ConPTY API unavailable";
        return false;
    }

    if (!createPipePair(hInRead_, hInWrite_) ||
        !createPipePair(hOutRead_, hOutWrite_)) {
        err = "CreatePipe failed for ConPTY";
        cleanupAfterFailure();
        return false;
    }
    clearInheritance(hInWrite_);
    clearInheritance(hOutRead_);

    COORD size{};
    size.X = static_cast<SHORT>(std::max(1, std::min(cols_, 32767)));
    size.Y = static_cast<SHORT>(std::max(1, std::min(rows_, 32767)));
    if (FAILED(api.create(size, hInRead_, hOutWrite_, 0, &hpc_)) || hpc_ == nullptr) {
        err = "CreatePseudoConsole failed";
        cleanupAfterFailure();
        return false;
    }

    SIZE_T attributeSize = 0;
    api.initAttr(nullptr, 1, 0, &attributeSize);
    if (attributeSize == 0) {
        err = "InitializeProcThreadAttributeList size query failed";
        cleanupAfterFailure();
        return false;
    }

    std::unique_ptr<BYTE[]> attributeBuffer(new BYTE[attributeSize]);
    LPPROC_THREAD_ATTRIBUTE_LIST attributeList =
        reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attributeBuffer.get());
    if (!api.initAttr(attributeList, 1, 0, &attributeSize)) {
        err = "InitializeProcThreadAttributeList failed";
        cleanupAfterFailure();
        return false;
    }

    if (!api.updateAttr(attributeList, 0, kProcThreadAttributePseudoconsole,
                        &hpc_, sizeof(hpc_), nullptr, nullptr)) {
        err = "UpdateProcThreadAttribute failed";
        api.deleteAttr(attributeList);
        cleanupAfterFailure();
        return false;
    }

    STARTUPINFOEXW startupInfo{};
    startupInfo.StartupInfo.cb = sizeof(startupInfo);
    startupInfo.lpAttributeList = attributeList;

    PROCESS_INFORMATION processInfo{};
    std::wstring commandLine(command);
    const BOOL created = ::CreateProcessW(
        command.c_str(),
        &commandLine[0],
        nullptr,
        nullptr,
        TRUE,
        EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
        nullptr,
        workingDir.empty() ? nullptr : workingDir.c_str(),
        &startupInfo.StartupInfo,
        &processInfo);

    api.deleteAttr(attributeList);
    if (!created) {
        err = "CreateProcessW failed for ConPTY: " + std::to_string(::GetLastError());
        cleanupAfterFailure();
        return false;
    }

    hProcess_ = processInfo.hProcess;
    hThread_ = processInfo.hThread;
    pid_ = processInfo.dwProcessId;
    return true;
}

bool ShellProtocol::startPipes(const std::wstring& command,
                               const std::wstring& workingDir,
                               std::string& err)
{
    if (!createPipePair(hInRead_, hInWrite_) ||
        !createPipePair(hOutRead_, hOutWrite_)) {
        err = "CreatePipe failed";
        cleanupAfterFailure();
        return false;
    }
    clearInheritance(hInWrite_);
    clearInheritance(hOutRead_);

    STARTUPINFOW startupInfo{};
    startupInfo.cb = sizeof(startupInfo);
    startupInfo.dwFlags = STARTF_USESTDHANDLES;
    startupInfo.hStdInput = hInRead_;
    startupInfo.hStdOutput = hOutWrite_;
    startupInfo.hStdError = hOutWrite_;

    PROCESS_INFORMATION processInfo{};
    std::wstring commandLine(command);
    const BOOL created = ::CreateProcessW(
        command.c_str(),
        &commandLine[0],
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW,
        nullptr,
        workingDir.empty() ? nullptr : workingDir.c_str(),
        &startupInfo,
        &processInfo);

    if (!created) {
        err = "CreateProcessW failed: " + std::to_string(::GetLastError());
        cleanupAfterFailure();
        return false;
    }

    hProcess_ = processInfo.hProcess;
    hThread_ = processInfo.hThread;
    pid_ = processInfo.dwProcessId;

    // Only the parent ends are needed after the child has been started.
    safeCloseHandle(hInRead_);
    safeCloseHandle(hOutWrite_);
    return true;
}

void ShellProtocol::cleanupAfterFailure()
{
    if (hProcess_ != nullptr) {
        ::TerminateProcess(hProcess_, 1);
        ::WaitForSingleObject(hProcess_, 200);
    }
    if (hpc_ != nullptr) {
        ConPtyApi::instance().close(hpc_);
        hpc_ = nullptr;
    }
    safeCloseHandle(hInRead_);
    safeCloseHandle(hInWrite_);
    safeCloseHandle(hOutRead_);
    safeCloseHandle(hOutWrite_);
    safeCloseHandle(hProcess_);
    safeCloseHandle(hThread_);
    pid_ = 0;
}

void ShellProtocol::releaseResources()
{
    if (hProcess_ != nullptr) {
        ::TerminateProcess(hProcess_, 1);
        ::WaitForSingleObject(hProcess_, 200);
    }
    cleanupAfterFailure();
}

void ShellProtocol::close()
{
    bool expected = false;
    if (!closed_.compare_exchange_strong(expected, true))
        return;
    releaseResources();
}

bool ShellProtocol::isOpen() const
{
    return !closed_.load();
}

int ShellProtocol::readSome(char* buf, size_t len, int timeoutMs)
{
    if (len == 0)
        return 0;
    if (closed_.load() || hOutRead_ == nullptr)
        return -1;

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(std::max(0, timeoutMs));

    for (;;) {
        DWORD available = 0;
        if (!::PeekNamedPipe(hOutRead_, nullptr, 0, nullptr, &available, nullptr)) {
            close();
            return -1;
        }

        if (available > 0) {
            const DWORD wanted = static_cast<DWORD>(std::min<size_t>(len, available));
            DWORD received = 0;
            if (!::ReadFile(hOutRead_, buf, wanted, &received, nullptr) || received == 0) {
                close();
                return -1;
            }
            return static_cast<int>(received);
        }

        if (hProcess_ != nullptr &&
            ::WaitForSingleObject(hProcess_, 0) == WAIT_OBJECT_0) {
            return -1; // child exited and no buffered output remains
        }
        if (std::chrono::steady_clock::now() >= deadline)
            return 0;
        ::Sleep(5);
    }
}

bool ShellProtocol::writeAll(const char* data, size_t len)
{
    if (closed_.load() || hInWrite_ == nullptr)
        return false;

    size_t left = len;
    const char* cursor = data;
    while (left > 0) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(left, 64u * 1024u));
        DWORD written = 0;
        if (!::WriteFile(hInWrite_, cursor, chunk, &written, nullptr) || written == 0)
            return false;
        cursor += written;
        left -= written;
    }
    return true;
}

void ShellProtocol::setInitialSize(int cols, int rows)
{
    if (cols > 0 && rows > 0) {
        cols_ = cols;
        rows_ = rows;
    }
}

bool ShellProtocol::resize(int cols, int rows)
{
    if (cols > 0 && rows > 0) {
        cols_ = cols;
        rows_ = rows;
    }
    if (closed_.load())
        return false;
    if (!conPty_ || hpc_ == nullptr)
        return true; // pipe mode has no resizable terminal

    COORD size{};
    size.X = static_cast<SHORT>(std::max(1, std::min(cols, 32767)));
    size.Y = static_cast<SHORT>(std::max(1, std::min(rows, 32767)));
    return SUCCEEDED(ConPtyApi::instance().resize(hpc_, size));
}

std::string ShellProtocol::status() const
{
    if (!isOpen())
        return "Shell: not connected";
    return std::string("Shell (") + (conPty_ ? "ConPTY" : "pipe") +
           ") pid=" + std::to_string(pid_);
}

} // namespace tx
