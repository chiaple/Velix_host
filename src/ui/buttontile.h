#pragma once

#include "ui/tile.h"

class QPushButton;

// 按钮控件：点一下发一条命令给设备，比如 "STOP"。
// 按钮文字、命令、行尾在 ⚙ 里设置；还没设置命令时，点按钮会直接打开设置
class ButtonTile : public Tile
{
    Q_OBJECT

public:
    explicit ButtonTile(const QString &title, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("button"); }
    QSize defaultGridSize() const override { return {3, 2}; }
    QSize minimumGridSize() const override { return {2, 2}; }

protected:
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;

private:
    void press();
    void refreshButton();

    QPushButton *m_button;
    QString m_label;
    QString m_command;
    QByteArray m_lineEnding = "\r\n";
};
