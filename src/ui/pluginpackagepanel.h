#pragma once

#include <QWidget>

class QVBoxLayout;

// 「设置」→「插件」里的安装包管理：「安装插件…」按钮和装好的插件列表(卸载)。
// 安装、卸载都在下次启动时生效(Windows 上已经加载的库换不掉、删不掉)
class PluginPackagePanel : public QWidget
{
    Q_OBJECT

public:
    explicit PluginPackagePanel(const QString &root, QWidget *parent = nullptr);

    // 选好的 .vxplugin：解析、弹窗确认(名称、作者、权限)、安装。装好返回 true
    static bool installFile(QWidget *parent, const QString &root, const QString &path);

private:
    void refresh();

    QString m_root;
    QVBoxLayout *m_list;
};
