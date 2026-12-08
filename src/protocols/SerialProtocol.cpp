#include "SerialProtocol.h"

#include <algorithm>
#include <cwchar>

namespace tx {

namespace {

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

BYTE parityFromName(const std::string& name)
{
    if (name == "odd")    return ODDPARITY;
    if (name == "even")   return EVENPARITY;
    if (name == "mark")   return MARKPARITY;
    if (name == "space")  return SPACEPARITY;
    return NOPARITY;
}

} // namespace

std::vector<std::string> listSerialPorts()
{
    std::vector<std::string> ports;
    wchar_t name[64] = {};
    wchar_t target[256] = {};

    for (int i = 1; i <= 256; ++i) {
        std::swprintf(name, 64, L"COM%d", i);
        if (::QueryDosDeviceW(name, target, 256) != 0)
            ports.push_back("COM" + std::to_string(i));
    }
    return ports;
}

bool SerialProtocol::connect(const SessionProfile& profile, std::string& err)
{
    close();

    std::wstring port = utf8ToWide(profile.comPort.empty() ? "COM3" : profile.comPort);
    if (port.empty()) {
        err = "invalid COM port name";
        return false;
    }

    std::wstring path = port;
    if (port.rfind(L"\\\\.\\", 0) != 0)
        path = L"\\\\.\\" + port;

    handle_ = ::CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                            OPEN_EXISTING, 0, nullptr);
    if (handle_ == INVALID_HANDLE_VALUE) {
        handle_ = nullptr;
        err = "CreateFileW failed for " + profile.comPort +
              ": " + std::to_string(::GetLastError());
        return false;
    }

    DCB dcb{};
    dcb.DCBlength = sizeof(dcb);
    if (!::GetCommState(handle_, &dcb)) {
        err = "GetCommState failed: " + std::to_string(::GetLastError());
        close();
        return false;
    }

    dcb.BaudRate = profile.baudRate;
    dcb.ByteSize = static_cast<BYTE>(std::max(5, std::min(8, profile.dataBits)));
    dcb.StopBits = profile.stopBits == 2 ? TWOSTOPBITS : ONESTOPBIT;
    dcb.Parity = parityFromName(profile.parity);
    dcb.fBinary = TRUE;
    dcb.fParity = dcb.Parity == NOPARITY ? FALSE : TRUE;

    dcb.fOutxCtsFlow = FALSE;
    dcb.fOutxDsrFlow = FALSE;
    dcb.fDsrSensitivity = FALSE;
    dcb.fRtsControl = RTS_CONTROL_DISABLE;
    dcb.fOutX = FALSE;
    dcb.fInX = FALSE;
    dcb.fDtrControl = DTR_CONTROL_ENABLE;

    if (profile.flowControl == "rtscts") {
        dcb.fOutxCtsFlow = TRUE;
        dcb.fRtsControl = RTS_CONTROL_HANDSHAKE;
    } else if (profile.flowControl == "xonxoff") {
        dcb.fOutX = TRUE;
        dcb.fInX = TRUE;
        dcb.fRtsControl = RTS_CONTROL_ENABLE;
    }

    if (!::SetCommState(handle_, &dcb)) {
        err = "SetCommState failed: " + std::to_string(::GetLastError());
        close();
        return false;
    }

    ::SetupComm(handle_, 4096, 4096);

    COMMTIMEOUTS timeouts{};
    timeouts.ReadIntervalTimeout = 0;
    timeouts.ReadTotalTimeoutMultiplier = 0;
    timeouts.ReadTotalTimeoutConstant = 100;
    timeouts.WriteTotalTimeoutMultiplier = 0;
    timeouts.WriteTotalTimeoutConstant = 1000;
    ::SetCommTimeouts(handle_, &timeouts);
    ::PurgeComm(handle_, PURGE_TXCLEAR | PURGE_RXCLEAR);

    portName_ = profile.comPort;
    baudRate_ = profile.baudRate;
    closed_.store(false);
    return true;
}

void SerialProtocol::close()
{
    bool expected = false;
    if (!closed_.compare_exchange_strong(expected, true))
        return;
    if (handle_ != nullptr) {
        ::CloseHandle(handle_);
        handle_ = nullptr;
    }
}

bool SerialProtocol::isOpen() const
{
    return !closed_.load() && handle_ != nullptr;
}

int SerialProtocol::readSome(char* buf, size_t len, int)
{
    if (len == 0)
        return 0;
    if (closed_.load() || handle_ == nullptr)
        return -1;

    DWORD received = 0;
    const DWORD wanted = static_cast<DWORD>(std::min<size_t>(len, 64u * 1024u));
    if (!::ReadFile(handle_, buf, wanted, &received, nullptr)) {
        const DWORD error = ::GetLastError();
        if (error == ERROR_OPERATION_ABORTED || error == ERROR_TIMEOUT)
            return 0;
        return -1;
    }
    return static_cast<int>(received);
}

bool SerialProtocol::writeAll(const char* data, size_t len)
{
    if (closed_.load() || handle_ == nullptr)
        return false;

    size_t left = len;
    const char* cursor = data;
    while (left > 0) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(left, 64u * 1024u));
        DWORD written = 0;
        if (!::WriteFile(handle_, cursor, chunk, &written, nullptr) || written == 0)
            return false;
        cursor += written;
        left -= written;
    }
    return true;
}

bool SerialProtocol::resize(int, int)
{
    return true;
}

std::string SerialProtocol::status() const
{
    if (!isOpen())
        return "Serial: not connected";
    return "Serial " + portName_ + " @" + std::to_string(baudRate_);
}

} // namespace tx
