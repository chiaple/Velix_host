#pragma once

#include <QJsonArray>
#include <QList>
#include <QElapsedTimer>
#include <QObject>
#include <QString>

#include <memory>
#include <vector>

#include "data/functiondefinition.h"

class ChannelStore;
class QJSEngine;
class ScriptWatchdog;
class VirtualContext;

// 多输出 function：一个脚本执行一次，返回对象的每个 key 写进一个 ChannelStore 通道。
// 跟着实际帧算(还不能像虚拟通道那样在没有设备数据时自己按采样率生成)。
//
// 跟虚拟通道一样的保护：
//   - 脚本放在看门狗(ScriptWatchdog)下执行，超过 100 ms 就打断，这个 function 暂停并发 functionStateChanged
//   - 输出通道的编号跟着数据中心调整(ChannelStore::virtualChannelRemoved)：删了别的通道也不会写错地方
class FunctionManager : public QObject
{
    Q_OBJECT

public:
    explicit FunctionManager(ChannelStore *store, QObject *parent = nullptr);
    ~FunctionManager() override;

    // 加一个 function：先编译脚本，成功了才建输出通道。失败返回 false，error 里写原因(第几行、什么错)
    bool addFunction(const FunctionDefinition &definition, QString *error = nullptr);
    // 改一个 function：先在一边编译新的，成功了才替换(位置不变，输出通道尽量沿用)；失败时原来的照旧
    bool updateFunction(int functionIndex, const FunctionDefinition &definition, QString *error = nullptr);
    bool removeFunction(int functionIndex, QString *error = nullptr);

    // 数据中心刚整个 reset 过(换了数据源)：输出通道已经没了，只把记录清掉，不再去删通道
    void clear();
    // 换一整套定义(读布局、回放文件)：先删掉现在的输出通道，再按新的建，不会多出重复的通道
    void setDefinitions(const QJsonArray &functions);

    QJsonArray functions() const;
    FunctionDefinition definition(int functionIndex) const;
    int functionForOutputChannel(int storeIndex) const;
    int functionCount() const { return int(m_functions.size()); }
    QString functionError(int functionIndex) const;  // 空 = 正常运行

    void processFramesAt(const QList<QList<float>> &frames, double seconds);
    void processFrames(const QList<QList<float>> &frames);

    struct Runtime;
    const Runtime *runtime(int functionIndex) const;

signals:
    // function 出错暂停了(error 非空)，或者恢复正常(error 空)
    void functionStateChanged(int functionIndex, const QString &error);

private:
    bool compile(const FunctionDefinition &definition, Runtime &runtime, QString *error);
    void removeOutputs(Runtime &runtime);

    ChannelStore *m_store;
    std::unique_ptr<ScriptWatchdog> m_watchdog;
    QElapsedTimer m_clock;
    double m_lastActualTime = -1.0;
    std::vector<std::unique_ptr<Runtime>> m_functions;
};
