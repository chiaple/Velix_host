#include "ui/standardbuttontext.h"

#include <QCoreApplication>
#include <QHash>
#include <QTranslator>

namespace StandardButtonText {

namespace {

class Translator : public QTranslator
{
public:
    using QTranslator::QTranslator;

    QString translate(const char *context, const char *sourceText, const char *disambiguation,
                      int n) const override
    {
        Q_UNUSED(disambiguation)
        Q_UNUSED(n)
        // QPlatformTheme：各平台通用的按钮文字；QCocoaTheme：macOS 上「Discard」叫「Don't Save」
        const QLatin1String ctx(context);
        if (ctx != QLatin1String("QPlatformTheme") && ctx != QLatin1String("QCocoaTheme"))
            return {};
        static const QHash<QString, QString> texts = {
            {QStringLiteral("OK"), QStringLiteral("确定")},
            {QStringLiteral("Save"), QStringLiteral("保存")},
            {QStringLiteral("Save All"), QStringLiteral("全部保存")},
            {QStringLiteral("Open"), QStringLiteral("打开")},
            {QStringLiteral("&Yes"), QStringLiteral("是(&Y)")},
            {QStringLiteral("Yes to &All"), QStringLiteral("全部是(&A)")},
            {QStringLiteral("&No"), QStringLiteral("否(&N)")},
            {QStringLiteral("N&o to All"), QStringLiteral("全部否(&O)")},
            {QStringLiteral("Abort"), QStringLiteral("中止")},
            {QStringLiteral("Retry"), QStringLiteral("重试")},
            {QStringLiteral("Ignore"), QStringLiteral("忽略")},
            {QStringLiteral("Close"), QStringLiteral("关闭")},
            {QStringLiteral("Cancel"), QStringLiteral("取消")},
            {QStringLiteral("Discard"), QStringLiteral("不保存")},
            {QStringLiteral("Don't Save"), QStringLiteral("不保存")},
            {QStringLiteral("Help"), QStringLiteral("帮助")},
            {QStringLiteral("Apply"), QStringLiteral("应用")},
            {QStringLiteral("Reset"), QStringLiteral("重置")},
            {QStringLiteral("Restore Defaults"), QStringLiteral("恢复默认")},
        };
        return texts.value(QString::fromUtf8(sourceText));
    }

    bool isEmpty() const override { return false; }
};

}  // namespace

void install(QCoreApplication &app)
{
    app.installTranslator(new Translator(&app));
}

}  // namespace StandardButtonText
