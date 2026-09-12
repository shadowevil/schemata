#pragma once

#include <cstdint>
#include <format>
#include <string>
#include <string_view>

namespace schemata::detail {

/// FNV-1a, 64-bit, rendered as sixteen hex digits.
///
/// Chosen for being short, dependency-free and stable across platforms and
/// runs. Nothing here is a security primitive: these hashes decide whether
/// something has changed since it was last looked at, and a collision costs
/// a skipped check rather than a wrong answer.
///
/// Every `add()` ends with a separator byte, so that `{"ab", "c"}` and
/// `{"a", "bc"}` do not hash alike -- which matters when the pieces are
/// names that sit next to each other in a schema.
class Fnv1a {
public:
    Fnv1a& add(std::string_view text) {
        for (const char c : text) {
            value_ ^= static_cast<unsigned char>(c);
            value_ *= prime;
        }
        value_ ^= 0xFFu;
        value_ *= prime;
        return *this;
    }

    [[nodiscard]] std::uint64_t value() const noexcept { return value_; }

    [[nodiscard]] std::string hex() const { return std::format("{:016x}", value_); }

private:
    static constexpr std::uint64_t offset = 1469598103934665603ULL;
    static constexpr std::uint64_t prime  = 1099511628211ULL;

    std::uint64_t value_ = offset;
};

} // namespace schemata::detail
