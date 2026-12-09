#pragma once

#include "comm/checksum.h"

#include <QList>
#include <QObject>
#include <QThreadPool>

#include <atomic>
#include <memory>

// 批量校验文件(#12 第 2 阶段)：校验工具窗的「文件」模式用。
// 文件按加入顺序在后台线程逐个算(磁盘是瓶颈，并行没好处)，不卡界面；随时可以停。
// 换了算法 / 区间，已算好的作废、从头重算。每个文件可以填期望值，比对结果跟着算法和输出写法走
class ChecksumBatch : public QObject
{
    Q_OBJECT

public:
    enum class Status {
        Pending,   // 等着算
        Running,   // 正在算
        Done,      // 算好了，没填期望值
        Match,     // 跟期望值一致
        Mismatch,  // 跟期望值不一致
        Invalid,   // 期望值写法不对(读不成数)
        Error,     // 没法算：文件打不开、区间超出……
    };

    struct Item
    {
        QString key;   // 文件区里的编号；电脑上直接拖进来的是空的
        QString name;  // 显示的名字
        QString path;  // 本机路径；空的表示没法算(比如还没保存到本机的在线文件)，error 里写原因
        QString expected;
        bool computed = false;
        Checksum::Result result;
        QString error;
        qint64 done = 0;  // 正在算的这个已算的字节
        qint64 total = 0;
    };

    explicit ChecksumBatch(QObject *parent = nullptr);
    ~ChecksumBatch() override;

    const Checksum::Settings &settings() const { return m_settings; }
    // 算法、区间变了：全部重算；只改输出写法：不重算，比对结果重新看
    void setSettings(const Checksum::Settings &settings);

    int count() const { return int(m_items.size()); }
    const Item &at(int index) const { return m_items.at(index); }
    Status status(int index) const;
    // 同一个路径(或同一个文件区编号)已经在了就不重复加，返回已有的那一行
    int add(const QString &name, const QString &path, const QString &key = QString(), const QString &error = QString());
    void remove(int index);
    void clear();
    void setExpected(int index, const QString &expected);
    // 粘贴 / 导入的期望值清单：每行「名字 值」「值 名字」(sha256sum 那种)或用逗号、制表符分开；
    // 按名字(或文件名)对上就填进去。只有值、行数又跟文件数一样时按顺序填。返回填了几个
    int applyExpectedList(const QString &text);

    bool isRunning() const { return m_running >= 0; }
    void start();  // 算还没算的(加了文件会自动开始，一般不用调)
    void stop();   // 停下正在算的，没算的留着
    // 全部进度：算好的(含出错的)个数、总个数
    int finishedCount() const;

    // 导出：CSV 表格(名称、路径、字节数、算法、几种写法的值、期望值、比对结果)、
    // 校验清单(每行「值  名称」，跟 sha256sum 的格式一样，可以拿去别处核对)
    QString toCsv() const;
    QString toList() const;
    static QString statusText(Status status);

signals:
    void itemChanged(int index);   // 一行的状态 / 进度 / 结果变了
    void itemsChanged();           // 加了、删了、清空了、全部重算
    void runningChanged(bool running);

private:
    void runNext();
    void finishItem(quint64 generation, int index, bool ok, const Checksum::Result &result, const QString &error);
    void progressItem(quint64 generation, int index, qint64 done, qint64 total);
    void restart();

    Checksum::Settings m_settings;
    QList<Item> m_items;
    int m_running = -1;  // 正在算的行
    quint64 m_generation = 0;  // 每次重算 / 删行 +1，旧的结果回来就扔掉
    std::shared_ptr<std::atomic_bool> m_cancel;
    QThreadPool m_pool;
};
