#pragma once

#include <QObject>
#include <QHash>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>

class ChannelStore;

// 通道方案：设备发一行「#ID 代号」(比如 #ID 电机板v2)，上位机按代号记用户改的通道名、单位。
// 换了一块板子、切了模式，设备发另一个代号，就换成那个代号下存的名字，不会对错。
//   - 代号只要发一次：上位机记住最后一次收到的代号(存进布局，重启也接着用)，要换的时候再发一次
//   - 收到新代号：先把现在的名字记到上一个代号下，再换成新代号存的；新代号还没存过名字时，
//     第一次用代号沿用现在的名字(以前改的不丢)，之后的新代号从设备给的名字开始
//   - 设备不发代号：跟以前一样，名字只存在布局里；#CH 照样能用(用户在代号下改过的名字优先)
class ChannelProfiles : public QObject
{
    Q_OBJECT
public:
    struct Profile
    {
        QHash<int, QString> names;  // 通道编号 → 用户改的名字
        QHash<int, QString> units;
    };
    struct Result
    {
        bool changed = false;  // 代号变了(跟上次一样就什么都不做)
        bool known = false;    // 这个代号以前存过
        int names = 0;         // 套用了几个改过的名字
    };

    static Profile snapshot(const ChannelStore &store);
    static QJsonObject exportTemplate(const QString &name, const Profile &profile);
    static bool importTemplate(const QJsonObject &json, QString *name, Profile *profile);
    QString current() const { return m_current; }
    // 收到代号：见类说明
    Result switchTo(const QString &id, ChannelStore *store);
    // 把现在的名字、单位记到当前代号下(保存布局前调；没有代号时不做)
    void capture(const ChannelStore &store);
    // CSV 预览的列名只属于文件，不能在保存布局或切换模板时覆盖设备模板。
    void setCsvPreview(bool preview) { m_csvPreview = preview; }

    QStringList ids() const { return m_profiles.keys(); }
    const Profile *profile(const QString &id) const;
    bool remove(const QString &id);  // 删的是当前代号时，当前代号也清掉(名字留在通道上)

    // 「通道方案」窗口整体改完一次写回：所有代号和当前用哪个。当前代号的名字马上套到通道上
    // (current 为空 = 不用代号，通道上的名字不动)
    QMap<QString, Profile> all() const { return m_profiles; }
    void setAll(const QMap<QString, Profile> &profiles, const QString &current, ChannelStore *store);

    // 存进布局：{"current": "电机板v2", "profiles": {"电机板v2": {"names": {"0": "Ia"}, "units": {"0": "A"}}}}
    QJsonObject toJson() const;
    void fromJson(const QJsonObject &json);

signals:
    void selectionChanged();

private:
    bool m_csvPreview = false;
    QString m_current;
    QMap<QString, Profile> m_profiles;
};
