#include <sdk/foobar2000-lite.h>
#include <sdk/componentversion.h>
#include <sdk/input_impl.h>
#include <sdk/input_file_type.h>
#include <sdk/archive.h>

#include "Credits.h"
#include "Playback.h"
#include "Settings.h"

#include <algorithm>
#include <cctype>
#include <ranges>

DECLARE_COMPONENT_VERSION(
    "RetroWave OPL3 Express",
    "0.3.19",
    componentCredits
);
VALIDATE_COMPONENT_FILENAME("foo_retrowave.dll");

namespace
{
    thread_local std::string_view fallbackProbePath;

    std::string companionPath(std::string_view path, std::string_view name)
    {
        if (name == "song.ins")
            return std::string(path.substr(0, path.find_last_of('.'))) + ".ins";
        const auto separator = path.find_last_of("/\\");
        return std::string(path.substr(0, separator == path.npos ? 0 : separator + 1)) + std::string(name);
    }

    std::vector<uint8_t> readCompanion(const char * path, std::string_view name, abort_callback & abort)
    {
        if (name.empty())
            return {};
        pfc::string8 archive, member, type, sidecar;
        if (foobar2000_io::archive_impl::g_parse_unpack_path_ex(path, archive, member, type))
        {
            const auto sibling = companionPath(member.c_str(), name);
            foobar2000_io::archive_impl::g_make_unpack_path(sidecar, archive, sibling.c_str(), type);
        }
        else
        {
            sidecar = companionPath(path, name).c_str();
        }

        try
        {
            file::ptr input;
            filesystem::g_open(input, sidecar, filesystem::open_mode_read, abort);
            const auto size = input->get_size_ex(abort);
            if (size > 4 * 1024 * 1024)
                throw exception_io_data("Instrument file exceeds the size limit");
            std::vector<uint8_t> bytes((size_t) size);
            input->read_object(bytes.data(), bytes.size(), abort);
            return bytes;
        }
        catch (const exception_io_not_found &)
        {
            return {};
        }
    }

    class RetroWaveInput : public input_stubs
    {
    public:
        static constexpr GUID pageGuid{0xf16c237b, 0xbaed, 0x4ddd, {0x8b, 0x37, 0x22, 0x81, 0xa5, 0xea, 0x43, 0x6c}};

        static GUID g_get_guid()
        {
            return {0xa47951cd, 0x95b0, 0x4560, {0xb3, 0xc9, 0x65, 0x46, 0x0a, 0xdf, 0x9c, 0x63}};
        }

        static const char * g_get_name() { return "RetroWave OPL3 Express"; }
        static GUID g_get_preferences_guid() { return pageGuid; }
        static bool g_is_our_content_type(const char *) { return false; }

        static bool g_is_our_path(const char *, const char * extension)
        {
            return isExtensionEnabled(extension);
        }

        void open(file::ptr hint, const char * path, t_input_open_reason reason, abort_callback & abort)
        {
            const auto suffix = pfc::string_extension(path);
            codec_ = suffix.c_str();
            if (!isExtensionEnabled(codec_))
                throw exception_io_unsupported_format();
            if (reason == input_open_info_write)
                throw exception_tagging_unsupported();
            if (reason == input_open_decode)
            {
                if (fallbackProbePath == path)
                    throw exception_io_unsupported_format();
                const auto error = playbackSerialFailure(path);
                if (!error.empty())
                    throw exception_io_data(error.c_str());
            }

            file_ = hint;
            input_open_file_helper(file_, path, reason, abort);
            const auto size = file_->get_size_ex(abort);
            if (size < 4 || size > 64 * 1024 * 1024)
                throw exception_io_data("Invalid music file size");

            auto song = std::make_shared<Song>();
            song->path = path;
            std::vector<uint8_t> bytes((size_t) size);
            file_->read_object(bytes.data(), bytes.size(), abort);

            std::ranges::transform(codec_, codec_.begin(), [](unsigned char ch) { return (char) std::tolower(ch); });
            const auto companion = readCompanion(path, oplCompanionName(codec_), abort);

            try
            {
                song->opl = readOplSong(bytes, codec_, companion);
            }
            catch (const std::exception & error)
            {
                throw exception_io_data(error.what());
            }

            if (!song->opl.frames)
                throw exception_io_data("The music file has no playable duration");

            song_ = std::move(song);
            std::ranges::transform(codec_, codec_.begin(), [](unsigned char ch) { return (char) std::toupper(ch); });
        }

        void get_info(file_info & info, abort_callback &)
        {
            info.set_length(duration());
            for (const auto & [name, value] : song_->opl.metadata)
                info.meta_set(name.c_str(), value.c_str());
            info.info_set("codec", codec_ == "VGZ" ? "VGM" : codec_.c_str());
            info.info_set_int("samplerate", OplSong::rate);
            info.info_set_int("channels", 2);
        }

        t_filestats2 get_stats2(uint32_t flags, abort_callback & abort)
        {
            return file_->get_stats2_(flags, abort);
        }

        void decode_initialize(unsigned flags, abort_callback & abort)
        {
            abort.check();
            if (!isExtensionEnabled(codec_))
                throw exception_io_unsupported_format();
            position_ = 0;

            // Opening the song already validates its register stream. An integrity check only needs its duration.
            if (flags & input_flag_testing_integrity)
                return;
            if (!(flags & input_flag_playback))
                throw exception_io_unsupported_feature("RetroWave plays through the board's analog output. Audio conversion and ReplayGain scanning require a software decoder.");

            playOnBoard(song_, selectedPort());
        }

        bool decode_run(audio_chunk & chunk, abort_callback & abort)
        {
            abort.check();
            const auto count = std::min<uint32_t>(2048, song_->opl.frames - position_);
            if (!count)
                return false;

            chunk.set_channels(2, audio_chunk::channel_config_stereo);
            chunk.set_srate(OplSong::rate);
            chunk.set_silence(count);
            position_ += count;
            return true;
        }

        void decode_seek(double seconds, abort_callback & abort)
        {
            abort.check();
            position_ = oplSample(std::clamp(seconds, 0., duration()));
        }

        bool decode_can_seek() { return true; }
        void retag(const file_info &, abort_callback &) { throw exception_tagging_unsupported(); }
        void remove_tags(abort_callback &) { throw exception_tagging_unsupported(); }

    private:
        double duration() const { return (double) song_->opl.frames / OplSong::rate; }

        file::ptr file_;
        std::shared_ptr<const Song> song_;
        std::string codec_;
        uint32_t position_ = 0;
    };

    class RetroWaveFileTypes : public input_file_type_v2
    {
    public:
        unsigned get_count() override { return enabledExtensions().empty() ? 0 : 1; }
        bool is_associatable(unsigned) override { return true; }

        void get_format_name(unsigned, pfc::string_base & out, bool plural) override
        {
            out = plural ? "RetroWave OPL music files" : "RetroWave OPL music file";
        }

        void get_extensions(unsigned, pfc::string_base & out) override
        {
            out = enabledExtensions().c_str();
        }
    };

    input_singletrack_factory_t<RetroWaveInput> inputFactory;
    service_factory_single_t<RetroWaveFileTypes> fileTypesFactory;
}

bool hasFallbackDecoder(const char * path, abort_callback & abort)
{
    // Use the input manager's normal decoder ordering while skipping RetroWave for this probe.
    pfc::autoScope restore;
    restore.toggle(fallbackProbePath, std::string_view(path));
    try
    {
        input_decoder::ptr decoder;
        input_entry::g_open_for_decoding(decoder, {}, path, abort);
        return decoder.is_valid();
    }
    catch (const std::exception &)
    {
        return false;
    }
}
