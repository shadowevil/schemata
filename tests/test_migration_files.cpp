// Migrations read from a directory of .sql files, without a database: which
// files are listed and in what order, what a header says, which files a
// baseline leaves out, the hashes taken of the bytes, and a file refused for
// changing on disk after it was listed.
//
// migrate() running them is in migration_roundtrip.h.

#include "harness.h"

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
    CHECK_EQ(listed[0].origin, (dir.path() / "0001_create.sql").string());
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

    // An unknown phase, naming the three; a directive twice; a baseline given
    // a value.
    dir.write("0002_b.sql", "-- phase: before\nSELECT 1;\n");
    const auto phase = refused<migration_history_error>(
        [&] { (void)migrations_from_directory(dir.path(), Dialect::sqlite); });
    CHECK(phase.find("0002_b.sql") != std::string::npos);
    CHECK(phase.find("any, before_schema and after_schema") != std::string::npos);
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
