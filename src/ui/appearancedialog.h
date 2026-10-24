#pragma once

#include <QDialog>
#include <QHash>

#include "ui/theme.h"

class QButtonGroup;
class QTabBar;
class QToolButton;
class QVBoxLayout;

// 外观设置(工具栏右边的「外观」)：
//   - 模式：夜间、白天、跟随系统(macOS 切换外观时自动跟着变)
//   - 配色：夜间、白天两套各自改，colors.json 里登记的每个颜色都能改；改过的颜色旁边有 ↺ 可以单独恢复默认
//   - 改的时候当场预览：编辑哪一套就先显示哪一套。点「确定」保存，点「取消」退回打开前的样子
class AppearanceDialog : public QDialog
{
    Q_OBJECT

public:
    explicit AppearanceDialog(QWidget *parent = nullptr);

    void accept() override;  // 「确定」：保存
    void reject() override;  // 「取消」、Esc、关窗口：退回打开前的设置

private:
    bool editingDark() const;                     // 现在编辑的是不是夜间那一套
    QHash<QString, QColor> &editedColors();       // 现在编辑的那一套里改过的颜色
    QColor effectiveColor(const QString &key) const;
    void pickColor(const QString &key);
    void resetColor(const QString &key);
    void resetAll();
    void refreshRows();  // 色块和 ↺ 按钮跟着现在的值走
    void preview();      // 把正在编辑的这一套先套上看效果(不保存)

    Theme::Settings m_original;  // 打开时的设置，取消时退回去
    Theme::Settings m_edited;

    QButtonGroup *m_modeGroup;
    QTabBar *m_paletteTabs;  // 编辑夜间还是白天那一套
    struct Row
    {
        QToolButton *swatch;  // 色块，点了选颜色
        QToolButton *reset;   // ↺，改过才显示
    };
    QHash<QString, Row> m_rows;
};
