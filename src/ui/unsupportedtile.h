#pragma once

#include "ui/tile.h"

#include <QJsonObject>

// 布局里已不再支持的控件(网页控件，2026-12 去掉)：显示一句说明，类型和设置原样存回布局，
// 用户的布局不会因为升级丢东西。用户可以关掉它
class UnsupportedTile : public Tile
{
    Q_OBJECT

public:
    UnsupportedTile(const QString &title, const QString &typeName, QWidget *parent = nullptr);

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
