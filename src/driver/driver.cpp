#include <schemata/driver/driver.h>

namespace schemata::driver {

// Out-of-line so each vtable is emitted once here rather than in every
// translation unit that sees the class definition.
Connection::~Connection() = default;
Statement::~Statement()   = default;

} // namespace schemata::driver
