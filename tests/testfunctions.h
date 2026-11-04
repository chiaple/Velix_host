#pragma once

// 测试里建「一路输出」的 function(以前的虚拟通道)用的小工具
#include <QColor>
#include <QString>

#include "data/functiondefinition.h"
#include "data/functionmanager.h"

inline FunctionDefinition singleFunction(const QString &name, const QString &unit, const QColor &color,
                                         const QString &code)
{
    FunctionDefinition def;
    def.id = name;
    def.name = name;
    def.code = code;
    def.outputs = {{QStringLiteral("value"), name, unit, color}};
    return def;
}

inline bool addSingle(FunctionManager &functions, const QString &name, const QString &unit, const QColor &color,
                      const QString &code, QString *error = nullptr)
{
    return functions.addFunction(singleFunction(name, unit, color, code), error);
}
