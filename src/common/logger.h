#pragma once

#include <string>
#include <string_view>

namespace vic3::logging {

bool Initialize(const std::wstring& path);

void Write(std::string_view level, std::string_view message);

void WriteFormat(std::string_view level, const char* format, ...);

void Shutdown();

}  // namespace vic3::logging
