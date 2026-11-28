// SPDX-License-Identifier: MIT
#pragma once

#include "Metadata.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

struct OplWrite
{
    uint32_t sample;
    uint16_t address;
    uint8_t value;
};

using OplRegisters = std::array<uint8_t, 0x200>;

struct OplSong
{
    static constexpr uint32_t rate = 48000;
    static constexpr size_t maxWrites = 8 * 1024 * 1024;
    std::vector<OplWrite> writes;
    OplMetadata metadata;
    uint32_t frames = 0;
};

OplSong readOplSong(std::span<const uint8_t> bytes, std::string_view extension, std::span<const uint8_t> companion = {});
OplSong readTrackerSong(std::span<const uint8_t> bytes, std::string_view extension, std::span<const uint8_t> companion);
OplSong readOpb(std::span<const uint8_t> bytes);
OplSong readS98(std::span<const uint8_t> bytes);
std::string trackerExtensions();
std::string_view oplCompanionName(std::string_view extension);
uint32_t oplSample(double seconds);
uint8_t legacyOplValue(uint8_t address, uint8_t value, uint8_t pan = 0x30);

class OplCursor
{
public:
    explicit OplCursor(const OplSong & song) : song_(song) { }
    std::optional<uint32_t> nextSample() const;
    std::span<const OplWrite> through(uint32_t sample);
    std::vector<OplWrite> seek(uint32_t sample, const OplRegisters & previous = {});

private:
    const OplSong & song_;
    size_t next_ = 0;
};
