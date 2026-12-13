#pragma once

#include <QString>

class QWidget;

// 正文和代码使用独立的滚动区域，复制始终取原始代码。
QWidget *agentCodeBlock(const QString &language, const QString &code, QWidget *parent);
