#pragma once
// A small zip reader: takes one file out of a zip (stored or deflated, zip64 sizes too), with nothing outside the
// mod. Windows' tar.exe did this before, but Wine and Proton don't have it (issue #147).
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fm {

// The file in the zip (`data`, `size` bytes) whose name is `name` or ends in "/name" (any case) into `out`.
// false with `err` set when it isn't there or can't be read (its CRC is checked).
bool zip_extract(const uint8_t* data, size_t size, const std::string& name, std::vector<uint8_t>& out, std::string& err);

// Raw deflate data (no zlib header) into `out`. false when it is broken.
bool inflate_raw(const uint8_t* in, size_t len, std::vector<uint8_t>& out);

#ifdef _WIN32
// zip_extract from the zip file `zip` into the file `dest` (written whole, then moved into place).
bool unzip_file(const std::wstring& zip, const std::string& name, const std::wstring& dest, std::string& err);
#endif

} // namespace fm
