#pragma once

#include "ui/tile.h"

#include <QJsonObject>

// 布局里认不出的控件：已停用的网页控件(2026-12 去掉)，或者这台电脑没装 / 加载不了的插件控件
// (别人导出的布局、插件被停用)。显示一句说明，类型和设置原样存回布局，用户的布局不会丢东西；
// 插件装好后重新打开就恢复。用户可以关掉它
class UnsupportedTile : public Tile
{
    Q_OBJECT

public:
    // note 为空时用网页控件的说明
    UnsupportedTile(const QString &title, const QString &typeName, const QString &note = {}, QWidget *parent = nullptr);

    static bool isRetiredType(const QString &typeName);  // custom:…(网页控件)
    QString typeName() const override { return m_type; }
    QSize defaultGridSize() const override { return {40, 24}; }

protected:
    QJsonObject saveSettings() const override { return m_settings; }
    void loadSettings(const QJsonObject &settings) override { m_settings = settings; }

private:
    QString m_type;
    QJsonObject m_settings;
};
