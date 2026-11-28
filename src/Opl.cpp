// SPDX-License-Identifier: MIT
#include "Opl.h"

#define ZLIB_CONST
#include <zlib.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <string>

namespace
{
    constexpr size_t maxInflatedBytes = 64 * 1024 * 1024;
    constexpr size_t maxTagBytes = 1024 * 1024;

    uint16_t le16(std::span<const uint8_t> bytes, size_t offset)
    {
        return (uint16_t) (bytes[offset] | (bytes[offset + 1] << 8));
    }

    uint32_t le32(std::span<const uint8_t> bytes, size_t offset)
    {
        return (uint32_t) le16(bytes, offset) | ((uint32_t) le16(bytes, offset + 2) << 16);
    }

    void readGd3(std::span<const uint8_t> file, size_t musicEnd, OplMetadata & metadata)
    {
        const auto offset = le32(file, 0x14);
        const uint64_t start = 0x14ull + offset;
        if (!offset || start < musicEnd || start + 12 > file.size())
            return;

        const auto tag = file.subspan(static_cast<size_t>(start));
        if (std::memcmp(tag.data(), "Gd3 ", 4) || le32(tag, 4) != 0x100)
            return;
        const auto length = le32(tag, 8);
        if (length > tag.size() - 12 || length > maxTagBytes || length % 2)
            return;

        const auto payload = tag.subspan(12, length);
        std::array<std::string, 11> fields;
        size_t cursor = 0;
        for (auto & field : fields)
        {
            std::wstring text;
            while (cursor < payload.size() && le16(payload, cursor) != 0)
            {
                text += static_cast<wchar_t>(le16(payload, cursor));
                cursor += 2;
            }
            if (cursor == payload.size())
                return;
            cursor += 2;
            field = trimTagText(tagUtf8(text));
        }

        constexpr const char * names[] = {"TITLE", "TITLE-JPN", "ALBUM", "ALBUM-JPN", "SYSTEM", "SYSTEM-JPN",
            "ARTIST", "ARTIST-JPN", "DATE", "ENCODED BY", "COMMENT"};
        for (size_t index = 0; index < 8; index += 2)
        {
            const auto & localized = fields[index + 1];
            const auto & primary = fields[index].empty() ? localized : fields[index];
            setOplTag(metadata, names[index], primary);
            if (localized != primary)
                setOplTag(metadata, names[index + 1], localized);
        }
        for (size_t index = 8; index < fields.size(); ++index)
            setOplTag(metadata, names[index], std::move(fields[index]));
    }

    std::optional<std::string_view> takeTagString(std::span<const uint8_t> & bytes, size_t limit = SIZE_MAX)
    {
        const auto text = bytes.first(std::min(bytes.size(), limit));
        const auto end = std::ranges::find(text, 0);
        if (end == text.end())
            return std::nullopt;
        const auto length = static_cast<size_t>(end - text.begin());
        bytes = bytes.subspan(length + 1);
        return std::string_view(reinterpret_cast<const char *>(text.data()), length);
    }

    void readImfFooter(std::span<const uint8_t> footer, OplMetadata & metadata)
    {
        if (footer.empty())
            return;
        if (footer[0] == 0x1a)
        {
            footer = footer.subspan(1);
            auto title = takeTagString(footer, 256);
            auto artist = takeTagString(footer, 256);
            auto comment = takeTagString(footer, 256);
            if (title && artist && comment)
            {
                setOplTag(metadata, "TITLE", decodeLegacyTag(*title));
                setOplTag(metadata, "ARTIST", decodeLegacyTag(*artist));
                setOplTag(metadata, "COMMENT", decodeLegacyTag(*comment));
            }
        }
        else if (footer.size() == 88 && footer[17] == 0 && footer[81] == 0)
        {
            const auto text = reinterpret_cast<const char *>(footer.data());
            if (std::ranges::find(metadata, "TITLE", &OplMetadata::value_type::first) == metadata.end())
                setOplTag(metadata, "TITLE", decodeLegacyTag({text + 2, 16}));
            setOplTag(metadata, "COMMENT", decodeLegacyTag({text + 18, 64}));
        }
    }

    std::vector<uint8_t> inflateVgm(std::span<const uint8_t> bytes)
    {
        z_stream stream{};
        stream.next_in = bytes.data();
        stream.avail_in = (uInt) bytes.size();
        if (inflateInit2(&stream, 16 + MAX_WBITS) != Z_OK)
            throw std::runtime_error("Cannot initialize VGZ decompression");

        struct Cleanup
        {
            z_stream & stream;
            ~Cleanup() { inflateEnd(&stream); }
        } cleanup{stream};

        std::vector<uint8_t> data;
        std::array<uint8_t, 32 * 1024> buffer;
        int result;
        do
        {
            stream.next_out = buffer.data();
            stream.avail_out = (uInt) buffer.size();
            result = inflate(&stream, Z_NO_FLUSH);
            if (result != Z_OK && result != Z_STREAM_END)
                throw std::runtime_error("Invalid or truncated VGZ data");

            const auto count = buffer.size() - stream.avail_out;
            if (count > maxInflatedBytes - data.size())
                throw std::runtime_error("Decompressed VGZ exceeds the size limit");
            data.insert(data.end(), buffer.begin(), buffer.begin() + count);
        } while (result != Z_STREAM_END);

        return data;
    }

    [[noreturn]] void unsupportedCommand(uint8_t command)
    {
        constexpr char hex[] = "0123456789ABCDEF";
        std::string message = "VGM command 0x";
        message += hex[command >> 4];
        message += hex[command & 15];
        throw std::runtime_error(message + " requires hardware beyond a single Yamaha OPL3");
    }

    OplSong readVgm(std::span<const uint8_t> bytes)
    {
        if (bytes.size() < 0x40 || std::memcmp(bytes.data(), "Vgm ", 4))
            throw std::runtime_error("Invalid VGM header");

        const uint32_t version = le32(bytes, 8);
        const auto dataOffset = version >= 0x150 ? le32(bytes, 0x34) : 0;
        const uint64_t start = dataOffset ? 0x34ull + dataOffset : 0x40;
        const auto eofOffset = le32(bytes, 4);
        const uint64_t end = eofOffset ? 4ull + eofOffset : bytes.size();
        if (start < 0x40 || start >= end || end > bytes.size())
            throw std::runtime_error("Invalid VGM data offsets");

        const uint32_t opl2Clock = start >= 0x54 ? le32(bytes, 0x50) : 0;
        const uint32_t opl3Clock = start >= 0x60 ? le32(bytes, 0x5c) : 0;
        const bool dualOpl2 = (opl2Clock & 0x40000000u) != 0;
        const bool stereoOpl2 = dualOpl2 && (opl2Clock & 0x80000000u);
        if (opl3Clock & 0x40000000u)
            throw std::runtime_error("VGM requires two YMF262 chips");

        OplSong song;
        song.writes.push_back({0, 0x105, 1});
        size_t offset = (size_t) start;
        uint64_t ticks = 0;
        uint16_t wait60 = 735, wait50 = 882;
        bool legacy = false, native = false;
        auto take = [&](size_t count) {
            if (count > end - offset)
                throw std::runtime_error("Truncated VGM command");
            const auto data = bytes.subspan(offset, count);
            offset += count;
            return data;
        };

        while (offset < end)
        {
            const uint8_t command = take(1)[0];
            if (command == 0x66)
            {
                song.frames = oplSample((double) ticks / 44100);
                readGd3(bytes.first(static_cast<size_t>(end)), offset, song.metadata);
                return song;
            }

            switch (command)
            {
            case 0x5a: case 0x5b: case 0xaa: case 0x5e: case 0x5f:
            {
                const auto data = take(2);
                const bool opl3 = command == 0x5e || command == 0x5f;
                const bool second = command == 0xaa || command == 0x5f;
                legacy |= !opl3;
                native |= opl3;
                if ((legacy && native) || (command == 0xaa && !dualOpl2))
                    unsupportedCommand(command);

                auto value = data[1];
                const auto address = data[0];
                if (!opl3)
                {
                    if ((address == 0x08 && (value & 0x80)) || (second && address == 0xbd && value))
                        throw std::runtime_error("VGM uses OPL features unavailable on one YMF262");

                    if (second && address < 0x20)
                        break; // The second bank has no independent timer or note-select registers.
                    if (second && address == 0xbd)
                        break;

                    value = legacyOplValue(address, value, stereoOpl2 ? (second ? 0x20 : 0x10) : 0x30);
                }

                if (song.writes.size() >= OplSong::maxWrites)
                    throw std::runtime_error("VGM has too many register writes");
                song.writes.push_back({oplSample((double) ticks / 44100),
                    (uint16_t) (address + (second ? 0x100 : 0)), value});
                break;
            }
            case 0x61: ticks += le16(take(2), 0); break;
            case 0x62: ticks += wait60; break;
            case 0x63: ticks += wait50; break;
            case 0x64:
            {
                const auto data = take(3);
                if (data[0] == 0x62)
                    wait60 = le16(data, 1);
                else if (data[0] == 0x63)
                    wait50 = le16(data, 1);
                else
                    throw std::runtime_error("Invalid VGM wait override");
                break;
            }
            default:
                if (command >= 0x70 && command <= 0x7f)
                    ticks += (command & 15) + 1;
                else
                    unsupportedCommand(command);
            }
        }

        throw std::runtime_error("VGM is missing its end command");
    }

    OplSong readImf(std::span<const uint8_t> bytes, std::string_view extension)
    {
        if (bytes.size() < 4)
            throw std::runtime_error("Invalid IMF data");

        OplSong song;
        if (bytes.size() >= 6 && !std::memcmp(bytes.data(), "ADLIB\1", 6))
        {
            bytes = bytes.subspan(6);
            for (const char * field : {"TITLE", "ALBUM"})
            {
                const auto text = takeTagString(bytes);
                if (!text)
                    throw std::runtime_error("Truncated ADLIB header metadata");
                if (text->size() <= maxTagBytes)
                    setOplTag(song.metadata, field, decodeLegacyTag(*text));
            }
            if (bytes.size() < 5)
                throw std::runtime_error("Truncated ADLIB header");
            const auto length = le32(bytes, 1);
            bytes = bytes.subspan(5);
            if (length && (length % 4 || length > bytes.size()))
                throw std::runtime_error("Invalid ADLIB register data length");
            if (length)
            {
                readImfFooter(bytes.subspan(length), song.metadata);
                bytes = bytes.first(length);
            }
        }
        else
        {
            if (extension == "adlib")
                throw std::runtime_error("Invalid ADLIB header");
            const uint16_t length = le16(bytes, 0);
            if (length && !(length % 4) && length <= bytes.size() - 2)
            {
                readImfFooter(bytes.subspan(2 + length), song.metadata);
                bytes = bytes.subspan(2, length);
            }
        }
        if (bytes.empty() || bytes.size() % 4)
            throw std::runtime_error("Incomplete IMF register record");

        if (bytes.size() / 4 >= OplSong::maxWrites)
            throw std::runtime_error("IMF has too many register writes");

        song.writes.push_back({0, 0x105, 1});
        const double rate = extension == "imf" ? 560 : 700;
        uint64_t ticks = 0;
        for (size_t offset = 0; offset < bytes.size(); offset += 4)
        {
            const auto address = bytes[offset];
            song.writes.push_back({oplSample((double) ticks / rate), address, legacyOplValue(address, bytes[offset + 1])});
            ticks += le16(bytes, offset + 2);
        }
        song.frames = oplSample((double) ticks / rate);
        return song;
    }
}

uint32_t oplSample(double seconds)
{
    const double sample = std::round(seconds * OplSong::rate);
    if (!(sample >= 0 && sample <= std::numeric_limits<uint32_t>::max()))
        throw std::runtime_error("OPL track duration exceeds the supported range");
    return (uint32_t) sample;
}

uint8_t legacyOplValue(uint8_t address, uint8_t value, uint8_t pan)
{
    if (address >= 0xc0 && address <= 0xc8)
        return (value & 0x0f) | pan;
    if (address >= 0xe0 && address <= 0xf5)
        return value & 3;
    return value;
}

OplSong readOplSong(std::span<const uint8_t> bytes, std::string_view extension, std::span<const uint8_t> companion)
{
    if (extension == "imf" || extension == "wlf" || extension == "adlib")
        return readImf(bytes, extension);
    if (extension == "opb")
        return readOpb(bytes);
    if (extension == "s98")
        return readS98(bytes);
    if (extension == "vgm" || extension == "vgz")
    {
        if (bytes.size() >= 2 && bytes[0] == 0x1f && bytes[1] == 0x8b)
            return readVgm(inflateVgm(bytes));
        return readVgm(bytes);
    }
    return readTrackerSong(bytes, extension, companion);
}

std::span<const OplWrite> OplCursor::through(uint32_t sample)
{
    const auto start = next_;
    while (next_ < song_.writes.size() && song_.writes[next_].sample <= sample)
        ++next_;
    return std::span<const OplWrite>(song_.writes).subspan(start, next_ - start);
}

std::optional<uint32_t> OplCursor::nextSample() const
{
    if (next_ == song_.writes.size())
        return std::nullopt;
    return song_.writes[next_].sample;
}

std::vector<OplWrite> OplCursor::seek(uint32_t sample, const OplRegisters & previous)
{
    next_ = 0;
    std::array<int, std::tuple_size_v<OplRegisters>> registers;
    registers.fill(-1);
    for (const auto & write : through(sample))
        registers[write.address] = write.value;

    std::vector<OplWrite> restore;
    auto emit = [&](uint16_t address) {
        if (registers[address] >= 0)
            restore.push_back({sample, address, (uint8_t) registers[address]});
        else if (previous[address] != 0)
            restore.push_back({sample, address, 0});
    };
    const auto isKey = [](uint16_t address) {
        const auto low = address & 0xff;
        return (low >= 0xb0 && low <= 0xb8) || address == 0xbd;
    };

    // Set the mode and operator routing before restoring channels. Start voices last.
    emit(0x105);
    emit(0x104);
    for (uint16_t address = 0; address < registers.size(); ++address)
        if (address != 0x104 && address != 0x105 && !isKey(address))
            emit(address);
    for (uint16_t address = 0; address < registers.size(); ++address)
        if (isKey(address))
            emit(address);

    return restore;
}
