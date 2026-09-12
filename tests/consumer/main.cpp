// Proof that the installed package can be used, not merely configured.
//
// Configuring catches a missing target or an unfindable dependency; only
// linking and running catches an archive that was installed without the
// symbols a consumer needs. Both have been real here.

#include <cstdio>
#include <memory>
#include <string>

#include <schemata/context/context.h>
#include <schemata/model/entity.h>
#include <schemata/model/model.h>

#ifdef CONSUMER_HAS_SQLITE
#include <schemata/sqlite.h>
#endif
#ifdef CONSUMER_HAS_MYSQL
#include <schemata/mysql.h>
#endif
#ifdef CONSUMER_HAS_MARIADB
#include <schemata/mariadb.h>
#endif

namespace model {

struct Note {
    std::int64_t id = 0;
    std::string  body;
};

} // namespace model

template <>
struct schemata::Entity<model::Note> {
    static void describe(EntityBuilder<model::Note>& e) {
        e.table("notes");
        e.key("id", &model::Note::id).identity();
        SCH_PROP(e, body).max_length(200);
    }
};

int main() {
    schemata::Model m;
    m.add<model::Note>();

    if (const auto problems = m.validate(schemata::Dialect::sqlite); !problems.empty()) {
        std::puts("consumer: the model did not validate");
        return 1;
    }

#ifdef CONSUMER_HAS_SQLITE
    // The one engine that needs no server, so the only one that can prove
    // the whole path -- schema, insert, query -- without credentials.
    auto            db = schemata::sqlite(std::string(":memory:"));
    schemata::Context ctx(*db, m);
    ctx.ensure_schema();

    model::Note note;
    note.body = "installed and linked";
    ctx.add(note);
    if (ctx.save_changes() != 1) {
        std::puts("consumer: save_changes did not apply the insert");
        return 1;
    }
    if (ctx.query<model::Note>().count() != 1) {
        std::puts("consumer: the row did not come back");
        return 1;
    }
    if (!ctx.verify_schema().empty()) {
        std::puts("consumer: the schema drifted from the model that built it");
        return 1;
    }
    std::puts("consumer: sqlite ok");
#endif

    // For the server engines, take the address of the factory rather than
    // connecting. That is enough to require the archive at link time, which
    // is what is being proved here; connecting would need a server.
    using Connection = std::unique_ptr<schemata::driver::Connection>;

#ifdef CONSUMER_HAS_MYSQL
    Connection (*const mysql_factory)(schemata::MySqlOptions) = &schemata::mysql;
    if (mysql_factory == nullptr) {
        return 1;
    }
    std::puts("consumer: mysql linked");
#endif
#ifdef CONSUMER_HAS_MARIADB
    Connection (*const mariadb_factory)(schemata::MariaDbOptions) = &schemata::mariadb;
    if (mariadb_factory == nullptr) {
        return 1;
    }
    std::puts("consumer: mariadb linked");
#endif

    std::puts("consumer: ok");
    return 0;
}
