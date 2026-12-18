#include "common/win32_utils.h"

#include <shlobj.h>

#include <algorithm>
#include <cwchar>
#include <cwctype>
#include <iterator>

namespace vic3::win32 {

namespace {

constexpr DWORD kPathBufferChars = 32768;

std::wstring TrimTrailingSeparators(std::wstring value) {
    while (!value.empty() && (value.back() == L'\\' || value.back() == L'/')) {
        value.pop_back();
    }
    return value;
}

}  // namespace

std::wstring GetModulePath(HMODULE module) {
    wchar_t path[kPathBufferChars]{};
    const DWORD length = GetModuleFileNameW(module, path, static_cast<DWORD>(std::size(path)));
    if (length == 0 || length >= std::size(path)) {
        return {};
    }
    return std::wstring(path, length);
}

std::wstring GetModuleDirectory(HMODULE module) {
    std::wstring path = GetModulePath(module);
    const size_t slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return path;
    }
    path.resize(slash);
    return path;
}

std::wstring GetModuleFileNameOnly(HMODULE module) {
    std::wstring path = GetModulePath(module);
    const size_t slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

std::wstring JoinPath(std::wstring_view left, std::wstring_view right) {
    std::wstring result(left);
    if (!result.empty() && result.back() != L'\\' && result.back() != L'/') {
        result.push_back(L'\\');
    }
    result.append(right);
    return result;
}

bool IsExecutableName(std::wstring_view path, std::wstring_view expected) {
    const size_t slash = path.find_last_of(L"\\/");
    std::wstring_view name = slash == std::wstring_view::npos ? path : path.substr(slash + 1);
    return _wcsicmp(std::wstring(name).c_str(), std::wstring(expected).c_str()) == 0;
}

bool EnsureDirectory(std::wstring_view path) {
    std::wstring value = TrimTrailingSeparators(std::wstring(path));
    if (value.empty()) {
        return false;
    }
    if (CreateDirectoryW(value.c_str(), nullptr) != FALSE) {
        return true;
    }
    return GetLastError() == ERROR_ALREADY_EXISTS;
}

bool IsPathWithinRoot(std::wstring_view path, std::wstring_view root) {
    std::wstring normalizedRoot = TrimTrailingSeparators(std::wstring(root));
    if (normalizedRoot.empty() || path.size() < normalizedRoot.size()) {
        return false;
    }
    if (_wcsnicmp(std::wstring(path).c_str(), normalizedRoot.c_str(), normalizedRoot.size()) != 0) {
        return false;
    }
    if (path.size() == normalizedRoot.size()) {
        return true;
    }
    const wchar_t next = path[normalizedRoot.size()];
    return next == L'\\' || next == L'/';
}

bool IsPathWithinRootFast(std::wstring_view path, std::wstring_view root) {
    while (!root.empty() && (root.back() == L'\\' || root.back() == L'/')) {
        root.remove_suffix(1);
    }
    if (root.empty() || path.size() < root.size()) {
        return false;
    }
    if (_wcsnicmp(path.data(), root.data(), root.size()) != 0) {
        return false;
    }
    return path.size() == root.size() ||
        path[root.size()] == L'\\' || path[root.size()] == L'/';
}

}  // namespace vic3::win32
