#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace gmhfr {

// Lower-case hex SHA-256 of `len` bytes.
std::string Sha256Hex(const std::uint8_t* data, std::size_t len);
// SHA-256 of a whole file; empty string when it cannot be read.
std::string Sha256File(const std::string& path);

} // namespace gmhfr
