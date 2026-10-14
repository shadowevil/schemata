// Migrations read from a directory of .sql files, without a database: which
// files are listed and in what order, what a header says, which files a
// baseline leaves out, the hashes taken of the bytes, and a file refused for
// changing on disk after it was listed.
//
// migrate() running them is in migration_roundtrip.h.

#include "harness.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <schemata/core/error.h>
#include <schemata/core/hash.h>
#include <schemata/schema/migration_files.h>
#include <schemata/sql/script.h>

using namespace schemata;

namespace {

/// A directory of its own under the temp directory, removed with its files.
class TempDirectory {
public:
    TempDirectory()
        : path_(std::filesystem::temp_directory_path() /
                std::format("schemata_migration_files_{}",
                            std::chrono::steady_clock::now().time_since_epoch().count())) {
        std::filesystem::create_directories(path_);
    }
    ~TempDirectory() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }
    TempDirectory(const TempDirectory&)            = delete;
    TempDirectory& operator=(const TempDirectory&) = delete;

    [[nodiscard]] const std::filesystem::path& path() const { return path_; }

    /// Write `bytes` to the file `name`, as they are.
    void write(std::string_view name, std::string_view bytes) const {
        std::ofstream out(path_ / name, std::ios::binary | std::ios::trunc);
        out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    }

    void remove(std::string_view name) const { std::filesystem::remove(path_ / name); }

private:
    std::filesystem::path path_;
};

template<typename E, typename F>
std::string refused(F&& body) {
    try {
        body();
    } catch (const E& e) {
        return e.what();
    }
    return "(not refused)";
}

/// The path's name as UTF-8.
std::string utf8(const std::filesystem::path& path) {
    const auto text = path.u8string();
    return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}

std::vector<std::string> ids_of(const std::vector<Migration>& migrations) {
    std::vector<std::string> out;
    for (const auto& migration : migrations) {
        out.push_back(migration.id);
    }
    return out;
}

} // namespace

// The standard FNV-1a 64 against its published vectors, and Schemata's own
// variant apart from it.
TEST(core, the_standard_fnv1a_64_matches_its_vectors) {
    CHECK_EQ(detail::fnv1a64_standard(""), std::string("cbf29ce484222325"));
    CHECK_EQ(detail::fnv1a64_standard("a"), std::string("af63dc4c8601ec8c"));
    CHECK_EQ(detail::fnv1a64_standard("foobar"), std::string("85944171f73967e8"));
    CHECK(detail::Fnv1a().add("a").hex() != detail::fnv1a64_standard("a"));
}

// Each file is a migration: its id, description, phase, note, origin and hash
// as the name and header say, in number order; other files are ignored.
TEST(core, a_directory_lists_one_migration_per_file) {
    const TempDirectory dir;
    dir.write("0002_seed.sql",
              "-- release: 1.4.0\n"
              "-- Phase: After_Schema\n"
              "--\n"
              "-- Seeds the table: every row.\n"
              "\n"
              "INSERT INTO t VALUES (1);\n"
              "-- phase: before_schema\n"
              "INSERT INTO t VALUES (2);\n");
    dir.write("0001_create.sql", "CREATE TABLE t (id INTEGER NOT NULL PRIMARY KEY);\n");
    dir.write("10_later.SQL", "\xEF\xBB\xBF-- phase: before_schema\nSELECT 1;\n");
    dir.write("README.md", "not a migration");
    dir.write("0003_notes.txt", "not one either");
    std::filesystem::create_directories(dir.path() / "0009_sub.sql");

    DirectoryOptions options;
    options.note_directive = "Release";
    options.default_phase  = MigrationPhase::after_schema;
    const auto listed      = migrations_from_directory(dir.path(), Dialect::sqlite, options);
    CHECK(ids_of(listed) ==
          (std::vector<std::string>{"0001_create", "0002_seed", "10_later"}));

    CHECK_EQ(listed[0].description, std::string("create"));
    CHECK(listed[0].phase == MigrationPhase::after_schema);
    CHECK(listed[0].note.empty());
    CHECK_EQ(listed[0].origin, utf8(dir.path() / "0001_create.sql"));
    CHECK(listed[0].statements.empty());
    CHECK(static_cast<bool>(listed[0].load_statements));

    // The header ends at the first statement: the phase after it is SQL's.
    CHECK(listed[1].phase == MigrationPhase::after_schema);
    CHECK_EQ(listed[1].note, std::string("1.4.0"));
    CHECK_EQ(listed[1].description, std::string("seed"));
    const auto seed = listed[1].load_statements();
    CHECK_EQ(seed.size(), std::size_t{2});
    CHECK_EQ(seed.back(), std::string("-- phase: before_schema\nINSERT INTO t VALUES (2)"));

    // A byte order mark before the header is skipped, and left out of the
    // statements, though the hash is of the file's bytes.
    CHECK(listed[2].phase == MigrationPhase::before_schema);
    const auto later = listed[2].load_statements();
    CHECK_EQ(later.size(), std::size_t{1});
    CHECK(later.front().starts_with("-- phase"));
    CHECK_EQ(listed[2].content_hash,
             detail::Fnv1a().add("\xEF\xBB\xBF-- phase: before_schema\nSELECT 1;\n").hex());
}

// The hash of the bytes: Schemata's own by default, the standard FNV-1a 64 or
// one of the caller's when asked.
TEST(core, a_directory_hashes_each_file_as_asked) {
    const TempDirectory dir;
    const std::string   bytes = "CREATE TABLE t (id INTEGER);\r\n";
    dir.write("0001_t.sql", bytes);

    const auto schemata_hash = migrations_from_directory(dir.path(), Dialect::sqlite);
    CHECK_EQ(schemata_hash.front().content_hash, detail::Fnv1a().add(bytes).hex());

    DirectoryOptions standard;
    standard.hash  = FileHash::fnv1a64;
    const auto fnv = migrations_from_directory(dir.path(), Dialect::sqlite, standard);
    CHECK_EQ(fnv.front().content_hash, detail::fnv1a64_standard(bytes));
    CHECK_EQ(fnv.front().content_hash.size(), std::size_t{16});

    DirectoryOptions own;
    own.hash          = FileHash::fnv1a64;
    own.hash_function = [](std::string_view b) { return std::format("len{}", b.size()); };
    const auto custom = migrations_from_directory(dir.path(), Dialect::sqlite, own);
    CHECK_EQ(custom.front().content_hash, std::format("len{}", bytes.size()));
    CHECK_EQ(custom.front().load_statements().size(), std::size_t{1});

    // A hash of one's own that fails fails as it did: its std::system_error
    // is not taken for the filesystem's.
    DirectoryOptions failing;
    failing.hash_function = [](std::string_view) -> std::string {
        throw std::system_error(std::make_error_code(std::errc::io_error), "own hash");
    };
    try {
        (void)migrations_from_directory(dir.path(), Dialect::sqlite, failing);
        CHECK(false);
    } catch (const migration_error&) {
        CHECK(false);
    } catch (const std::system_error& e) {
        CHECK(e.code() == std::errc::io_error);
        CHECK(std::string(e.what()).find("own hash") != std::string::npos);
    }
}

// Only the newest baseline and what follows it are handed over; an older
// file is still held to the rules.
TEST(core, a_directory_hands_over_the_newest_baseline_onward) {
    const TempDirectory dir;
    dir.write("0001_a.sql", "CREATE TABLE a (id INTEGER);\n");
    dir.write("0002_b.sql", "-- baseline\nCREATE TABLE IF NOT EXISTS a (id INTEGER);\n");
    dir.write("0003_c.sql", "INSERT INTO a VALUES (1);\n");
    dir.write("0004_d.sql",
              "-- note\n--   BASELINE  \nCREATE TABLE IF NOT EXISTS a (id INTEGER);\n");
    dir.write("0005_e.sql", "INSERT INTO a VALUES (2);\n");
    CHECK(ids_of(migrations_from_directory(dir.path(), Dialect::sqlite)) ==
          (std::vector<std::string>{"0004_d", "0005_e"}));

    // A superseded file's header is still read, and refused where it is wrong.
    dir.write("0001_a.sql", "-- phase: sometime\nCREATE TABLE a (id INTEGER);\n");
    CHECK(refused<migration_history_error>([&] {
              (void)migrations_from_directory(dir.path(), Dialect::sqlite);
          }).find("0001_a.sql") != std::string::npos);

    // No baseline: every file.
    dir.write("0001_a.sql", "CREATE TABLE a (id INTEGER);\n");
    dir.write("0002_b.sql", "CREATE TABLE IF NOT EXISTS a (id INTEGER);\n");
    dir.write("0004_d.sql", "-- a baseline of sorts, but not marked as one\nSELECT 1;\n");
    CHECK_EQ(migrations_from_directory(dir.path(), Dialect::sqlite).size(), std::size_t{5});
}

// The listing names the files the newest baseline replaced: none without a
// baseline, those before it with one, and with two everything before the
// newer -- the older baseline among them. Its list is the one
// migrations_from_directory() returns.
TEST(core, a_directory_listing_names_the_files_a_baseline_replaced) {
    const TempDirectory dir;
    const auto same_list = [&] {
        const auto listing = list_migration_directory(dir.path(), Dialect::sqlite);
        const auto plain   = migrations_from_directory(dir.path(), Dialect::sqlite);
        CHECK(ids_of(listing.migrations) == ids_of(plain));
        for (std::size_t i = 0; i < plain.size() && i < listing.migrations.size(); ++i) {
            CHECK_EQ(listing.migrations[i].content_hash, plain[i].content_hash);
            CHECK_EQ(listing.migrations[i].origin, plain[i].origin);
            CHECK(static_cast<bool>(listing.migrations[i].load_statements));
        }
        return listing;
    };

    // An empty directory: neither.
    CHECK(same_list().migrations.empty());
    CHECK(same_list().superseded.empty());

    // No baseline: every file is in the list, and none is superseded.
    dir.write("0001_a.sql", "CREATE TABLE a (id INTEGER);\n");
    dir.write("0002_b.sql", "CREATE TABLE IF NOT EXISTS a (id INTEGER);\n");
    dir.write("0003_c.sql", "INSERT INTO a VALUES (1);\n");
    {
        const auto listing = same_list();
        CHECK(ids_of(listing.migrations) ==
              (std::vector<std::string>{"0001_a", "0002_b", "0003_c"}));
        CHECK(listing.superseded.empty());
    }

    // One baseline: what sorts before it, in order.
    dir.write("0002_b.sql", "-- baseline\nCREATE TABLE IF NOT EXISTS a (id INTEGER);\n");
    {
        const auto listing = same_list();
        CHECK(ids_of(listing.migrations) == (std::vector<std::string>{"0002_b", "0003_c"}));
        CHECK(listing.superseded == std::vector<std::string>{"0001_a"});
    }

    // Two: everything before the newer, the older baseline too.
    dir.write("0004_d.sql", "-- Baseline\nCREATE TABLE IF NOT EXISTS a (id INTEGER);\n");
    dir.write("0005_e.sql", "INSERT INTO a VALUES (2);\n");
    {
        const auto listing = same_list();
        CHECK(ids_of(listing.migrations) == (std::vector<std::string>{"0004_d", "0005_e"}));
        CHECK(listing.superseded == (std::vector<std::string>{"0001_a", "0002_b", "0003_c"}));
    }

    // A superseded file deleted is simply not named: that is the whole of
    // how a deleted file is told from a replaced one.
    dir.remove("0002_b.sql");
    CHECK(same_list().superseded == (std::vector<std::string>{"0001_a", "0003_c"}));

    // The baseline first: nothing before it.
    dir.remove("0001_a.sql");
    dir.remove("0003_c.sql");
    {
        const auto listing = same_list();
        CHECK(ids_of(listing.migrations) == (std::vector<std::string>{"0004_d", "0005_e"}));
        CHECK(listing.superseded.empty());
    }

    // Refused as migrations_from_directory() is, for the same faults.
    dir.write("0001_a.sql", "-- phase: sometime\nCREATE TABLE a (id INTEGER);\n");
    CHECK(refused<migration_history_error>([&] {
              (void)list_migration_directory(dir.path(), Dialect::sqlite);
          }).find("0001_a.sql") != std::string::npos);
    CHECK(refused<migration_error>([&] {
              (void)list_migration_directory(dir.path() / "absent", Dialect::sqlite);
          }).find("is not a directory") != std::string::npos);
}

// What a directory cannot be read as, refused naming the file.
TEST(core, a_directory_refuses_what_it_cannot_read_as_migrations) {
    const TempDirectory dir;
    dir.write("0001_a.sql", "SELECT 1;\n");

    const auto kind_of = [&] {
        try {
            (void)migrations_from_directory(dir.path(), Dialect::sqlite);
        } catch (const migration_history_error& e) {
            return e.kind();
        }
        return MigrationRefusal::changed;  // not refused
    };

    // Two files of one number, however spelled.
    dir.write("1_b.sql", "SELECT 2;\n");
    const auto shared = refused<migration_history_error>(
        [&] { (void)migrations_from_directory(dir.path(), Dialect::sqlite); });
    CHECK(shared.find("0001_a.sql") != std::string::npos);
    CHECK(shared.find("1_b.sql") != std::string::npos);
    CHECK(kind_of() == MigrationRefusal::duplicate);
    dir.remove("1_b.sql");

    // Numbers that order the files otherwise than their ids as text.
    dir.write("999_x.sql", "SELECT 1;\n");
    dir.write("1000_y.sql", "SELECT 1;\n");
    const auto widths = refused<migration_history_error>(
        [&] { (void)migrations_from_directory(dir.path(), Dialect::sqlite); });
    CHECK(widths.find("999_x.sql") != std::string::npos);
    CHECK(widths.find("one width") != std::string::npos);
    dir.remove("999_x.sql");
    dir.remove("1000_y.sql");

    // A .sql file named outside the pattern.
    for (const auto* name :
         {"seed.sql", "0005.sql", "0005_.sql", "x0005_a.sql", "0005_a.b.sql", "0005-a.sql"}) {
        dir.write(name, "SELECT 1;\n");
        CHECK(refused<migration_history_error>([&] {
                  (void)migrations_from_directory(dir.path(), Dialect::sqlite);
              }).find(name) != std::string::npos);
        CHECK(kind_of() == MigrationRefusal::malformed);
        dir.remove(name);
    }

    // An unknown phase, naming the four; a directive twice; a baseline given
    // a value.
    dir.write("0002_b.sql", "-- phase: before\nSELECT 1;\n");
    const auto phase = refused<migration_history_error>(
        [&] { (void)migrations_from_directory(dir.path(), Dialect::sqlite); });
    CHECK(phase.find("0002_b.sql") != std::string::npos);
    CHECK(phase.find("any, before_schema, after_columns and after_schema") !=
          std::string::npos);
    // The after_columns pass (SCH-0044), ignoring case like the others.
    dir.write("0002_b.sql", "-- phase: After_Columns\nSELECT 1;\n");
    {
        const auto listed = migrations_from_directory(dir.path(), Dialect::sqlite);
        const auto found  = std::find_if(listed.begin(), listed.end(),
                                         [](const auto& m) { return m.id == "0002_b"; });
        CHECK(found != listed.end() && found->phase == MigrationPhase::after_columns);
    }
    dir.write("0002_b.sql", "-- phase: any\n-- PHASE: any\nSELECT 1;\n");
    CHECK(refused<migration_history_error>([&] {
              (void)migrations_from_directory(dir.path(), Dialect::sqlite);
          }).find("twice") != std::string::npos);
    dir.write("0002_b.sql", "-- baseline: no\nSELECT 1;\n");
    CHECK(refused<migration_history_error>([&] {
              (void)migrations_from_directory(dir.path(), Dialect::sqlite);
          }).find("a value") != std::string::npos);
    dir.remove("0002_b.sql");
    CHECK_EQ(migrations_from_directory(dir.path(), Dialect::sqlite).size(), std::size_t{1});

    // No directory at all.
    CHECK_THROWS_AS((void)migrations_from_directory(dir.path() / "none", Dialect::sqlite),
                    migration_error);
}

// A directory and a file named outside ASCII -- outside the Windows ANSI code
// page too -- are listed by the names' UTF-8 on every platform: the id, the
// description, the origin and a message's paths.
TEST(core, a_directory_names_its_migrations_in_utf8) {
    const TempDirectory dir;
    const auto          sub  = dir.path() / std::filesystem::path(u8"\u0141\u00F3d\u017A");
    const auto          file = sub / std::filesystem::path(u8"0001_caf\u00E9.sql");
    std::filesystem::create_directories(sub);
    {
        std::ofstream out(file, std::ios::binary);
        out << "SELECT 1;\n";
    }

    const auto listed = migrations_from_directory(sub, Dialect::sqlite);
    CHECK_EQ(listed.size(), std::size_t{1});
    CHECK_EQ(listed[0].id, std::string("0001_caf\xC3\xA9"));
    CHECK_EQ(listed[0].description, std::string("caf\xC3\xA9"));
    CHECK_EQ(listed[0].origin, utf8(file));
    CHECK(listed[0].origin.find("\xC5\x81\xC3\xB3\x64\xC5\xBA") != std::string::npos);
    CHECK(listed[0].origin.ends_with("0001_caf\xC3\xA9.sql"));
    CHECK_EQ(listed[0].load_statements().size(), std::size_t{1});

    // A refusal names both files in UTF-8.
    {
        std::ofstream out(sub / "1_b.sql", std::ios::binary);
        out << "SELECT 2;\n";
    }
    const auto shared = refused<migration_history_error>(
        [&] { (void)migrations_from_directory(sub, Dialect::sqlite); });
    CHECK(shared.find("0001_caf\xC3\xA9.sql") != std::string::npos);
    CHECK(shared.find("\xC5\x81") != std::string::npos);
}

// A header line's '--' is followed by a space, a tab or the end of the line:
// MySQL and MariaDB read no other '--' as a comment. One spelling a directive
// is refused on every dialect; any other is a comment on SQLite and refused
// on the MySQL family.
TEST(core, a_header_line_needs_a_space_after_its_dashes) {
    const TempDirectory dir;
    DirectoryOptions    options;
    options.note_directive = "release";
    const auto list        = [&](Dialect dialect) {
        return migrations_from_directory(dir.path(), dialect, options);
    };
    // What the servers make of it: the line stays in the statement. SQLite
    // reads it as a comment, the ';' in it too.
    CHECK(split_script("--phase: any\nSELECT 1;\n", Dialect::mysql).front().starts_with("--"));
    CHECK_EQ(split_script("--phase: any;\nSELECT 1;\n", Dialect::mysql).size(),
             std::size_t{2});
    CHECK_EQ(split_script("--phase: any;\nSELECT 1;\n", Dialect::sqlite).size(),
             std::size_t{1});

    for (const auto* header : {"--phase: any\n", "--baseline\n", "--Release: 1.0\n",
                               "-- a comment\n--phase: after_schema\n"}) {
        dir.write("0001_a.sql", std::string(header) + "SELECT 1;\n");
        for (const auto dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
            const auto message =
                refused<migration_history_error>([&] { (void)list(dialect); });
            CHECK(message.find("0001_a.sql") != std::string::npos);
            CHECK(message.find("Put a space after '--'") != std::string::npos);
        }
    }
    // The line quoted as written.
    dir.write("0001_a.sql", "  --Release: 1.0\nSELECT 1;\n");
    CHECK(refused<migration_history_error>([&] {
              (void)list(Dialect::sqlite);
          }).find("gives '--Release: 1.0' with no space") != std::string::npos);

    for (const auto* header :
         {"--------\n", "--note to self\n", "--x\n-- phase: before_schema\n"}) {
        dir.write("0001_a.sql", std::string(header) + "SELECT 1;\n");
        const auto sqlite = list(Dialect::sqlite);
        CHECK_EQ(sqlite.size(), std::size_t{1});
        for (const auto dialect : {Dialect::mysql, Dialect::mariadb}) {
            const auto message =
                refused<migration_history_error>([&] { (void)list(dialect); });
            CHECK(message.find("0001_a.sql") != std::string::npos);
            CHECK(message.find("Put a space after '--'") != std::string::npos);
        }
    }
    // A comment on SQLite, so the header goes on past it.
    CHECK(list(Dialect::sqlite).front().phase == MigrationPhase::before_schema);

    // A space, a tab or nothing after '--': read on every dialect, and so is
    // a header whose lines end in CRLF.
    for (const auto* header : {"--\n--\tphase: after_schema\n-- release: 2.0\n",
                               "--\r\n-- phase: after_schema\r\n-- release: 2.0\r\n"}) {
        dir.write("0001_a.sql", std::string(header) + "SELECT 1;\r\n");
        for (const auto dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
            const auto listed = list(dialect);
            CHECK(listed.front().phase == MigrationPhase::after_schema);
            CHECK_EQ(listed.front().note, std::string("2.0"));
        }
    }

    // Only a file handed over is refused for it: one a newer baseline
    // replaced never runs.
    dir.write("0001_a.sql", "--phase: any\n--note\nSELECT 1;\n");
    dir.write("0002_b.sql", "-- baseline\nSELECT 1;\n");
    for (const auto dialect : {Dialect::sqlite, Dialect::mysql, Dialect::mariadb}) {
        CHECK(ids_of(list(dialect)) == std::vector<std::string>{"0002_b"});
    }
    dir.write("0003_c.sql", "--note\nSELECT 1;\n");
    CHECK_EQ(list(Dialect::sqlite).size(), std::size_t{2});
    for (const auto dialect : {Dialect::mysql, Dialect::mariadb}) {
        CHECK(refused<migration_history_error>([&] {
                  (void)list(dialect);
              }).find("0003_c.sql") != std::string::npos);
    }
    dir.write("0003_c.sql", "--baseline\nSELECT 1;\n");
    CHECK(refused<migration_history_error>([&] {
              (void)list(Dialect::sqlite);
          }).find("gives '--baseline' with no space") != std::string::npos);
}

// What cannot be read as a migration file is refused, naming it: a note
// directive that is one of the other two, a file in UTF-16, a link to
// nothing.
TEST(core, a_directory_refuses_what_is_no_migration_file) {
    const TempDirectory dir;
    dir.write("0001_a.sql", "SELECT 1;\n");

    for (const auto* name : {"phase", "BASELINE", " Phase "}) {
        DirectoryOptions options;
        options.note_directive = name;
        CHECK(refused<migration_error>([&] {
                  (void)migrations_from_directory(dir.path(), Dialect::sqlite, options);
              }).find("note_directive") != std::string::npos);
    }

    for (const auto* mark : {"\xFF\xFE", "\xFE\xFF"}) {
        dir.write("0002_wide.sql", std::string(mark) + std::string("-\0-\0", 4));
        const auto wide = refused<migration_history_error>(
            [&] { (void)migrations_from_directory(dir.path(), Dialect::sqlite); });
        CHECK(wide.find("0002_wide.sql") != std::string::npos);
        CHECK(wide.find("UTF-16") != std::string::npos);
    }
    dir.remove("0002_wide.sql");
    CHECK_EQ(migrations_from_directory(dir.path(), Dialect::sqlite).size(), std::size_t{1});

    // A link to nothing, where this platform lets a test make one: Windows
    // does only with developer mode on, or as an administrator.
    std::error_code linked;
    std::filesystem::create_symlink(dir.path() / "0009_gone.sql", dir.path() / "0002_link.sql",
                                    linked);
    if (!linked) {
        const auto dangling = refused<migration_error>(
            [&] { (void)migrations_from_directory(dir.path(), Dialect::sqlite); });
        CHECK(dangling.find("0002_link.sql") != std::string::npos);
        CHECK(dangling.find("link to nothing") != std::string::npos);
        dir.remove("0002_link.sql");
    }

    // A link to itself: there is no telling what it is, and that is said,
    // not taken for a link to nothing.
    std::error_code looped;
    std::filesystem::create_symlink(dir.path() / "0002_loop.sql", dir.path() / "0002_loop.sql",
                                    looped);
    if (!looped) {
        const auto loop = refused<migration_error>(
            [&] { (void)migrations_from_directory(dir.path(), Dialect::sqlite); });
        CHECK(loop.find("0002_loop.sql") != std::string::npos);
        CHECK(loop.find("cannot tell whether") != std::string::npos);
        dir.remove("0002_loop.sql");
    }
}

#ifndef _WIN32
// A POSIX name is whatever bytes it was given: one that is no UTF-8 is
// refused, its bytes shown escaped, rather than recorded as an id no history
// stores as text.
TEST(core, a_migration_file_not_named_in_utf8_is_refused) {
    const TempDirectory dir;
    dir.write("0001_a.sql", "SELECT 1;\n");
    dir.write("0002_caf\xE9.sql", "SELECT 2;\n");
    if (!std::filesystem::exists(dir.path() / "0002_caf\xE9.sql")) {
        return;  // a filesystem that takes only UTF-8 names
    }
    const auto message = refused<migration_error>(
        [&] { (void)migrations_from_directory(dir.path(), Dialect::sqlite); });
    CHECK(message.find("0002_caf\\xE9.sql") != std::string::npos);
    CHECK(message.find("not named in UTF-8") != std::string::npos);
    CHECK(std::ranges::all_of(message, [](char c) {
        return static_cast<unsigned char>(c) >= 0x20 && static_cast<unsigned char>(c) < 0x7F;
    }));

    // Every other message names such a path escaped too: here, a directory
    // that is not there.
    const auto missing = refused<migration_error>([&] {
        (void)migrations_from_directory(dir.path() / "gone_\xE9", Dialect::sqlite);
    });
    CHECK(missing.find("gone_\\xE9") != std::string::npos);
    CHECK(missing.find("is not a directory") != std::string::npos);
}
#endif

// A file changed after the directory was listed is refused when it comes to
// be loaded, rather than run as something its hash does not describe.
TEST(core, a_file_changed_since_it_was_listed_is_refused) {
    const TempDirectory dir;
    dir.write("0001_a.sql", "SELECT 1;\n");
    const auto listed = migrations_from_directory(dir.path(), Dialect::mysql);
    CHECK_EQ(listed.front().load_statements().size(), std::size_t{1});

    dir.write("0001_a.sql", "SELECT 1;\nSELECT 2;\n");
    const auto changed =
        refused<migration_error>([&] { (void)listed.front().load_statements(); });
    CHECK(changed.find("changed on disk since it was listed") != std::string::npos);
    CHECK(changed.find("0001_a.sql") != std::string::npos);

    dir.remove("0001_a.sql");
    CHECK_THROWS_AS((void)listed.front().load_statements(), migration_error);
}
