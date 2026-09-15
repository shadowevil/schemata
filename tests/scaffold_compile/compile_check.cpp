// A scaffold, compiled.
//
// Everything else in the scaffold suite checks the generated *text*. That
// catches a name that came out wrong, and cannot catch a name that came out
// exactly as intended and still does not compile -- which is what a column
// named after a macro does. `EDOM`, `INT_MAX` and `FAR` were all emitted
// verbatim, as designed, and every header holding one was broken.
//
// The headers included here were scaffolded while this project built, by
// `generate.cpp`, from a schema whose columns are named after the macros the
// escaper claims to cover. They are compiled the way a consumer compiles
// them at their least forgiving: `<windows.h>` first where there is one,
// then every standard header whose object-like macros are on the list, and
// the test executable's own warnings-as-errors. A name missing from the list
// is a build break in this file rather than in somebody else's project.

#if defined(_WIN32)
#include <windows.h>
#endif

#include <cerrno>
#include <climits>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <cwchar>
#include <string>

#include "../harness.h"

#include "Macros.h"

TEST(core, a_scaffold_of_macro_named_columns_compiles_and_validates) {
    // Reaching this line is most of the test. What is left is that the
    // escaped members still map the columns they came from, which validate()
    // and one read of each struct are enough to show.
    const schemata::Model model = make_macros_model();
    for (const auto dialect : {schemata::Dialect::sqlite, schemata::Dialect::mysql}) {
        const auto problems = model.validate(dialect);
        if (!problems.empty()) {
            std::string said = "the scaffolded model does not validate:";
            for (const auto& problem : problems) {
                said += "\n          " + problem;
            }
            ::sch_test::fail(__FILE__, __LINE__, said);
        }
    }

    const probe::MacroName row{};
    CHECK(!row.EDOM_.has_value());
    CHECK(!row.FAR_.has_value());

    const probe::CallingWord word{};
    CHECK(!word.far_.has_value());
}
