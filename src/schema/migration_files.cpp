#include <schemata/schema/migration_files.h>

#include <algorithm>
#include <cstddef>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <schemata/core/error.h>
#include <schemata/core/hash.h>
#include <schemata/sql/script.h>

namespace schemata {
namespace {

constexpr std::string_view byte_order_mark = "\xEF\xBB\xBF";

[[nodiscard]] char lower(char c) noexcept {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

[[nodiscard]] std::string lowered(std::string_view text) {
    std::string out(text);
    std::ranges::transform(out, out.begin(), lower);
    return out;
}

[[nodiscard]] std::string_view trimmed(std::string_view text) noexcept {
    constexpr std::string_view blanks = " \t\r\n\f\v";
    const auto                 first  = text.find_first_not_of(blanks);
    if (first == std::string_view::npos) {
        return {};
    }
    return text.substr(first, text.find_last_not_of(blanks) - first + 1);
}

[[nodiscard]] bool is_digit(char c) noexcept {
    return c >= '0' && c <= '9';
}

/// A file the directory lists, with what its name and header say.
struct MigrationFile {
    std::filesystem::path path;
    std::string           id;

    /// The leading number without its leading zeros, so that two spellings
    /// of one number compare equal: empty for zero.
    std::string number;

    std::string                   description;
    std::optional<MigrationPhase> phase;
    std::optional<std::string>    note;
    bool                          baseline = false;
};

/// The path as a message names it.
[[nodiscard]] std::string shown(const std::filesystem::path& path) {
    return path.string();
}

[[nodiscard]] migration_history_error refusal(const std::string& what, MigrationRefusal kind,
                                              std::string id) {
    return migration_history_error("schemata: migrations_from_directory(): " + what, kind,
                                   std::move(id));
}

[[nodiscard]] migration_error unreadable(std::string_view             what,
                                         const std::filesystem::path& path) {
    return migration_error(
        std::format("schemata: migrations_from_directory(): cannot {} "
                    "migration file {}",
                    what, shown(path)));
}

/// Every byte of the file, read in binary.
[[nodiscard]] std::string read_bytes(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        throw unreadable("open", path);
    }
    std::string bytes;
    std::string buffer(64 * 1024, '\0');
    while (file.read(buffer.data(), static_cast<std::streamsize>(buffer.size())) ||
           file.gcount() > 0) {
        bytes.append(buffer.data(), static_cast<std::size_t>(file.gcount()));
    }
    if (file.bad()) {
        throw unreadable("read", path);
    }
    return bytes;
}

/// Read the header block of `file` -- its leading lines that are blank or
/// start with `--` -- into it, and nothing past it.
void read_header(MigrationFile& file, std::string_view note_key) {
    std::ifstream in(file.path, std::ios::binary);
    if (!in) {
        throw unreadable("open", file.path);
    }
    bool        first = true;
    std::string text;
    while (std::getline(in, text)) {
        std::string_view line = text;
        if (first && line.starts_with(byte_order_mark)) {
            line.remove_prefix(byte_order_mark.size());
        }
        first = false;
        line  = trimmed(line);
        if (line.empty()) {
            continue;
        }
        if (!line.starts_with("--")) {
            break;
        }
        line.remove_prefix(2);
        const auto colon     = line.find(':');
        const bool has_value = colon != std::string_view::npos;
        const auto key       = lowered(trimmed(line.substr(0, colon)));
        const auto value = has_value ? trimmed(line.substr(colon + 1)) : std::string_view{};

        const auto twice = [&](std::string_view directive) {
            return refusal(std::format("migration file {} gives '-- {}' twice; give it once.",
                                       shown(file.path), directive),
                           MigrationRefusal::malformed, file.id);
        };
        if (key == "phase") {
            if (file.phase) {
                throw twice("phase");
            }
            const auto phase = lowered(value);
            if (phase == "any") {
                file.phase = MigrationPhase::any;
            } else if (phase == "before_schema") {
                file.phase = MigrationPhase::before_schema;
            } else if (phase == "after_schema") {
                file.phase = MigrationPhase::after_schema;
            } else {
                throw refusal(
                    std::format(
                        "migration file {} declares '-- phase: {}', and a phase is one "
                        "of any, before_schema and after_schema.",
                        shown(file.path), value),
                    MigrationRefusal::malformed, file.id);
            }
        } else if (key == "baseline") {
            if (has_value) {
                throw refusal(std::format("migration file {} gives '-- baseline' a value, "
                                          "'{}'. A baseline is marked by '-- baseline' alone, "
                                          "and a file that is none leaves the line out.",
                                          shown(file.path), value),
                              MigrationRefusal::malformed, file.id);
            }
            if (file.baseline) {
                throw twice("baseline");
            }
            file.baseline = true;
        } else if (!note_key.empty() && key == note_key) {
            if (file.note) {
                throw twice(note_key);
            }
            file.note = std::string(value);
        }
    }
    if (in.bad()) {
        throw unreadable("read", file.path);
    }
}

/// The file named by `name`, if it is one: `^[0-9]+_[^.]+\.sql$`, the
/// extension in any case. Refuses a `.sql` file named otherwise.
[[nodiscard]] std::optional<MigrationFile> listed(const std::filesystem::path& path) {
    const auto extension = path.extension().string();
    if (lowered(extension) != ".sql") {
        return std::nullopt;
    }
    const auto name = path.filename().string();
    const auto stem = std::string_view(name).substr(0, name.size() - extension.size());

    std::size_t digits = 0;
    while (digits < stem.size() && is_digit(stem[digits])) {
        ++digits;
    }
    const bool named = digits > 0 && digits + 1 < stem.size() && stem[digits] == '_' &&
                       stem.find('.') == std::string_view::npos;
    if (!named) {
        throw refusal(
            std::format("migration file {} is not named as one: digits, an underscore "
                        "and a name holding no dot, then .sql -- "
                        "'0004_seed_world_content.sql'. Rename it, or give it "
                        "another extension to keep it beside the migrations.",
                        shown(path)),
            MigrationRefusal::malformed, std::string(stem));
    }
    MigrationFile file;
    file.path              = path;
    file.id                = std::string(stem);
    file.description       = std::string(stem.substr(digits + 1));
    const auto significant = std::min(stem.find_first_not_of('0'), digits);
    file.number            = std::string(stem.substr(significant, digits - significant));
    return file;
}

/// Whether `a`'s number is below `b`'s: fewer digits, or as many and lower.
[[nodiscard]] bool number_below(const MigrationFile& a, const MigrationFile& b) noexcept {
    if (a.number.size() != b.number.size()) {
        return a.number.size() < b.number.size();
    }
    return a.number < b.number;
}

[[nodiscard]] std::string hash_of(std::string_view bytes, const DirectoryOptions& options) {
    if (options.hash_function) {
        return options.hash_function(bytes);
    }
    switch (options.hash) {
        case FileHash::fnv1a64:
            return detail::fnv1a64_standard(bytes);
        case FileHash::schemata:
            break;
    }
    return detail::Fnv1a().add(bytes).hex();
}

} // namespace

std::vector<Migration> migrations_from_directory(const std::filesystem::path& directory,
                                                 Dialect                      dialect,
                                                 const DirectoryOptions&      options) {
    std::error_code ec;
    if (!std::filesystem::is_directory(directory, ec)) {
        throw migration_error(std::format(
            "schemata: migrations_from_directory(): {} is not a directory{}", shown(directory),
            ec ? std::format(" ({})", ec.message()) : std::string{}));
    }

    std::vector<MigrationFile> files;
    for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end;
         it.increment(ec)) {
        std::error_code kind;
        if (!it->is_regular_file(kind)) {
            continue;
        }
        if (auto file = listed(it->path())) {
            files.push_back(std::move(*file));
        }
    }
    if (ec) {
        throw migration_error(
            std::format("schemata: migrations_from_directory(): cannot list {}: {}",
                        shown(directory), ec.message()));
    }

    std::ranges::sort(files, [](const MigrationFile& a, const MigrationFile& b) {
        if (number_below(a, b) || number_below(b, a)) {
            return number_below(a, b);
        }
        return a.id < b.id;
    });
    for (std::size_t i = 1; i < files.size(); ++i) {
        const auto& before = files[i - 1];
        const auto& after  = files[i];
        if (!number_below(before, after)) {
            throw refusal(std::format("migration files {} and {} share the number {}. Each "
                                      "file's number is its place in the order: renumber one.",
                                      shown(before.path), shown(after.path),
                                      after.number.empty() ? "0" : after.number),
                          MigrationRefusal::duplicate, after.id);
        }
        if (!(before.id < after.id)) {
            throw refusal(std::format("migration files {} and {} are numbered in one order, "
                                      "and migrate() orders ids as text, which puts '{}' "
                                      "first. Give the numbers one width -- 0999 and 1000.",
                                      shown(before.path), shown(after.path), after.id),
                          MigrationRefusal::malformed, after.id);
        }
    }

    const auto  note_key = lowered(trimmed(options.note_directive));
    std::size_t from     = 0;
    for (std::size_t i = 0; i < files.size(); ++i) {
        read_header(files[i], note_key);
        if (files[i].baseline) {
            from = i;
        }
    }

    std::vector<Migration> out;
    out.reserve(files.size() - from);
    for (std::size_t i = from; i < files.size(); ++i) {
        auto&      file  = files[i];
        const auto bytes = read_bytes(file.path);

        Migration migration;
        migration.id              = file.id;
        migration.description     = file.description;
        migration.origin          = shown(file.path);
        migration.phase           = file.phase.value_or(options.default_phase);
        migration.note            = file.note.value_or(std::string{});
        migration.content_hash    = hash_of(bytes, options);
        migration.load_statements = [path = file.path, expected = migration.content_hash,
                                     options, dialect] {
            const auto content = read_bytes(path);
            if (hash_of(content, options) != expected) {
                throw migration_error(std::format(
                    "schemata: migration file {} changed on disk since it was listed: its "
                    "bytes no longer hash to {}. List the directory again to run what it "
                    "holds now.",
                    shown(path), expected));
            }
            std::string_view script = content;
            if (script.starts_with(byte_order_mark)) {
                script.remove_prefix(byte_order_mark.size());
            }
            return split_script(script, dialect);
        };
        out.push_back(std::move(migration));
    }
    return out;
}

} // namespace schemata
