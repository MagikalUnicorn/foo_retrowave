// SPDX-License-Identifier: MIT
#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

using OplMetadata = std::vector<std::pair<std::string, std::string>>;

std::string_view trimTagText(std::string_view text);
std::string tagUtf8(std::wstring_view text);
std::string decodeLegacyTag(std::string_view text, unsigned codePage = 437);
void setOplTag(OplMetadata & metadata, std::string_view name, std::string value, bool append = false);
