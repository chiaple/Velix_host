#pragma once

#include <QList>
#include <QString>

#include <optional>

#include "data/extension.h"

// 已加载的扩展提供的流程步骤(#9)：主窗口加载扩展后登记，
// 步骤说明、步骤编辑窗口、运行前检查、AI 助手从这里查步骤的标题和参数。
// 执行不走这里：FlowRunner 发 extensionStepRequested，由扩展宿主运行
namespace Automation::ExtensionSteps {

struct Info
{
    Extension::FlowStep step;
    QString extensionId;
    QString extensionName;
};

void setAll(const QList<Info> &steps);
QList<Info> all();
std::optional<Info> find(const QString &type);

} // namespace Automation::ExtensionSteps
