#include <pfc/pfc.h>

#include "Board.h"

#include <initguid.h>
#include <devguid.h>
#include <devpkey.h>
#include <setupapi.h>

#include <algorithm>
#include <charconv>
#include <memory>
#include <stdexcept>
#include <string_view>

namespace
{
    constexpr uint8_t boardAddress = 0x42;
    constexpr uint8_t gpio = 0x12;

    [[noreturn]] void serialError(const std::string & port, const char * operation, DWORD error)
    {
        std::string message;
        switch (error)
        {
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND:
        case ERROR_INVALID_HANDLE:
        case ERROR_DEV_NOT_EXIST:
        case ERROR_NOT_READY:
        case ERROR_DEVICE_NOT_CONNECTED:
            message = port + " is unavailable. Reconnect the RetroWave, click Refresh in its preferences, and check the selected port.";
            break;
        case ERROR_ACCESS_DENIED:
        case ERROR_SHARING_VIOLATION:
        case ERROR_BUSY:
            message = port + " is busy or inaccessible. Close other programs using the port and try playing again.";
            break;
        case ERROR_OPERATION_ABORTED:
        case ERROR_GEN_FAILURE:
        case ERROR_IO_DEVICE:
        case ERROR_SEM_TIMEOUT:
        case ERROR_TIMEOUT:
        case ERROR_WRITE_FAULT:
            message = "The serial connection on " + port + " failed. Check the USB connection and try playing again.";
            break;
        default:
            message = "Check that " + port + " is the RetroWave's COM port.";
        }
        const auto detail = format_win32_error(error);
        std::string description = detail.c_str();
        description.erase(description.find_last_not_of(" \t\r\n") + 1);
        throw SerialError(message + "\n\nCould not " + operation + " on " + port +
            ".\nWindows error " + std::to_string(error) + " (" + description + ")");
    }
}

std::vector<unsigned> serialPorts()
{
    std::vector<char> devices(4096);
    while (!QueryDosDeviceA(nullptr, devices.data(), (DWORD) devices.size()))
    {
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || devices.size() >= 65536)
            return {};
        devices.resize(devices.size() * 2);
    }

    std::vector<unsigned> ports;
    for (const char * entry = devices.data(); *entry;)
    {
        const std::string_view name(entry);
        entry += name.size() + 1;
        if (!name.starts_with("COM"))
            continue;

        unsigned number = 0;
        const auto end = name.data() + name.size();
        const auto result = std::from_chars(name.data() + 3, end, number);
        if (result.ec == std::errc() && result.ptr == end && number != 0 && number <= 65535)
            ports.push_back(number);
    }

    std::ranges::sort(ports);
    ports.erase(std::unique(ports.begin(), ports.end()), ports.end());
    return ports;
}

std::wstring serialPortDetails(unsigned port)
{
    if (!port)
        return {};

    const auto devices = SetupDiGetClassDevsW(&GUID_DEVCLASS_PORTS, nullptr, nullptr, DIGCF_PRESENT);
    if (devices == INVALID_HANDLE_VALUE)
        return {};
    const std::unique_ptr<void, decltype(&SetupDiDestroyDeviceInfoList)> destroy(devices, SetupDiDestroyDeviceInfoList);
    const auto name = L"COM" + std::to_wstring(port);
    SP_DEVINFO_DATA info{sizeof(info)};
    for (DWORD index = 0; SetupDiEnumDeviceInfo(devices, index, &info); ++index)
    {
        const auto key = SetupDiOpenDevRegKey(devices, &info, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_QUERY_VALUE);
        if (key == INVALID_HANDLE_VALUE)
            continue;
        wchar_t portName[32]{};
        DWORD size = sizeof(portName);
        const auto read = RegGetValueW(key, nullptr, L"PortName", RRF_RT_REG_SZ, nullptr, portName, &size);
        RegCloseKey(key);
        if (read != ERROR_SUCCESS || _wcsicmp(portName, name.c_str()))
            continue;

        wchar_t property[512]{};
        DEVPROPTYPE type = 0;
        std::wstring details;
        if (SetupDiGetDevicePropertyW(devices, &info, &DEVPKEY_Device_BusReportedDeviceDesc, &type,
            reinterpret_cast<BYTE *>(property), sizeof(property), nullptr, 0) && type == DEVPROP_TYPE_STRING)
            details = property;
        else if (SetupDiGetDeviceRegistryPropertyW(devices, &info, SPDRP_FRIENDLYNAME, nullptr,
            reinterpret_cast<BYTE *>(property), sizeof(property), nullptr))
            details = property;

        if (SetupDiGetDeviceRegistryPropertyW(devices, &info, SPDRP_HARDWAREID, nullptr,
            reinterpret_cast<BYTE *>(property), sizeof(property), nullptr))
        {
            const auto id = std::wstring_view(property);
            if (id.starts_with(L"USB\\VID_") && id.size() >= 21 && id.substr(12, 5) == L"&PID_")
            {
                if (!details.empty())
                    details += L"\r\n";
                details += L"USB ID ";
                details += id.substr(8, 4);
                details += L':';
                details += id.substr(17, 4);
                const auto revision = id.find(L"&REV_");
                if (revision != id.npos && revision + 9 <= id.size())
                {
                    details += L"  |  USB revision ";
                    details += id.substr(revision + 5, 4);
                }
            }
        }
        return details;
    }
    return {};
}

std::string serialPortTarget(unsigned port)
{
    const auto name = "COM" + std::to_string(port);
    char target[512];
    return QueryDosDeviceA(name.c_str(), target, sizeof(target)) ? target : "";
}

Board::Board(unsigned port, bool resetOnOpen)
    : portName_("COM" + std::to_string(port))
{
    if (!port)
        throw SerialError("Connect the RetroWave and select its COM port in RetroWave OPL3 Express preferences.");

    port_ = CreateFileA(("\\\\.\\" + portName_).c_str(), GENERIC_READ | GENERIC_WRITE, 0,
        nullptr, OPEN_EXISTING, 0, nullptr);
    if (port_ == INVALID_HANDLE_VALUE)
        serialError(portName_, "open the serial port", GetLastError());

    try
    {
        DCB config{};
        config.DCBlength = sizeof(config);
        if (!GetCommState(port_, &config))
            serialError(portName_, "read the serial settings", GetLastError());
        config.BaudRate = CBR_115200;
        config.ByteSize = 8;
        config.Parity = NOPARITY;
        config.StopBits = ONESTOPBIT;
        config.fBinary = TRUE;
        config.fParity = FALSE;
        config.fOutxCtsFlow = FALSE;
        config.fOutxDsrFlow = FALSE;
        config.fDsrSensitivity = FALSE;
        config.fDtrControl = DTR_CONTROL_ENABLE;
        config.fRtsControl = RTS_CONTROL_ENABLE;
        config.fOutX = FALSE;
        config.fInX = FALSE;
        config.fAbortOnError = FALSE;
        if (!SetCommState(port_, &config))
            serialError(portName_, "configure the serial port", GetLastError());

        COMMTIMEOUTS timeouts{};
        timeouts.WriteTotalTimeoutConstant = 100;
        if (!SetCommTimeouts(port_, &timeouts))
            serialError(portName_, "configure the serial write timeout", GetLastError());

        // Set up the bus, including boards implementing the original RetroWave SPI interface.
        transfer({ 0 });
        for (uint8_t address = 0x40; address <= 0x4e; address += 2)
        {
            transfer({ address, 0x0a, 0x28, 0x28 });
            transfer({ address, 0x00, 0x00, 0x00 });
            transfer({ address, gpio, 0xff, 0xff });
        }
        MonitoredPort activePort{.number = port};
        DCB actual{};
        actual.DCBlength = sizeof(actual);
        if (GetCommState(port_, &actual))
        {
            activePort.baudRate = actual.BaudRate;
            activePort.dataBits = actual.ByteSize;
            activePort.parity = actual.Parity;
            activePort.stopBits = actual.StopBits;
            activePort.hardwareFlow = actual.fOutxCtsFlow || actual.fOutxDsrFlow || actual.fDsrSensitivity ||
                actual.fRtsControl == RTS_CONTROL_HANDSHAKE || actual.fDtrControl == DTR_CONTROL_HANDSHAKE;
            activePort.softwareFlow = actual.fOutX || actual.fInX;
            activePort.dtr = actual.fDtrControl;
            activePort.rts = actual.fRtsControl;
        }
        monitorBoardOpened(activePort);
        if (resetOnOpen)
            reset();
    }
    catch (...)
    {
        CloseHandle(port_);
        monitorBoardClosed();
        throw;
    }
}

Board::~Board()
{
    CloseHandle(port_);
    monitorBoardClosed();
}

void Board::checkConnection()
{
    char target[512];
    if (!QueryDosDeviceA(portName_.c_str(), target, sizeof(target)))
    {
        const DWORD error = GetLastError();
        if (error != ERROR_INSUFFICIENT_BUFFER)
            serialError(portName_, "find the serial port", error);
    }

    DWORD errors = 0;
    if (!ClearCommError(port_, &errors, nullptr))
    {
        const DWORD error = GetLastError();
        if (error != ERROR_INVALID_FUNCTION && error != ERROR_NOT_SUPPORTED)
            serialError(portName_, "check the serial connection", error);
    }
}

void Board::transfer(std::span<const uint8_t> spi)
{
    // The least-significant bit marks data groups. The control bytes assert and release chip select.
    const size_t bits = spi.size() * 8;
    std::vector<uint8_t> frame(2 + (bits + 6) / 7, 1);
    frame.front() = 0;
    frame.back() = 2;

    for (size_t bit = 0; bit < bits; ++bit)
    {
        const unsigned value = (spi[bit / 8] >> (7 - bit % 8)) & 1;
        frame[1 + bit / 7] |= (uint8_t) (value << (7 - bit % 7));
    }

    DWORD written = 0;
    if (!WriteFile(port_, frame.data(), (DWORD) frame.size(), &written, nullptr))
        serialError(portName_, "write the RetroWave packet", GetLastError());
    if (written != frame.size())
    {
        throw SerialError("The serial connection on " + portName_ +
            " failed. Check the USB connection and try playing again.\n\n" +
            "Incomplete RetroWave packet. Windows wrote " + std::to_string(written) +
            " of " + std::to_string(frame.size()) + " bytes.");
    }
}

void Board::transfer(std::initializer_list<uint8_t> spi)
{
    transfer(std::span<const uint8_t>(spi.begin(), spi.size()));
}

void Board::reset()
{
    transfer({ boardAddress, gpio, 0xfe, 0 });
    transfer({ boardAddress, gpio, 0xff, 0 });
    monitorBoardReset();
}

void Board::queueRegister(uint16_t address, uint8_t value)
{
    registers_.push_back({static_cast<uint16_t>(address & 0x1ff), value});
}

void Board::writeRegister(uint16_t address, uint8_t value)
{
    const unsigned reg = address & 0xff;
    const unsigned bank = (address >> 8) & 1;
    const unsigned level = reg - 0x40u;
    if (level < operatorLevels_[bank].size() && level % 8 < 6)
    {
        operatorLevels_[bank][level] = value;
        value = adjustedLevel(bank, level);
        sentLevels_[bank][level] = value;
    }

    bool routingChanged = false;
    if (address == 0x105)
    {
        routingChanged = ((mode_ ^ value) & 1) != 0;
        mode_ = value;
        if (muted_)
            value |= 1;
    }
    else if (address == 0x104)
    {
        routingChanged = ((fourOp_ ^ value) & 0x3f) != 0;
        fourOp_ = value;
    }
    else if (address == 0xbd)
    {
        routingChanged = ((rhythm_ ^ value) & 0x20) != 0;
        rhythm_ = value;
    }

    const unsigned index = reg - 0xc0u;
    if (index < 9)
    {
        auto & output = channelOutput_[bank * 9 + index];
        routingChanged = ((output ^ value) & 1) != 0;
        output = value;
        if (muted_)
            value &= 0x0f;
    }
    if (routingChanged && attenuation_)
        refreshOperatorLevels();
    queueRegister(address, value);
}

bool Board::isCarrier(unsigned bank, unsigned offset) const
{
    // Each register group holds the first operators for three channels, then their second operators.
    const unsigned group = offset / 8;
    const unsigned slot = offset % 8;
    const unsigned channel = group * 3 + slot % 3;
    const bool secondOperator = slot >= 3;
    if (bank == 0 && (rhythm_ & 0x20) && channel >= 6)
        return channel != 6 || secondOperator;

    const unsigned index = bank * 9 + channel;
    const bool additive = (channelOutput_[index] & 1) != 0;
    const bool paired = channel < 6 && (mode_ & 1) && (fourOp_ & (1u << (bank * 3 + slot % 3)));
    if (!paired)
        return secondOperator || additive;

    // The two connection bits select the carriers of the four-operator voice.
    if (group == 0)
        return secondOperator ? !additive && (channelOutput_[index + 3] & 1) : additive;
    return secondOperator || (additive && (channelOutput_[index - 3] & 1));
}

uint8_t Board::adjustedLevel(unsigned bank, unsigned offset) const
{
    const uint8_t level = operatorLevels_[bank][offset];
    if (!attenuation_ || !isCarrier(bank, offset))
        return level;
    return static_cast<uint8_t>((level & 0xc0) | std::min(63u, (level & 0x3fu) + attenuation_));
}

void Board::refreshOperatorLevels()
{
    for (unsigned bank = 0; bank < operatorLevels_.size(); ++bank)
    {
        for (unsigned group = 0; group < 3; ++group)
        {
            for (unsigned slot = 0; slot < 6; ++slot)
            {
                const unsigned offset = group * 8 + slot;
                const auto value = adjustedLevel(bank, offset);
                auto & sent = sentLevels_[bank][offset];
                if (value != sent)
                {
                    queueRegister(static_cast<uint16_t>(bank * 0x100 + 0x40 + offset), value);
                    sent = value;
                }
            }
        }
    }
}

void Board::setAttenuation(unsigned steps)
{
    if (attenuation_ == steps)
        return;
    attenuation_ = steps;
    refreshOperatorLevels();
}

void Board::setMuted(bool muted)
{
    if (muted_ == muted)
        return;
    muted_ = muted;
    if (muted && !(mode_ & 1))
        queueRegister(0x105, mode_ | 1);

    for (unsigned channel = 0; channel < channelOutput_.size(); ++channel)
    {
        const auto address = (uint16_t) (0xc0 + channel % 9 + (channel >= 9 ? 0x100 : 0));
        const auto output = channelOutput_[channel];
        queueRegister(address, muted ? (output & 0x0f) : output);
    }

    if (!muted && !(mode_ & 1))
        queueRegister(0x105, mode_);
}

void Board::flush()
{
    constexpr size_t batchSize = 32;
    std::array<uint8_t, 2 + batchSize * 6> batch{boardAddress, gpio};
    const std::span<const OplRegisterWrite> writes(registers_);

    for (size_t offset = 0; offset < writes.size(); offset += batchSize)
    {
        const auto packet = writes.subspan(offset, std::min(batchSize, writes.size() - offset));
        auto * pin = batch.data() + 2;
        for (const auto [address, value] : packet)
        {
            const bool secondBank = (address & 0x100) != 0;
            *pin++ = secondBank ? 0xe5 : 0xe1;
            *pin++ = static_cast<uint8_t>(address);
            *pin++ = secondBank ? 0xe7 : 0xe3;
            *pin++ = value;
            *pin++ = 0xfb;
            *pin++ = value;
        }
        transfer(std::span<const uint8_t>(batch.data(), packet.size() * 6 + 2));
        monitorBoardWrites(packet);
    }
    registers_.clear();
}
