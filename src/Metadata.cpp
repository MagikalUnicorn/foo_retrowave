// SPDX-License-Identifier: MIT
#include "Metadata.h"

#include <windows.h>

#include <algorithm>

std::string_view trimTagText(std::string_view text)
{
    text = text.substr(0, text.find('\0'));
    constexpr std::string_view whitespace = " \t\r\n";
    const auto first = text.find_first_not_of(whitespace);
    if (first == text.npos)
        return {};
    return text.substr(first, text.find_last_not_of(whitespace) - first + 1);
}

std::string tagUtf8(std::wstring_view text)
{
    if (text.empty())
        return {};
    const auto size = static_cast<int>(text.size());
    const int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), size, nullptr, 0, nullptr, nullptr);
    if (length == 0)
        return {};
    std::string utf8(length, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), size, utf8.data(), length, nullptr, nullptr);
    return utf8;
}

std::string decodeLegacyTag(std::string_view text, unsigned codePage)
{
    text = trimTagText(text);
    constexpr std::string_view bom = "\xef\xbb\xbf";
    if (text.starts_with(bom))
    {
        text.remove_prefix(bom.size());
        codePage = CP_UTF8;
    }
    if (text.empty())
        return {};

    const auto size = static_cast<int>(text.size());
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, nullptr, 0) != 0)
        return std::string(text);
    if (codePage == CP_UTF8)
        return {};

    const int length = MultiByteToWideChar(codePage, MB_ERR_INVALID_CHARS, text.data(), size, nullptr, 0);
    if (length == 0)
        return {};
    std::wstring wide(length, L'\0');
    MultiByteToWideChar(codePage, MB_ERR_INVALID_CHARS, text.data(), size, wide.data(), length);
    return tagUtf8(wide);
}

void setOplTag(OplMetadata & metadata, std::string_view name, std::string value, bool append)
{
    const auto text = trimTagText(value);
    if (text.empty())
        return;

    const auto field = std::ranges::find(metadata, name, &OplMetadata::value_type::first);
    if (field == metadata.end())
        metadata.emplace_back(name, text);
    else if (append)
    {
        field->second += '\n';
        field->second += text;
    }
    else
        field->second = text;
}
