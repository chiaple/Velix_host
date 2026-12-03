#include "automation/extensionsteps.h"

namespace Automation::ExtensionSteps {

namespace {
QList<Info> &registry()
{
    static QList<Info> steps;
    return steps;
}
} // namespace

void setAll(const QList<Info> &steps)
{
    registry() = steps;
}

QList<Info> all()
{
    return registry();
}

std::optional<Info> find(const QString &type)
{
    for (const Info &info : registry()) {
        if (info.step.type == type)
            return info;
    }
    return std::nullopt;
}

} // namespace Automation::ExtensionSteps
