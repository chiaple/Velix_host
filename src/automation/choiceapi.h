#pragma once

#include <QJsonValue>
#include <QJSValue>
#include <QPointer>
#include <functional>

class QJSEngine;

namespace Automation {

// 每项定义同时提供 JS 调用、插入示例、帮助和可选的只读数据源。
// 函数体由软件模块提供，用户表达式只能访问封装后的 ctx。
struct ChoiceApi
{
    QString call;
    QString title;
    QString parameters; // 用于说明的形参，插入时仍使用 call 中的实参
    QString resultType;
    QString example;
    QString help;
    QString function;
    QPointer<QObject> owner;
    std::function<QJsonValue()> snapshot;
};

void registerChoiceApi(ChoiceApi api);
QList<ChoiceApi> choiceApis();
QJSValue choiceContext(QJSEngine &engine, const QJSValue &values, const QJSValue &dependencies);

} // namespace Automation
