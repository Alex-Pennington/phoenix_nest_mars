#include "compose.h"
#include "services.h"

namespace pna {
namespace {

// Both --check-services and library clients can load tables before a Core exists.
struct CoreStartup {
    CoreStartup() {
        set_format_validator([](const std::string& id) { return compose::find_procedure(id) != nullptr; });
    }
};

const CoreStartup startup;

}  // namespace
}  // namespace pna
