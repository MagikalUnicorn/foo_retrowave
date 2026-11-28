// SPDX-License-Identifier: MIT
#include "Opl.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <ranges>
#include <stdexcept>

namespace
{
    class CaptureReader
    {
    public:
        explicit CaptureReader(std::span<const uint8_t> bytes) : bytes_(bytes) { }

        std::span<const uint8_t> take(size_t count)
        {
            if (count > bytes_.size())
                throw std::runtime_error("Truncated OPL capture");
            const auto result = bytes_.first(count);
            bytes_ = bytes_.subspan(count);
            return result;
        }

        uint8_t byte() { return take(1)[0]; }
        bool empty() const { return bytes_.empty(); }
        size_t remaining() const { return bytes_.size(); }

        uint32_t bigEndian(size_t width)
        {
            uint32_t value = 0;
            for (const auto item : take(width))
                value = (value << 8) | item;
            return value;
        }

        uint64_t variableInteger(unsigned width, bool fullLastByte)
        {
            uint64_t value = 0;
            for (unsigned i = 0; i < width; ++i)
            {
                const auto item = byte();
                if (fullLastByte && i + 1 == width)
                    return value | (uint64_t(item) << (7 * i));
                value |= uint64_t(item & 0x7f) << (7 * i);
                if (!(item & 0x80))
                    return value;
            }
            throw std::runtime_error("Invalid OPL capture wait value");
        }

    private:
        std::span<const uint8_t> bytes_;
    };

    void emit(OplSong & song, uint32_t sample, unsigned address, uint8_t data)
    {
        if (address >= 0x200 || song.writes.size() >= OplSong::maxWrites)
            throw std::runtime_error("OPL capture exceeds the chip or register-write limits");
        song.writes.push_back({sample, (uint16_t) address, data});
    }

    void readS98Tags(std::span<const uint8_t> bytes, OplMetadata & metadata)
    {
        constexpr std::string_view signature = "[S98]";
        const std::string_view raw(reinterpret_cast<const char *>(bytes.data()), bytes.size());
        if (!raw.starts_with(signature) || raw.size() > 1024 * 1024)
            return;

        const auto text = decodeLegacyTag(raw.substr(signature.size()), 932);
        constexpr std::string_view fields[] = {"TITLE", "ARTIST", "ALBUM", "GAME", "SYSTEM", "DATE", "GENRE",
            "COMMENT", "COPYRIGHT", "ENCODED BY", "COMPOSER", "TRACKNUMBER", "ALBUM ARTIST"};
        for (const auto part : std::string_view(text) | std::views::split('\n'))
        {
            const std::string_view line(part.begin(), part.end());
            const auto equals = line.find('=');
            if (equals == line.npos)
                continue;

            std::string name(trimTagText(line.substr(0, equals)));
            std::ranges::transform(name, name.begin(), [](unsigned char ch) { return static_cast<char>(std::toupper(ch)); });
            if (name == "YEAR")
                name = "DATE";
            if (name == "S98BY")
                name = "ENCODED BY";
            if (std::ranges::find(fields, name) != std::end(fields))
                setOplTag(metadata, name, std::string(line.substr(equals + 1)), true);
        }

        const auto fieldName = &OplMetadata::value_type::first;
        const auto game = std::ranges::find(metadata, std::string_view("GAME"), fieldName);
        if (game != metadata.end() && std::ranges::find(metadata, std::string_view("ALBUM"), fieldName) == metadata.end())
            setOplTag(metadata, "ALBUM", game->second);
    }

    void opbCommand(CaptureReader & input, OplSong & song, uint32_t sample, unsigned bank,
        std::span<const uint8_t> instruments)
    {
        const unsigned reg = input.byte();
        if (reg == 0xd0 || reg == 0xd1)
        {
            const auto index = input.variableInteger(4, true);
            const auto flags = input.byte();
            const auto mask = input.byte();
            const unsigned channel = flags & 31;
            if (channel >= 18 || index >= instruments.size() / 9)
                throw std::runtime_error("Invalid OPB instrument or channel index");
            const auto instrument = instruments.subspan((size_t) index * 9, 9);
            const unsigned port = channel / 9 * 0x100;
            const unsigned voice = channel % 9;
            const unsigned modulator = voice / 3 * 8 + voice % 3;
            const bool play = reg == 0xd1;
            const auto low = play ? input.byte() : 0;
            const auto high = play ? input.byte() : 0;
            if (flags & 0x80)
                emit(song, sample, port + 0xc0 + voice, instrument[0]);
            if (flags & 0x20)
                emit(song, sample, port + 0x40 + modulator, input.byte());
            if (flags & 0x40)
                emit(song, sample, port + 0x43 + modulator, input.byte());
            constexpr std::array registers{0x20, 0x60, 0x80, 0xe0, 0x23, 0x63, 0x83, 0xe3};
            for (size_t bit = 0; bit < registers.size(); ++bit)
                if (mask & (1u << bit))
                    emit(song, sample, port + registers[bit] + modulator, instrument[bit + 1]);
            if (play)
            {
                emit(song, sample, port + 0xa0 + voice, (uint8_t) low);
                emit(song, sample, port + 0xb0 + voice, (uint8_t) high);
            }
        }
        else if (reg >= 0xd7 && reg <= 0xdf)
        {
            const unsigned voice = reg - 0xd7;
            const unsigned modulator = voice / 3 * 8 + voice % 3;
            const auto low = input.byte();
            const auto high = input.byte();
            if (high & 0x40)
                emit(song, sample, bank + 0x40 + modulator, input.byte());
            if (high & 0x80)
                emit(song, sample, bank + 0x43 + modulator, input.byte());
            emit(song, sample, bank + 0xa0 + voice, low);
            emit(song, sample, bank + 0xb0 + voice, high & 0x3f);
        }
        else
            emit(song, sample, bank + reg, input.byte());
    }
}

OplSong readOpb(std::span<const uint8_t> bytes)
{
    if (bytes.size() < 8 || std::memcmp(bytes.data(), "OPBin1\0", 7))
        throw std::runtime_error("Expected an OPB version 1 capture");
    CaptureReader input(bytes.subspan(8));
    OplSong song;
    uint64_t elapsed = 0;
    if (bytes[7] == 1)
    {
        while (!input.empty())
        {
            elapsed += input.bigEndian(2);
            const unsigned address = input.bigEndian(2);
            emit(song, oplSample((double) elapsed / 1000), address, input.byte());
        }
    }
    else if (bytes[7] == 0)
    {
        const auto length = input.bigEndian(4);
        const auto count = input.bigEndian(4);
        const auto chunks = input.bigEndian(4);
        if (length != bytes.size() || count > (bytes.size() - 20) / 9)
            throw std::runtime_error("Invalid OPB capture length or instrument table");
        const auto instruments = input.take(size_t(count) * 9);
        for (uint32_t chunk = 0; chunk < chunks; ++chunk)
        {
            elapsed += input.variableInteger(4, true);
            const auto sample = oplSample((double) elapsed / 1000);
            const auto low = input.variableInteger(4, true);
            const auto high = input.variableInteger(4, true);
            for (uint64_t i = 0; i < low; ++i)
                opbCommand(input, song, sample, 0, instruments);
            for (uint64_t i = 0; i < high; ++i)
                opbCommand(input, song, sample, 0x100, instruments);
        }
        if (!input.empty())
            throw std::runtime_error("OPB capture contains trailing command data");
    }
    else
        throw std::runtime_error("Unknown OPB capture encoding");
    if (song.writes.empty())
        throw std::runtime_error("OPB capture has no register writes");
    song.frames = oplSample((double) (elapsed + 1) / 1000);
    return song;
}

OplSong readS98(std::span<const uint8_t> bytes)
{
    if (bytes.size() < 48 || std::memcmp(bytes.data(), "S983", 4))
        throw std::runtime_error("Expected an S98 version 3 capture with an OPL device");
    const auto field = [&](size_t offset) {
        const auto data = bytes.subspan(offset, 4);
        return uint32_t(data[0]) | (uint32_t(data[1]) << 8) | (uint32_t(data[2]) << 16) | (uint32_t(data[3]) << 24);
    };
    const auto chip = field(0x20);
    if (field(0x1c) != 1 || chip < 7 || chip > 9)
        throw std::runtime_error("S98 capture requires hardware beyond a single Yamaha OPL3");
    const auto start = field(0x14);
    if (field(0x0c) || start < 48 || start >= bytes.size())
        throw std::runtime_error("Invalid or compressed S98 command stream");

    const auto numerator = field(4);
    const auto denominator = field(8);
    const double tickSeconds = (numerator ? numerator : 10) / (double) (denominator ? denominator : 1000);
    const bool native = chip == 9;
    CaptureReader input(bytes.subspan(start));
    OplSong song;
    if (!native)
        emit(song, 0, 0x105, 1);
    uint64_t ticks = 0;
    while (!input.empty())
    {
        const auto command = input.byte();
        if (command == 0xfd)
        {
            song.frames = oplSample(ticks * tickSeconds);
            const auto tag = field(0x10);
            if (tag >= bytes.size() - input.remaining() && tag < bytes.size())
                readS98Tags(bytes.subspan(tag), song.metadata);
            return song;
        }
        if (command == 0xff)
            ++ticks;
        else if (command == 0xfe)
            ticks += 2 + input.variableInteger(5, false);
        else if (command == 0 || (native && command == 1))
        {
            const auto reg = input.byte();
            const auto data = input.byte();
            if (!native && reg == 8 && (data & 0x80))
                throw std::runtime_error("S98 capture uses an OPL feature unavailable on YMF262");
            emit(song, oplSample(ticks * tickSeconds), command * 0x100 + reg, native ? data : legacyOplValue(reg, data));
        }
        else
            throw std::runtime_error("S98 command requires an additional chip or port");
    }
    throw std::runtime_error("S98 capture is missing its end command");
}
