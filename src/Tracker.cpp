// SPDX-License-Identifier: MIT
#include "Opl.h"

#include <a2m.h>
#include <adl.h>
#include <adplug.h>
#include <adtrack.h>
#include <amd.h>
#include <bam.h>
#include <binstr.h>
#include <bmf.h>
#include <cff.h>
#include <cmf.h>
#include <cmfmcsop.h>
#include <coktel.h>
#include <d00.h>
#include <dfm.h>
#include <dmo.h>
#include <dro.h>
#include <dro2.h>
#include <dtm.h>
#include <flash.h>
#include <fmc.h>
#include <got.h>
#include <herad.h>
#include <hsc.h>
#include <hsp.h>
#include <hybrid.h>
#include <hyp.h>
#include <ksm.h>
#include <lds.h>
#include <mad.h>
#include <mkj.h>
#include <msc.h>
#include <mtk.h>
#include <mtr.h>
#include <pis.h>
#include <plx.h>
#include <psi.h>
#include <rad2.h>
#include <rat.h>
#include <raw.h>
#include <rix.h>
#include <rol.h>
#include <s3m.h>
#include <sa2.h>
#include <sng.h>
#include <sop.h>
#include <u6m.h>
#include <xsm.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <stdexcept>

// The component runs the individual replayers with no external AdPlug database.
CAdPlugDatabase * CAdPlug::database = nullptr;

namespace
{
    enum class OplMode { legacy, dualLegacy, native };

    struct Format
    {
        std::string_view extension;
        CPlayer * (*factory)(Copl *);
        OplMode mode = OplMode::legacy;
    };

    // Register the file replayers individually so the MIDI renderer and unrelated cores stay out of the DLL.
    constexpr Format formats[] = {
        {"a2m", Ca2mLoader::factory}, {"adl", CcoktelPlayer::factory}, {"adl", CadlPlayer::factory},
        {"agd", CheradPlayer::factory, OplMode::native},
        {"amd", CamdLoader::factory}, {"bam", CbamPlayer::factory}, {"bmf", CxadbmfPlayer::factory},
        {"cff", CcffLoader::factory}, {"cmf", CcmfPlayer::factory}, {"cmf", CcmfmacsoperaPlayer::factory},
        {"d00", Cd00Player::factory}, {"dfm", CdfmLoader::factory}, {"dmo", CdmoLoader::factory},
        {"dro", CdroPlayer::factory}, {"dro", Cdro2Player::factory}, {"dtm", CdtmLoader::factory},
        {"got", CgotPlayer::factory}, {"ha2", CheradPlayer::factory, OplMode::native}, {"hsc", ChscPlayer::factory},
        {"hsp", ChspLoader::factory}, {"hsq", CheradPlayer::factory, OplMode::native}, {"ksm", CksmPlayer::factory},
        {"ld0", CldsPlayer::factory}, {"lds", CldsPlayer::factory}, {"m", Cu6mPlayer::factory},
        {"mad", CmadLoader::factory}, {"mkf", CrixPlayer::factory}, {"mkj", CmkjPlayer::factory},
        {"msc", CmscPlayer::factory}, {"mtk", CmtkLoader::factory}, {"mtr", CmtrLoader::factory},
        {"pis", CpisPlayer::factory}, {"plx", CplxPlayer::factory}, {"rac", CrawPlayer::factory},
        {"rad", Crad2Player::factory}, {"raw", CrawPlayer::factory}, {"rix", CrixPlayer::factory},
        {"rol", CrolPlayer::factory}, {"s3m", Cs3mPlayer::factory}, {"sa2", Csa2Loader::factory},
        {"sat", Csa2Loader::factory}, {"sdb", CheradPlayer::factory, OplMode::native}, {"sng", CsngPlayer::factory},
        {"sng", CadtrackLoader::factory}, {"sng", CfmcLoader::factory}, {"sop", CsopPlayer::factory, OplMode::native},
        {"sqx", CheradPlayer::factory, OplMode::native}, {"xad", CxadbmfPlayer::factory}, {"xad", CxadflashPlayer::factory},
        {"xad", CxadhybridPlayer::factory}, {"xad", CxadhypPlayer::factory}, {"xad", CxadpsiPlayer::factory},
        {"xad", CxadratPlayer::factory}, {"xms", CamdLoader::factory}, {"xsm", CxsmPlayer::factory},
    };

    unsigned word(std::span<const uint8_t> bytes, size_t offset)
    {
        return bytes[offset] | (bytes[offset + 1] << 8);
    }

    std::string captureTag(std::span<const uint8_t> & footer, size_t width)
    {
        const auto text = footer.first(std::min(footer.size(), width));
        const size_t length = std::ranges::find(text, 0) - text.begin();
        footer = footer.subspan(length);
        if (!footer.empty() && footer.front() == 0)
            footer = footer.subspan(1);
        return length ? decodeLegacyTag({reinterpret_cast<const char *>(text.data()), length}) : std::string();
    }

    void readCaptureFooter(std::span<const uint8_t> footer, bool raw, OplMetadata & metadata)
    {
        if (footer.empty())
            return;
        const auto marker = footer.front();
        footer = footer.subspan(1);
        if (raw && marker == 0)
        {
            setOplTag(metadata, "COMMENT", captureTag(footer, 1023));
            return;
        }
        if (marker != 0x1a)
            return;

        setOplTag(metadata, "TITLE", captureTag(footer, 40));
        if (!footer.empty() && footer.front() == 0x1b)
        {
            footer = footer.subspan(1);
            setOplTag(metadata, "ARTIST", captureTag(footer, 40));
        }
        else if (raw && !footer.empty() && footer.front() >= 0x20)
        {
            setOplTag(metadata, "ARTIST", captureTag(footer, 60));
            setOplTag(metadata, "COMMENT", captureTag(footer, 1023));
            return;
        }
        if (!footer.empty() && footer.front() == 0x1c)
        {
            footer = footer.subspan(1);
            setOplTag(metadata, "COMMENT", captureTag(footer, 1023));
        }
    }

    std::span<const uint8_t> splitCaptureFooter(std::span<const uint8_t> bytes, bool raw, OplMetadata & metadata)
    {
        if (raw)
        {
            for (size_t offset = 10; offset + 1 < bytes.size(); offset += 2)
            {
                const auto value = bytes[offset];
                const auto reg = bytes[offset + 1];
                if (value == 0xff && reg == 0xff)
                {
                    readCaptureFooter(bytes.subspan(offset + 2), true, metadata);
                    return bytes.first(offset + 2);
                }
                if (reg == 2 && value == 0)
                    offset += 2;
            }
            return bytes;
        }

        if (bytes.size() < 24)
            return bytes;
        const bool modern = word(bytes, 8) == 2;
        const size_t lengthOffset = modern ? 12 : 16;
        const uint64_t length = word(bytes, lengthOffset) | (uint64_t(word(bytes, lengthOffset + 2)) << 16);
        const size_t start = modern ? 26 + bytes[25] : (bytes[21] && bytes[22] && bytes[23] ? 21 : 24);
        const uint64_t end = start + length * (modern ? 2 : 1);
        if (end > bytes.size())
            return bytes;
        const auto footer = bytes.subspan(static_cast<size_t>(end));
        if (footer.size() >= 3 && footer[0] == 0xff && footer[1] == 0xff)
            readCaptureFooter(footer.subspan(2), false, metadata);
        return bytes.first(static_cast<size_t>(end));
    }

    class MemoryFile : public CFileProvider
    {
    public:
        MemoryFile(std::string_view name, std::span<const uint8_t> bytes,
            std::string_view companionName, std::span<const uint8_t> companion)
            : name_(name), bytes_(bytes), companionName_(companionName), companion_(companion) { }

        binistream * open(std::string name) const override
        {
            const auto data = name == name_ ? bytes_ : name == companionName_ ? companion_ : std::span<const uint8_t>{};
            if (data.empty())
                return nullptr;
            auto file = std::make_unique<binisstream>(const_cast<uint8_t *>(data.data()), (unsigned long) data.size());
            file->setFlag(binio::BigEndian, false);
            file->setFlag(binio::FloatIEEE);
            return file.release();
        }

        void close(binistream * file) const override { delete file; }

    private:
        std::string_view name_;
        std::span<const uint8_t> bytes_;
        std::string_view companionName_;
        std::span<const uint8_t> companion_;
    };

    class Recorder : public Copl
    {
    public:
        Recorder(OplSong & song, OplMode mode) : song_(song), mode_(mode) { currType = TYPE_OPL3; }

        void init() override
        {
            setchip(0);
            append(0x105, mode_ != OplMode::native);
        }

        void write(int reg, int value) override
        {
            if (reg < 0 || reg > 255)
                throw std::runtime_error("Invalid OPL register in tracker song");
            if (mode_ == OplMode::legacy && currChip)
                return;
            if (mode_ == OplMode::dualLegacy && currChip && reg == 0xbd && value)
                throw std::runtime_error("The capture needs a second OPL rhythm engine");
            if (mode_ == OplMode::dualLegacy && currChip && (reg < 0x20 || reg == 0xbd))
                return;
            const auto pan = mode_ == OplMode::dualLegacy ? (currChip ? 0x20 : 0x10) : 0x30;
            append((uint16_t) (reg + currChip * 0x100),
                mode_ == OplMode::native ? (uint8_t) value : legacyOplValue((uint8_t) reg, (uint8_t) value, (uint8_t) pan));
        }

        uint32_t sample = 0;

    private:
        void append(uint16_t address, uint8_t value)
        {
            if (song_.writes.size() >= OplSong::maxWrites)
                throw std::runtime_error("Tracker song has too many register writes");
            song_.writes.push_back({sample, address, value});
        }

        OplSong & song_;
        OplMode mode_;
    };

    void validateLds(std::span<const uint8_t> bytes, size_t instrumentSize)
    {
        if (bytes.size() < 19 || bytes[0] > 2 || !word(bytes, 1) || !bytes[4])
            throw std::runtime_error("Invalid LOUDNESS header");

        const auto instruments = word(bytes, 15);
        const size_t orderOffset = 17 + instruments * instrumentSize;
        if (!instruments || instruments > 64 || orderOffset + 2 > bytes.size())
            throw std::runtime_error("Invalid LOUDNESS instrument table");
        for (unsigned instrument = 0; instrument < instruments; ++instrument)
            if ((bytes[17 + instrument * instrumentSize + 20] & 15) > 12)
                throw std::runtime_error("Invalid LOUDNESS arpeggio length");

        const auto orders = word(bytes, orderOffset);
        const auto patternData = orderOffset + 2 + orders * 27 + 2;
        if (!orders || orders > 256 || patternData + 2 > bytes.size())
            throw std::runtime_error("Invalid LOUDNESS position table");

        const unsigned patternLength = bytes[4];
        for (size_t position = orderOffset + 2; position < patternData - 2; position += 3)
        {
            size_t next = patternData + (word(bytes, position) & ~1u);
            const unsigned transpose = bytes[position + 2];
            const auto patchShift = (transpose & 0x80) ? transpose & 0x7f : 0;
            for (unsigned row = 0; row < patternLength && next + 1 < bytes.size(); ++row, next += 2)
            {
                const unsigned command = bytes[next + 1];
                const unsigned argument = bytes[next];
                if (command == 0x80)
                    row += argument;
                else if (command == 0xfc || command == 0xfa || command == 0xf9)
                    break;
                else if ((command || argument) && command < 0x80 && ((argument + patchShift) & 63) >= instruments)
                    throw std::runtime_error("LOUDNESS pattern selects a missing instrument");
            }
        }
    }

    OplMode droMode(std::span<const uint8_t> bytes)
    {
        if (bytes.size() < 21 || std::memcmp(bytes.data(), "DBRAWOPL", 8))
            throw std::runtime_error("Invalid DOSBox OPL capture header");
        const unsigned major = word(bytes, 8);
        const unsigned minor = word(bytes, 10);
        if (!((major == 0 && minor == 1) || (major == 2 && minor == 0)))
            throw std::runtime_error("Unsupported DOSBox OPL capture version");
        if (major == 2)
        {
            const uint64_t pairs = word(bytes, 12) | (uint64_t(word(bytes, 14)) << 16);
            if (bytes.size() < 26 || bytes[25] > 128 || 26 + bytes[25] + pairs * 2 > bytes.size())
                throw std::runtime_error("Truncated DOSBox OPL capture");
        }
        const auto hardware = bytes[20];
        if (hardware == 0)
            return OplMode::legacy;
        if (hardware > 2)
            throw std::runtime_error("The capture requires unsupported OPL hardware");
        return hardware == (major == 2 ? 1 : 2) ? OplMode::dualLegacy : OplMode::native;
    }

    OplMode rawMode(std::span<const uint8_t> bytes)
    {
        if (bytes.size() < 12 || std::memcmp(bytes.data(), "RAWADATA", 8))
            throw std::runtime_error("Invalid Rdos AdLib Capture header");
        bool second = false;
        bool usesSecond = false;
        for (size_t offset = 10; offset + 1 < bytes.size(); offset += 2)
        {
            const auto value = bytes[offset];
            const auto reg = bytes[offset + 1];
            if (reg == 0xff && value == 0xff)
                break;
            if (reg == 2 && !value)
                offset += 2;
            else if (reg == 2 && value <= 2)
            {
                second = value == 2;
                usesSecond |= second;
            }
            else if (second && reg == 5 && (value & 1))
                return OplMode::native;
        }
        return usesSecond ? OplMode::dualLegacy : OplMode::legacy;
    }

    void validateS3m(std::span<const uint8_t> bytes)
    {
        if (bytes.size() < 96 || std::memcmp(bytes.data() + 44, "SCRM", 4))
            throw std::runtime_error("Invalid Scream Tracker module header");
        const size_t table = 96 + word(bytes, 32);
        const size_t instruments = word(bytes, 34);
        const size_t patterns = word(bytes, 36);
        if (table + (instruments + patterns) * 2 > bytes.size())
            throw std::runtime_error("Invalid Scream Tracker table");
        for (size_t index = 0; index < instruments; ++index)
        {
            const size_t offset = size_t(word(bytes, table + index * 2)) * 16;
            if (offset && offset + 80 > bytes.size())
                throw std::runtime_error("Truncated Scream Tracker instrument");
            if (offset && bytes[offset] == 1)
                throw std::runtime_error("This S3M module requires PCM sample playback");
        }
    }

    void validateKsm(std::span<const uint8_t> bytes)
    {
        if (bytes.size() < 82)
            throw std::runtime_error("Missing Ken Silverman Music header");
        const size_t end = 82 + size_t(word(bytes, 80)) * 4;
        if (end == 82 || end > bytes.size())
            throw std::runtime_error("Invalid Ken Silverman Music note table");
        unsigned lastTick = 0;
        size_t simultaneous = 0;
        for (size_t offset = 82; offset < end; offset += 4)
        {
            const unsigned track = bytes[offset + 1] & 15;
            const unsigned quantization = bytes[16 + track];
            if (!quantization || quantization > 240)
                throw std::runtime_error("Invalid Ken Silverman Music quantization");
            const unsigned divisor = 240 / quantization;
            const unsigned tick = (word(bytes, offset + 1) >> 4) | (unsigned(bytes[offset + 3]) << 12);
            const unsigned scheduled = ((tick + divisor / 2) / divisor) * divisor;
            if (scheduled > lastTick)
            {
                simultaneous = 0;
                lastTick = scheduled;
            }
            if (++simultaneous > 96)
                throw std::runtime_error("Too many simultaneous Ken Silverman Music notes");
        }
    }

    uint32_t playTracker(CPlayer & player, Recorder & recorder, bool loudness)
    {
        double seconds = 0;
        constexpr double maxDuration = 1800;
        for (size_t updates = 0;; ++updates)
        {
            if (loudness && player.getorder() >= player.getorders())
                break;
            const bool playing = player.update();
            const auto refresh = player.getrefresh();
            if (!(refresh > 0 && std::isfinite(refresh)))
                throw std::runtime_error("Invalid tracker playback rate");
            seconds += 1.0 / refresh;
            if (!playing)
                break;
            if (seconds >= maxDuration || updates >= 2'000'000)
                throw std::runtime_error("Tracker song exceeds the playback limits");
            recorder.sample = oplSample(seconds);
        }
        return oplSample(seconds);
    }
}

std::string trackerExtensions()
{
    std::string extensions;
    std::string_view previous;
    for (const auto & format : formats)
    {
        if (format.extension == previous)
            continue;
        if (!extensions.empty())
            extensions += ';';
        extensions += format.extension;
        previous = format.extension;
    }
    return extensions;
}

std::string_view oplCompanionName(std::string_view extension)
{
    if (extension == "ksm")
        return "insts.dat";
    if (extension == "rol")
        return "standard.bnk";
    if (extension == "sng")
        return "song.ins";
    return {};
}

OplSong readTrackerSong(std::span<const uint8_t> bytes, std::string_view extension, std::span<const uint8_t> companion)
{
    const bool loudness = extension == "lds" || extension == "ld0";
    auto captureMode = OplMode::legacy;
    if (extension == "rad")
    {
        if (bytes.size() < 18 || (bytes[16] != 0x10 && bytes[16] != 0x21))
            throw std::runtime_error("Expected a RAD 1.0 or 2.1 song");
        if (bytes[16] == 0x21)
            captureMode = OplMode::native;
    }
    else if (loudness)
        validateLds(bytes, extension == "ld0" ? 40 : 46);
    else if (extension == "dro")
        captureMode = droMode(bytes);
    else if (extension == "raw" || extension == "rac")
        captureMode = rawMode(bytes);
    else if (extension == "s3m")
        validateS3m(bytes);
    else if (extension == "ksm")
        validateKsm(bytes);

    const auto name = "song." + std::string(extension);
    const auto companionName = oplCompanionName(extension);
    const bool raw = extension == "raw" || extension == "rac";
    const bool capture = raw || extension == "dro";
    OplMetadata metadata;
    if (capture)
        bytes = splitCaptureFooter(bytes, raw, metadata);
    const MemoryFile file(name, bytes, companionName, companion);
    for (const auto & format : formats)
    {
        if (format.extension != extension)
            continue;
        OplSong song;
        const auto mode = format.mode == OplMode::native ? format.mode : captureMode;
        Recorder recorder(song, mode);
        recorder.init();
        const std::unique_ptr<CPlayer> player(format.factory(&recorder));
        if (!player->load(name, file))
            continue;
        song.frames = playTracker(*player, recorder, loudness);
        if (capture)
            song.metadata = std::move(metadata);
        else
        {
            setOplTag(song.metadata, "TITLE", decodeLegacyTag(player->gettitle()));
            if (extension != "dmo") // AdPlug supplies a fixed credit for DMO files, which carry no author tag.
                setOplTag(song.metadata, "ARTIST", decodeLegacyTag(player->getauthor()));
            setOplTag(song.metadata, "COMMENT", decodeLegacyTag(player->getdesc()));
        }
        return song;
    }
    if (companion.empty() && (extension == "ksm" || extension == "rol"))
        throw std::runtime_error("This song needs " + std::string(companionName) + " in the same folder");
    throw std::runtime_error("Invalid or unsupported " + std::string(extension) + " song");
}
