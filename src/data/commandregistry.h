#pragma once

#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>

// 命令面板用的命令登记(#9 第 2 阶段)。跟 CommandStore(发给设备的「指令」)不是一回事：
// 这里的命令是软件里能执行的操作，内置功能和扩展都往这里登记，命令面板按名字搜、执行。
//
// 两种来源：
//   add()          固定的命令(连接 / 断开、打开设置……)
//   addProvider()  随时会变的一组命令(「切换到页面：xxx」「运行流程：xxx」)，每次列出时现取
// 属于 velixcore，不依赖界面；执行的内容由登记方用回调给出。
class CommandRegistry : public QObject
{
    Q_OBJECT
public:
    struct Command
    {
        QString id;        // velix.connect、velix.page.2、acme.readAll
        QString title;
        QString category;  // 命令面板里显示在标题前面：「视图」「流程」……可以不写
        QString source;    // 谁登记的："velix" 或扩展 ID；removeSource 按它整批移除
        QString keyText;   // 快捷键，显示用(已经按平台写好，如 ⌘⇧P)；可以不写
        std::function<void()> run;
        std::function<bool()> enabled;  // 现在能不能执行，不写 = 总能

        bool isEnabled() const { return !enabled || enabled(); }
        QString label() const;  // 「分类: 标题」，没有分类就是标题
    };
    using Provider = std::function<QList<Command>()>;

    struct Match
    {
        Command command;
        int score = 0;
        QList<int> positions;  // label() 里匹配到的字符位置，界面上加粗
    };

    explicit CommandRegistry(QObject *parent = nullptr);

    // id 重复时不加，返回 false
    bool add(const Command &command);
    void addProvider(const QString &source, const Provider &provider);
    // 移除某个来源登记的全部命令和动态命令组(扩展卸载时用)
    void removeSource(const QString &source);
    bool contains(const QString &id) const;
    // 改固定命令显示的快捷键(扩展的快捷键登记后补上)。找不到返回 false
    bool setKeyText(const QString &id, const QString &keyText);

    QList<Command> all() const;  // 固定命令和动态命令组按登记的先后排
    bool find(const QString &id, Command *out) const;

    // 执行：找不到或不可用返回 false。执行成功记进最近使用
    bool execute(const QString &id);

    // 按输入搜索：空输入 = 最近用过的在前，然后是其余全部(按登记顺序)；
    // 有输入时按匹配程度排序(整个开头 > 词首 > 连续子串 > 依次出现的字母)，同分的最近用过的在前；
    // 名字对不上的再按命令 ID 找，排在后面。
    // 不可用的命令不列出
    QList<Match> search(const QString &text) const;

    QStringList recent() const { return m_recent; }
    void setRecent(const QStringList &ids);  // 启动时从设置里读回来

    // 单个文本的模糊匹配：不匹配返回 -1；positions 放匹配到的字符位置
    static int matchScore(const QString &text, const QString &query, QList<int> *positions = nullptr);

    static constexpr int kMaxRecent = 20;

signals:
    void executed(const QString &id);
    void recentChanged();

private:
    // 固定命令和动态命令组放在同一张表里，保持登记顺序(provider 不空的是动态命令组)
    struct Entry
    {
        Command command;
        QString source;
        Provider provider;
    };
    QList<Entry> m_entries;
    QStringList m_recent;
};
