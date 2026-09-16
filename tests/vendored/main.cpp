// Proof that a vendored subdirectory build can be used, not merely configured.
//
// Deliberately includes only <schemata/sqlite.h> and the model headers, and
// deliberately says nothing about the C++ standard: if Schemata's targets do
// not carry C++20 into a consumer, this fails to parse long before it fails
// to link.

#include <cstdio>
#include <string>

#include <schemata/context/context.h>
#include <schemata/model/entity.h>
#include <schemata/model/model.h>
#include <schemata/sqlite.h>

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
        std::puts("vendored: the model did not validate");
        return 1;
    }

    auto              db = schemata::sqlite(std::string(":memory:"));
    schemata::Context ctx(*db, m);
    ctx.ensure_schema();

    model::Note note;
    note.body = "vendored as a subdirectory";
    ctx.add(note);
    if (ctx.save_changes() != 1) {
        std::puts("vendored: save_changes did not apply the insert");
        return 1;
    }
    if (ctx.query<model::Note>().count() != 1) {
        std::puts("vendored: the row did not come back");
        return 1;
    }
    if (!ctx.verify_schema().empty()) {
        std::puts("vendored: the schema drifted from the model that built it");
        return 1;
    }

    std::puts("vendored: ok");
    return 0;
}
