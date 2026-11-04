#pragma once

// 测试里建「一路输出」的 function(以前的虚拟通道)用的小工具。
// 默认「持续生成」：这些测试大多是按以前虚拟通道一直会自己出数写的
#include <QColor>
#include <QString>

#include "data/functiondefinition.h"
#include "data/functionmanager.h"

inline FunctionDefinition singleFunction(const QString &name, const QString &unit, const QColor &color,
                                         const QString &code,
                                         FunctionDefinition::RunMode mode = FunctionDefinition::RunMode::Generate)
{
    FunctionDefinition def;
    def.runMode = mode;
    def.id = name;
    def.name = name;
    def.code = code;
    def.outputs = {{QStringLiteral("value"), name, unit, color}};
    return def;
}

inline bool addSingle(FunctionManager &functions, const QString &name, const QString &unit, const QColor &color,
                      const QString &code, QString *error = nullptr,
                      FunctionDefinition::RunMode mode = FunctionDefinition::RunMode::Generate)
{
    return functions.addFunction(singleFunction(name, unit, color, code, mode), error);
}
