#include "data/language.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QStandardPaths>
#include <QTranslator>

namespace Language {

namespace {

const QString kSettingsKey = QStringLiteral("interface/language");
const QString kNameKey = QStringLiteral("@name");

// 不分上下文，只按原文查：有的类没写 Q_OBJECT，运行时 tr() 的上下文是它的基类，
// 跟 lupdate 记下的类名对不上；原文是中文、基本不重复，按原文查就够了
class TableTranslator : public QTranslator
{
public:
    TableTranslator(QHash<QString, QString> table, QObject *parent)
        : QTranslator(parent), m_table(std::move(table)) {}

    QString translate(const char *context, const char *sourceText, const char *disambiguation,
                      int n) const override
    {
        Q_UNUSED(context)
        Q_UNUSED(disambiguation)
        Q_UNUSED(n)
        if (!sourceText)
            return {};
        return m_table.value(QString::fromUtf8(sourceText));
    }

    bool isEmpty() const override { return m_table.isEmpty(); }

private:
    QHash<QString, QString> m_table;
};

QJsonObject readTable(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

void addFolder(QList<Entry> &entries, const QString &folder)
{
    const QDir dir(folder);
    for (const QString &fileName : dir.entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name)) {
        const QString code = fileName.chopped(5);
        if (code.isEmpty() || code == QLatin1String(kChinese))
            continue;
        const QString path = dir.filePath(fileName);
        const QJsonObject table = readTable(path);
        if (table.isEmpty())
            continue;
        const QString name = table.value(kNameKey).toString(code);
        auto same = std::find_if(entries.begin(), entries.end(), [&](const Entry &e) { return e.code == code; });
        if (same != entries.end())
            *same = {code, name, path};  // 用户的同名表盖掉内置的
        else
            entries.append({code, name, path});
    }
}

}  // namespace

QString userFolder()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).filePath(QStringLiteral("i18n"));
}

QList<Entry> available()
{
    QList<Entry> entries{{QString::fromLatin1(kChinese), QStringLiteral("中文"), {}}};
    addFolder(entries, QStringLiteral(":/i18n"));
    addFolder(entries, userFolder());
    return entries;
}

QString current()
{
    const QString code = QSettings().value(kSettingsKey).toString();
    for (const Entry &entry : available()) {
        if (entry.code == code)
            return code;
    }
    return QString::fromLatin1(kChinese);
}

void setCurrent(const QString &code)
{
    QSettings().setValue(kSettingsKey, code);
}

int install(QCoreApplication &app)
{
    const QString code = current();
    for (const Entry &entry : available()) {
        if (entry.code == code && !entry.path.isEmpty())
            return installTable(app, entry.path);
    }
    return 0;
}

int installTable(QCoreApplication &app, const QString &tablePath)
{
    const QJsonObject object = readTable(tablePath);
    if (object.isEmpty()) {
        qWarning().noquote() << QStringLiteral("读不到翻译表 %1").arg(tablePath);
        return 0;
    }
    QHash<QString, QString> table;
    table.reserve(object.size());
    for (auto it = object.begin(); it != object.end(); ++it) {
        const QString text = it.value().toString();
        if (it.key() != kNameKey && !text.isEmpty())  // 还没翻的留空，显示中文原文
            table.insert(it.key(), text);
    }
    const int count = int(table.size());
    app.installTranslator(new TableTranslator(std::move(table), &app));
    return count;
}

}  // namespace Language
