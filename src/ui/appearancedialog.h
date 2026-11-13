#pragma once

#include <QDialog>
#include <QHash>

#include "ui/theme.h"

class QButtonGroup;
class QCheckBox;
class QLabel;
class QPushButton;
class QSlider;
class QTabBar;
class QTimer;
class QToolButton;
class QVBoxLayout;

// 外观设置(工具栏右边的「外观」)：
//   - 模式：夜间、白天、跟随系统(macOS 切换外观时自动跟着变)
//   - 配色：夜间、白天两套各自改，colors.json 里登记的每个颜色都能改；改过的颜色旁边有 ↺ 可以单独恢复默认
//   - 背景图：铺满整个窗口，面板、控件变半透明透出图片；可调图片暗化，控件、面板的不透明度各调各的
//   - 改的时候当场预览：编辑哪一套就先显示哪一套。点「确定」保存，点「取消」退回打开前的样子
class AppearanceDialog : public QDialog
{
    Q_OBJECT

public:
    explicit AppearanceDialog(QWidget *parent = nullptr, bool embedded = false);

    void save();             // 保存当前编辑的外观
    void restore();          // 退回打开前的样子
    void accept() override;  // 「确定」：保存
    void reject() override;  // 「取消」、Esc、关窗口：退回打开前的设置

private:
    bool editingDark() const;                     // 现在编辑的是不是夜间那一套
    QHash<QString, QColor> &editedColors();       // 现在编辑的那一套里改过的颜色
    QColor effectiveColor(const QString &key) const;
    void pickColor(const QString &key);
    void resetColor(const QString &key);
    void resetAll();
    void refreshRows();  // 色块、↺ 按钮、颜色下面的提示跟着现在的值走
    bool seeThrough() const;  // 现在的设置下控件、面板是不是半透明的(有背景图，或者开了毛玻璃)
    void schedulePreview(); // 合并拖动期间的变化，松手立即应用
    QTimer *m_previewTimer;
    void preview();      // 把正在编辑的这一套先套上看效果(不保存)
    void chooseImage();
    void cropImage();  // 打开裁剪窗口，选用图片的哪一块
    void refreshBackground();  // 背景图那几行跟着现在的设置走

    bool m_embedded = false;
    Theme::Settings m_original;  // 打开时的设置，取消时退回去
    Theme::Settings m_edited;

    QButtonGroup *m_modeGroup;
    QTabBar *m_paletteTabs;  // 编辑夜间还是白天那一套
    struct Row
    {
        QToolButton *swatch;  // 色块，点了选颜色
        QToolButton *reset;   // ↺，改过才显示
        QLabel *hint;         // 颜色下面一行小字：这个颜色现在为什么看不见、还要乘上哪个不透明度
    };
    QHash<QString, Row> m_rows;

    QLabel *m_imageName;
    QPushButton *m_clearImage;
    QPushButton *m_cropImage;
    QSlider *m_dim;
    QSlider *m_blur;
    QSlider *m_tileOpacity;   // 控件不透明度：工作台控件、绘图区
    QSlider *m_panelOpacity;  // 面板不透明度：顶部工具栏、侧边栏、状态栏、输入框
    QLabel *m_dimValue;
    QLabel *m_blurValue;
    QLabel *m_tileOpacityValue;
    QLabel *m_panelOpacityValue;
    QCheckBox *m_glass;      // 窗口毛玻璃
    QCheckBox *m_ambient;
    QCheckBox *m_ambientMotion;
    QSlider *m_ambientSpeed;
    QLabel *m_ambientSpeedValue;
    QSlider *m_ambientStrength;
    QLabel *m_ambientValue;
    QLabel *m_glassNote;     // 毛玻璃下面的提示(要重启、被背景图盖住、这个系统不支持)
};
