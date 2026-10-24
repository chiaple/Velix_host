#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

class CommandStore;
class FileStore;

namespace Automation {

class AutomationStore;

// 方案：一套流程 + 规则 + 文件区，比如「产线烧录」「老化测试」「调试」各一套。
// 同一时间只用一个方案，只有它的规则生效，别的方案的规则不会被设备的打印误触发。
// 指令台不分方案，大家共用。
//
// 正在用的方案的内容放在 AutomationStore、FileStore 里(界面、规则引擎、流程都直接用它们，不用改)；
// 这里存所有方案的"快照"，切换时：先把那两个存储里的东西拍个快照存回当前方案，再把目标方案的内容放进去。
// 有点像单片机里切换任务：先把当前任务的寄存器压栈保存，再把下一个任务的恢复出来。
//
// 布局文件里的样子：
//   "profiles": {"current": "p1", "list": [{"id": "p1", "name": "产线烧录", "automation": {...}, "files": [...]}]}
// 老布局没有 "profiles"，只有 "automation" 和 "files"：读成一个叫「默认」的方案。
// 保存时 "automation" 和 "files" 也照写一份(当前方案的)，旧版本的程序打开也不至于什么都没有。
//
// 导出 / 导入的文件(一个方案)：
//   {"velixProfile": 1, "name": "产线烧录", "automation": {...}, "files": [...]}
// 导入也认只有流程和规则的配置(就是「编辑 JSON」里那份，比如 boot5.json)，这时文件区是空的
class ProfileStore : public QObject
{
    Q_OBJECT

public:
    struct Profile
    {
        QString id;
        QString name;
        QJsonObject automation;  // 跟 AutomationStore::toJson 一样
        QJsonArray files;        // 跟 FileStore::toJson 一样
    };

    static constexpr int kFormatVersion = 1;  // 导出文件里的 "velixProfile"

    ProfileStore(AutomationStore *automation, FileStore *files, const CommandStore *commands,
                 QObject *parent = nullptr);

    int count() const { return int(m_profiles.size()); }
    // 名字、编号。要内容(automation / files)用 snapshot：当前方案的最新内容在那两个存储里，不在这里
    const Profile &at(int index) const { return m_profiles.at(index); }
    int currentIndex() const { return m_current; }
    QString currentName() const { return m_profiles.at(m_current).name; }
    // 某个方案现在的完整内容(当前方案取存储里最新的)
    Profile snapshot(int index) const;

    // 启动时从布局文件读，把当前方案的内容放进两个存储。返回流程配置读不进来的原因(读进来了返回空)
    QStringList restore(const QJsonObject &layout);
    // 写进布局文件：加上 "profiles"，以及当前方案的 "automation"、"files"
    void save(QJsonObject *layout) const;

    // 换到另一个方案。返回那个方案的流程配置读不进来的原因(读不进来也会换过去，配置原样留着)
    QStringList switchTo(int index);
    // 新建一个空方案(不切换过去)，返回它的位置。名字为空或重名时 error 里写原因，返回 -1
    int create(const QString &name, QString *error);
    bool rename(int index, const QString &name, QString *error);
    // 删除一个方案。最后一个不能删；删的是当前方案就换到旁边那个
    bool remove(int index, QString *error);

    // 导出一个方案
    QJsonObject exportProfile(int index) const;
    // 导入：成功返回新方案的位置(不切换过去)，失败返回 -1、errors 里写原因。
    // fallbackName：文件里没写名字时用(一般是文件名)；重名就在后面加 (2)、(3)……
    int importProfile(const QJsonObject &json, const QString &fallbackName, QStringList *errors);

signals:
    // 方案列表、名字、当前方案变了(内容的变化看 AutomationStore / FileStore 自己的信号)
    void changed();

private:
    void storeCurrent();  // 把两个存储里的内容存回当前方案
    QString checkName(const QString &name, int except, QString *error) const;  // 返回整理好的名字，不行返回空
    QString uniqueName(const QString &base) const;
    bool nameTaken(const QString &name, int except) const;  // except：不跟这一个比(改名时跟自己重名不算)
    bool idTaken(const QString &id) const;
    QString newId() const;

    AutomationStore *m_automation;
    FileStore *m_files;
    const CommandStore *m_commands;
    QList<Profile> m_profiles;
    int m_current = 0;
};

} // namespace Automation
