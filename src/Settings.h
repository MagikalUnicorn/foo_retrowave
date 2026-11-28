#pragma once

#include <string>
#include <string_view>

unsigned selectedPort();
unsigned seekFadeMilliseconds();
bool isExtensionEnabled(std::string_view extension);
std::string enabledExtensions();
