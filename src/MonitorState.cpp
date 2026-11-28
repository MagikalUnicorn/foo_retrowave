// SPDX-License-Identifier: MIT
#include "Monitor.h"

#include <windows.h>

#include <atomic>
#include <format>

namespace
{
    constexpr uint64_t known = 0x100;
    static_assert(std::atomic<uint64_t>::is_always_lock_free);

    // Playback alone publishes. Each register is read atomically, so a stalled UI cannot delay writes.
    std::array<std::atomic<uint64_t>, 0x200> registers{};
    std::atomic<MonitoredPort> portState{};
    static_assert(decltype(portState)::is_always_lock_free);

    bool isOperator(unsigned reg)
    {
        const auto base = reg & 0xe0;
        const auto offset = reg & 0x1f;
        return ((base >= 0x20 && base <= 0x80) || base == 0xe0) && offset < 0x16 && offset % 8 < 6;
    }

    const wchar_t * onOff(unsigned bits, unsigned mask) { return bits & mask ? L"on" : L"off"; }

    std::wstring selectedNames(unsigned bits, std::span<const wchar_t * const> names)
    {
        std::wstring selected;
        for (size_t bit = 0; bit < names.size(); ++bit)
        {
            if (!(bits & (1u << bit)))
                continue;
            if (!selected.empty())
                selected += L", ";
            selected += names[bit];
        }
        return selected.empty() ? L"none" : selected;
    }
}

void monitorBoardOpened(MonitoredPort port) noexcept
{
    // The chip may have been used by another application while the serial handle was closed.
    for (auto & reg : registers)
        reg.store(0, std::memory_order_relaxed);
    port.open = true;
    portState.store(port, std::memory_order_release);
}

void monitorBoardClosed() noexcept
{
    auto port = portState.load(std::memory_order_relaxed);
    port.open = false;
    portState.store(port, std::memory_order_release);
}

void monitorBoardReset() noexcept
{
    for (auto & reg : registers)
        reg.store(known, std::memory_order_relaxed);
}

void monitorBoardWrites(std::span<const OplRegisterWrite> writes) noexcept
{
    const auto stamp = (GetTickCount64() << 9) | known;
    for (const auto write : writes)
    {
        auto & reg = registers[write.address];
        if ((reg.load(std::memory_order_relaxed) & 0x1ff) != (known | write.value))
            reg.store(stamp | write.value, std::memory_order_relaxed);
    }
}

MonitoredPort monitoredPort() noexcept
{
    return portState.load(std::memory_order_acquire);
}

std::wstring describeMonitoredPort(MonitoredPort port)
{
    if (!port.number)
        return L"Waiting for RetroWave register writes";

    const auto number = static_cast<unsigned>(port.number);
    if (!port.open)
        return std::format(L"COM{} \u00b7 Port closed. Showing last captured state.", number);
    if (!port.baudRate)
        return std::format(L"COM{} \u00b7 Serial writes \u00b7 Configuration unavailable", number);

    constexpr const wchar_t * parity[] = {L"N", L"O", L"E", L"M", L"S", L"?", L"?", L"?"};
    constexpr const wchar_t * stopBits[] = {L"1", L"1.5", L"2", L"?"};
    constexpr const wchar_t * flowControl[] = {
        L"No flow control", L"Hardware flow control", L"XON/XOFF", L"Hardware + XON/XOFF"
    };
    constexpr const wchar_t * dtr[] = {L"off", L"on", L"handshake", L"unknown"};
    constexpr const wchar_t * rts[] = {L"off", L"on", L"handshake", L"toggle"};
    const auto flow = port.hardwareFlow | (port.softwareFlow << 1);
    return std::format(L"COM{} \u00b7 Serial writes \u00b7 {} baud \u00b7 {}{}{} \u00b7 {} \u00b7 DTR {} \u00b7 RTS {}",
        number, port.baudRate, static_cast<unsigned>(port.dataBits), parity[port.parity], stopBits[port.stopBits],
        flowControl[flow], dtr[port.dtr], rts[port.rts]);
}

std::array<MonitoredRegister, 0x200> monitoredRegisters() noexcept
{
    std::array<MonitoredRegister, 0x200> snapshot;
    for (size_t address = 0; address < snapshot.size(); ++address)
    {
        const auto encoded = registers[address].load(std::memory_order_relaxed);
        if (encoded & known)
            snapshot[address] = {static_cast<unsigned>(encoded & 0xff), encoded >> 9};
    }
    return snapshot;
}

std::array<uint16_t, channelRegisterCount> channelRegisters(unsigned channel)
{
    const unsigned bank = channel / 9 * 0x100;
    const unsigned voice = channel % 9;
    const unsigned slot = voice / 3 * 8 + voice % 3;
    std::array<uint16_t, channelRegisterCount> addresses{
        static_cast<uint16_t>(bank + 0xa0 + voice),
        static_cast<uint16_t>(bank + 0xb0 + voice),
        static_cast<uint16_t>(bank + 0xc0 + voice),
    };
    constexpr unsigned operatorRegisters[] = {0x20, 0x40, 0x60, 0x80, 0xe0};
    size_t index = 3;
    for (const unsigned op : {slot, slot + 3})
        for (const auto address : operatorRegisters)
            addresses[index++] = static_cast<uint16_t>(bank + op + address);
    return addresses;
}

// Yamaha YMF262 register map, pp. 5-13. https://oplx.com/opl3/docs/ymf262.pdf
std::wstring describeCommand(OplRegisterWrite write)
{
    const auto [address, value] = write;
    const unsigned reg = address & 0xff;

    switch (address)
    {
    case 0x01:
    case 0x101: return std::format(L"Test register, raw value {:02X}", value);
    case 0x02:
    case 0x03: return std::format(L"Timer {} counter preset = {}", address - 1, value);
    case 0x04:
        if (value & 0x80)
            return L"Clear timer interrupt and overflow flags";
        return std::format(L"Timer 1 {} (IRQ {}); timer 2 {} (IRQ {})",
            onOff(value, 1), value & 0x40 ? L"masked" : L"enabled",
            onOff(value, 2), value & 0x20 ? L"masked" : L"enabled");
    case 0x08: return std::format(L"Key scaling uses F-number bit {}", value & 0x40 ? 9 : 8);
    case 0x104:
    {
        const wchar_t * pairs[] = {L"1+4", L"2+5", L"3+6", L"10+13", L"11+14", L"12+15"};
        return std::format(L"Four-operator channel pairs: {}", selectedNames(value, pairs));
    }
    case 0x105: return value & 1 ? L"Enable OPL3 mode" : L"Enable OPL2-compatible mode";
    case 0xbd:
    {
        const wchar_t * drums[] = {L"hi-hat", L"cymbal", L"tom", L"snare", L"bass drum"};
        return std::format(L"Rhythm {}. Drum key bits: {}. Tremolo depth {}, vibrato depth {}",
            onOff(value, 0x20), selectedNames(value, drums), value & 0x80 ? L"deep" : L"shallow", value & 0x40 ? L"deep" : L"shallow");
    }
    }

    if (reg >= 0xa0 && reg <= 0xa8)
        return std::format(L"F-number low byte {}", value);
    if (reg >= 0xb0 && reg <= 0xb8)
        return std::format(L"Key {}, block {}, F-number high bits {}", onOff(value, 0x20), (value >> 2) & 7, value & 3);
    if (reg >= 0xc0 && reg <= 0xc8)
    {
        const wchar_t * outputs[] = {L"A", L"B", L"C", L"D"};
        return std::format(L"Outputs {}, feedback {}, 2-op {}", selectedNames(value >> 4, outputs), (value >> 1) & 7,
            value & 1 ? L"additive" : L"FM");
    }
    if (!isOperator(reg))
        return L"Reserved or undocumented register";

    switch (reg & 0xe0)
    {
    case 0x20:
    {
        constexpr double multipliers[] = {0.5, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 10, 12, 12, 15, 15};
        return std::format(L"{}\u00d7, tremolo {}, vibrato {}, {}, key-rate {}", multipliers[value & 15],
            onOff(value, 0x80), onOff(value, 0x40), value & 0x20 ? L"sustain" : L"decay", onOff(value, 0x10));
    }
    case 0x40:
    {
        constexpr double scaling[] = {0, 3, 1.5, 6};
        return std::format(L"Attenuation {} dB, key scaling {} dB/octave", (value & 63) * 0.75, scaling[value >> 6]);
    }
    case 0x60: return std::format(L"Attack rate {}, decay rate {}", value >> 4, value & 15);
    case 0x80: return std::format(L"Sustain level {}, release rate {}", value >> 4, value & 15);
    default: return std::format(L"Waveform {}{}", value & 7, (value & 7) == 0 ? L" (sine)" : L"");
    }
}
