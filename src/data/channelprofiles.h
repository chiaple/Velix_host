#pragma once

#include <QObject>
#include <QHash>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>

class ChannelStore;

// 自动模式按本次连接的 #ID 匹配已有模板。手动指定的模板跨连接保留。
// 手动模式只显示模板名称和单位。自动模式下，模板范围外的通道沿用设备值。
class ChannelProfiles : public QObject
{
    Q_OBJECT
public:
    struct Profile
    {
        QHash<int, QString> names;  // 通道编号 → 用户改的名字
        QHash<int, QString> units;
        int displayCount(const ChannelStore &store) const;
        QString deviceId;           // 可选：下位机发来的 #ID（留空时默认按模板名称匹配）
        int channelCount = 0;  // 0 表示旧模板未记录路数
        bool independent = true;  // 旧版只保存用户改过的字段，仍按原方式读取
    };
    struct Result
    {
        bool changed = false;  // 代号变了(跟上次一样就什么都不做)
        bool known = false;    // 这个代号以前存过
        int names = 0;         // 套用了几个改过的名字
    };

    static Profile snapshot(const ChannelStore &store, int rows = 0);
    Profile displayedChannels(const ChannelStore &store) const;
    void restoreCurrent(ChannelStore *store) const;
    static QJsonObject exportTemplate(const QString &name, const Profile &profile);
    static bool importTemplate(const QJsonObject &json, QString *name, Profile *profile);
    QString current() const { return m_current; }
    bool autoFollow() const { return m_autoFollow; }
    // 按名称或模板绑定的 deviceId 解析对应的模板名，未命中返回空
    QString resolveTemplateName(const QString &id) const;
    QString deviceId() const { return m_deviceId; }
    void beginConnection(ChannelStore *store);
    void endConnection();
    void noteFrameWidth(int width);
    int receivedWidth() const { return m_receivedWidth; }
    int previewCount(const ChannelStore &store) const;
    static int slotForRow(const ChannelStore &store, int row);
    void receiveDeviceId(const QString &id, ChannelStore *store);
    void selectAutomatic(ChannelStore *store);
    void selectTemplate(const QString &name, ChannelStore *store);
    // 显式切换或创建（兼容原有调用）
    Result switchTo(const QString &id, ChannelStore *store);
    // 切换为「跟随设备」：保存当前模板改动，清空通道别名与单位覆盖，直接显示设备下发名称
    bool followDevice(ChannelStore *store);
    // 把现在的名字、单位记到当前代号下(保存布局前调；没有代号时不做)
    void capture(const ChannelStore &store);
    // CSV 预览的列名只属于文件，不能在保存布局或切换模板时覆盖设备模板。
    bool csvPreview() const { return m_csvPreview; }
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
    void connectionChanged();

private:
    void select(const QString &name, bool automatic, ChannelStore *store);
    int m_receivedWidth = -1;
    bool m_connected = false;
    bool m_csvPreview = false;
    bool m_autoFollow = true;
    QString m_deviceId;  // 仅本次连接使用，不写入布局
    QString m_current;
    QMap<QString, Profile> m_profiles;
};
