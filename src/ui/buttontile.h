#pragma once

#include "ui/tile.h"

class QPushButton;

// 按钮控件：点一下发一条命令给设备，比如 "STOP"。
// 按钮文字、命令、行尾在右键「设置…」里改；还没设置命令时，点按钮会直接打开设置。
// 不显示名字标签(按钮上本来就写着字)；按住按钮拖动就能移动控件，拖过了松手不发命令
class ButtonTile : public Tile
{
    Q_OBJECT

public:
    explicit ButtonTile(const QString &title, QWidget *parent = nullptr);

    QString typeName() const override { return QStringLiteral("button"); }
    QSize defaultGridSize() const override { return {60, 20}; }
    QSize minimumGridSize() const override { return {30, 15}; }

protected:
    bool showsTitle() const override { return false; }  // 按钮上本来就写着字，名字就不显示了
    bool canRename() const override { return false; }   // 名字不显示，改了也看不到；按钮上的字在「设置…」里改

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
