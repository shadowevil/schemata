// split_script(): a script into statements, as each engine's client reads it.

#include "harness.h"

#include <string>
#include <vector>

#include <schemata/core/error.h>
#include <schemata/sql/script.h>

using namespace schemata;

namespace {

using Statements = std::vector<std::string>;

constexpr Dialect every_dialect[] = {Dialect::sqlite, Dialect::mysql, Dialect::mariadb};

} // namespace

TEST(core, a_script_splits_at_its_terminators) {
    for (const auto d : every_dialect) {
        const auto got = split_script("CREATE TABLE a (x INT);\n"
                                      "  INSERT INTO a VALUES (1) ;\n"
                                      "INSERT INTO a VALUES (2)",
                                      d);
        CHECK(got == (Statements{"CREATE TABLE a (x INT)", "INSERT INTO a VALUES (1)",
                                 "INSERT INTO a VALUES (2)"}));
        CHECK(split_script("", d).empty());
        CHECK(split_script(" ;; \n -- nothing here;\n /* nor ; here */ ;", d).empty());
    }
}

TEST(core, a_terminator_inside_a_literal_or_identifier_does_not_split) {
    for (const auto d : every_dialect) {
        const auto got = split_script("INSERT INTO t VALUES ('a;b', 'it''s;', \"c;d\", `e;f`);"
                                      "SELECT 1",
                                      d);
        CHECK_EQ(got.size(), std::size_t{2});
        CHECK_EQ(got[1], std::string{"SELECT 1"});
    }
    CHECK_EQ(split_script("SELECT [a;b] FROM t; SELECT 2", Dialect::sqlite).size(),
             std::size_t{2});
}

TEST(core, a_backslash_escapes_on_the_servers_and_not_on_sqlite) {
    // On the servers \' is a quote inside the string, so the string never
    // closes. On SQLite a backslash is a character, the string closes, and
    // there are two statements.
    const std::string script = "INSERT INTO t VALUES ('C:\\dir\\');SELECT 2";
    CHECK_EQ(split_script(script, Dialect::sqlite).size(), std::size_t{2});
    CHECK_THROWS_AS((void)split_script(script, Dialect::mysql), query_build_error);

    const auto got = split_script("INSERT INTO t VALUES ('a\\';b', \"c\\\";d\");SELECT 2",
                                  Dialect::mariadb);
    CHECK_EQ(got.size(), std::size_t{2});
}

TEST(core, comments_follow_the_dialect) {
    // Comments stay with the statement they stand in front of.
    const auto both = split_script("-- a;b\n/* c;d */ SELECT 1; -- after;\n", Dialect::mysql);
    CHECK(both == (Statements{"-- a;b\n/* c;d */ SELECT 1"}));

    // # is a comment on the servers and nothing of the kind on SQLite.
    CHECK_EQ(split_script("# a;b\nSELECT 1", Dialect::mysql).size(), std::size_t{1});
    CHECK_EQ(split_script("# a;b\nSELECT 1", Dialect::sqlite).size(), std::size_t{2});

    // MySQL needs a space after --; without one it is two minus signs.
    CHECK(split_script("SELECT 5--1;SELECT 2", Dialect::mysql) ==
          (Statements{"SELECT 5--1", "SELECT 2"}));
    // On SQLite the rest of the line is a comment, kept with its statement.
    CHECK(split_script("SELECT 5--1;SELECT 2", Dialect::sqlite) ==
          (Statements{"SELECT 5--1;SELECT 2"}));
}

TEST(core, an_executable_comment_is_code_and_is_not_split) {
    const auto got = split_script(
        "/*!40101 SET NAMES utf8mb4 */;\n"
        "/*!50003 CREATE TRIGGER t BEFORE INSERT ON x FOR EACH ROW BEGIN SET NEW.a = 1; END */;\n",
        Dialect::mysql);
    CHECK_EQ(got.size(), std::size_t{2});
    CHECK_EQ(got[0], std::string{"/*!40101 SET NAMES utf8mb4 */"});
    CHECK(got[1].ends_with("END */"));
}

TEST(core, delimiter_changes_the_terminator_on_the_servers) {
    const auto got = split_script("DELIMITER $$\n"
                                  "CREATE PROCEDURE p() BEGIN SELECT 1; SELECT 2; END$$\n"
                                  "delimiter ;\n"
                                  "CALL p();\n",
                                  Dialect::mysql);
    CHECK(got == (Statements{"CREATE PROCEDURE p() BEGIN SELECT 1; SELECT 2; END", "CALL p()"}));

    CHECK_THROWS_AS((void)split_script("DELIMITER \nSELECT 1", Dialect::mysql),
                    query_build_error);
}

TEST(core, a_sqlite_trigger_runs_to_the_end_of_its_body) {
    const auto got = split_script(
        "CREATE TEMP TRIGGER tr AFTER INSERT ON a\n"
        "WHEN CASE WHEN new.x > 0 THEN 1 END\n"
        "BEGIN\n"
        "  UPDATE a SET y = CASE WHEN new.x > 1 THEN 1 ELSE 0 END WHERE rowid = new.rowid;\n"
        "  INSERT INTO log VALUES (new.x);\n"
        "END;\n"
        "SELECT 1;",
        Dialect::sqlite);
    CHECK_EQ(got.size(), std::size_t{2});
    CHECK(got[0].ends_with("END"));
    CHECK_EQ(got[1], std::string{"SELECT 1"});
}

TEST(core, a_sqlite_trigger_never_closed_is_refused) {
    CHECK_THROWS_AS((void)split_script("SELECT 1;\nCREATE TRIGGER tr AFTER INSERT ON a BEGIN\n"
                                       "  UPDATE a SET y = 1;\nSELECT 2;",
                                       Dialect::sqlite),
                    query_build_error);
}

TEST(core, a_script_left_open_is_refused_naming_the_line) {
    for (const auto d : every_dialect) {
        CHECK_THROWS_AS((void)split_script("SELECT 1;\nSELECT 'abc", d), query_build_error);
        CHECK_THROWS_AS((void)split_script("SELECT 1 /* never closed", d), query_build_error);
    }
    bool named = false;
    try {
        (void)split_script("SELECT 1;\n\nSELECT `abc", Dialect::mysql);
    } catch (const query_build_error& e) {
        named = std::string(e.what()).find("line 3") != std::string::npos;
    }
    CHECK(named);
}
