#include "data/extensionpages.h"

namespace ExtensionPages {

Hub *hub()
{
    static Hub instance;
    return &instance;
}

} // namespace ExtensionPages
