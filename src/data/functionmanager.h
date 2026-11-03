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
class VirtualContext;

// 多输出 function：一个脚本执行一次，返回对象的每个 key 写进一个 ChannelStore 通道。
// 先支持实际帧输入和 ctx.state；生成信号定时器、UI 和完整错误看门狗后续接。
class FunctionManager : public QObject
{
    Q_OBJECT

public:
    explicit FunctionManager(ChannelStore *store, QObject *parent = nullptr);
    ~FunctionManager() override;

    bool addFunction(const FunctionDefinition &definition, QString *error = nullptr);
    void clear();
    QJsonArray functions() const;
    FunctionDefinition definition(int functionIndex) const;
    bool updateFunction(int functionIndex, const FunctionDefinition &definition, QString *error = nullptr);
    bool removeFunction(int functionIndex, QString *error = nullptr);
    int functionForOutputChannel(int storeIndex) const;
    void setDefinitions(const QJsonArray &functions);

    void processFramesAt(const QList<QList<float>> &frames, double seconds);
    void processFrames(const QList<QList<float>> &frames);

    struct Runtime;
    const Runtime *runtime(int functionIndex) const;
    int functionCount() const { return int(m_functions.size()); }

private:
    ChannelStore *m_store;
    QElapsedTimer m_clock;
    std::vector<std::unique_ptr<Runtime>> m_functions;
};
