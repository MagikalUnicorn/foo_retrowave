#pragma once

#include "Opl.h"

#include <memory>
#include <string>
#include <string_view>

namespace foobar2000_io { class abort_callback; }

struct Song
{
    std::string path;
    OplSong opl;
};

void playOnBoard(std::shared_ptr<const Song> song, unsigned port);
std::string playbackSerialFailure(std::string_view path);
bool hasFallbackDecoder(const char * path, foobar2000_io::abort_callback & abort);
void resetBoard(unsigned port);
