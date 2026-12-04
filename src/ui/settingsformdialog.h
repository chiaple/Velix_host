#pragma once

#include <QDialog>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>

#include <functional>

class QLabel;

// 标准设置表单：按一份设置项清单(JSON，格式见 sdk/include/velix/velixplugin.h 的 VelixForm)生成设置窗口，
// 样式、按钮(保存 / 取消)、出错提示都跟内置控件的设置窗口一样。插件控件用它，以后内置控件也可以用。
// values 是现在的设置；values() 返回现在的设置合并上表单里的各项
class SettingsFormDialog : public QDialog
{
    Q_OBJECT

public:
    SettingsFormDialog(const QString &title, const QJsonArray &form, const QJsonObject &values,
                       const QStringList &channels, QWidget *parent = nullptr);

    QJsonObject values() const;
    // 点「保存」时检查：返回非空就不关窗口，把这句话显示出来
    void setChecker(std::function<QString(const QJsonObject &)> checker) { m_checker = std::move(checker); }

    // 这一项在窗口里对应的输入部件(测试用)
    QWidget *editor(const QString &key) const { return m_editors.value(key); }

private:
    void trySave();

    QJsonObject m_base;
    QJsonArray m_form;
    QHash<QString, QWidget *> m_editors;
    QLabel *m_error;
    std::function<QString(const QJsonObject &)> m_checker;
};
