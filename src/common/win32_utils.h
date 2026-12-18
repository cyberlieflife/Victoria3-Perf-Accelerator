#pragma once

#include <windows.h>

#include <string>
#include <string_view>

namespace vic3::win32 {

std::wstring GetModulePath(HMODULE module = nullptr);

std::wstring GetModuleDirectory(HMODULE module = nullptr);

std::wstring GetModuleFileNameOnly(HMODULE module = nullptr);

std::wstring JoinPath(std::wstring_view left, std::wstring_view right);

bool IsExecutableName(std::wstring_view path, std::wstring_view expected);

bool EnsureDirectory(std::wstring_view path);

bool IsPathWithinRoot(std::wstring_view path, std::wstring_view root);

bool IsPathWithinRootFast(std::wstring_view path, std::wstring_view root);

}  // namespace vic3::win32
