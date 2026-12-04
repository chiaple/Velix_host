// 测试插件崩溃检测用的插件(tst_plugins)：环境变量 VELIX_TEST_CRASH=load 时一加载就崩，
// =create 时建控件时崩。不打包、不放进例子
#include <QtPlugin>

#include <cstdlib>
#include <cstring>

#include "velix/velixplugin.h"

namespace {

void crashNow()
{
    volatile int *pointer = nullptr;
    *pointer = 1;
}

bool crashOn(const char *when)
{
    const char *value = std::getenv("VELIX_TEST_CRASH");
    return value && std::strcmp(value, when) == 0;
}

} // namespace

class CrashPlugin : public QObject, public VelixTilePlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID VelixTilePlugin_iid)
    Q_INTERFACES(VelixTilePlugin)

public:
    CrashPlugin()
    {
        if (crashOn("load"))
            crashNow();
    }
    QString type() const override { return QStringLiteral("test-crash"); }
    QString name() const override { return QStringLiteral("崩溃测试"); }
    VelixTileWidget *createWidget(VelixHost *, QWidget *) override
    {
        if (crashOn("create"))
            crashNow();
        return nullptr;
    }
};

#include "crashplugin.moc"
