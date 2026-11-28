// SPDX-License-Identifier: MIT
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>

struct OplRegisterWrite
{
    uint16_t address;
    uint8_t value;
};

struct MonitoredRegister
{
    static constexpr unsigned unknown = 0x100;
    unsigned value = unknown;
    uint64_t changedAt = 0;
    bool operator==(const MonitoredRegister &) const = default;
};

struct MonitoredPort
{
    // Keep the port and its configuration in one lock-free snapshot.
    uint32_t baudRate = 0;
    uint32_t number : 16 = 0;
    uint32_t open : 1 = 0;
    uint32_t dataBits : 4 = 0;
    uint32_t parity : 3 = 0;
    uint32_t stopBits : 2 = 0;
    uint32_t hardwareFlow : 1 = 0;
    uint32_t softwareFlow : 1 = 0;
    uint32_t dtr : 2 = 0;
    uint32_t rts : 2 = 0;
    bool operator==(const MonitoredPort &) const = default;
};

inline constexpr unsigned oplChannelCount = 18;
inline constexpr unsigned channelRegisterCount = 13;

void monitorBoardOpened(MonitoredPort port) noexcept;
void monitorBoardClosed() noexcept;
void monitorBoardReset() noexcept;
void monitorBoardWrites(std::span<const OplRegisterWrite> writes) noexcept;

MonitoredPort monitoredPort() noexcept;
std::wstring describeMonitoredPort(MonitoredPort port);
std::array<MonitoredRegister, 0x200> monitoredRegisters() noexcept;
std::array<uint16_t, channelRegisterCount> channelRegisters(unsigned channel);
std::wstring describeCommand(OplRegisterWrite write);
