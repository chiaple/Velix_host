#pragma once

#include <QDialog>

class QLabel;
class QTableWidget;

// 「设置 → 快捷键」：固定的功能表(见 Shortcuts::actions)，每项点一下按键格子再按想要的组合键就改了，
// 格子右边 ✕ 清掉不要快捷键。两项用了同一个按键时下面红字提示，保存不了。确定 / 应用后马上生效
class ShortcutDialog : public QDialog
{
    Q_OBJECT

public:
    explicit ShortcutDialog(QWidget *parent = nullptr, bool embedded = false);
    // 保存并马上生效。按键冲突时不保存，返回 false，error 里写哪两项冲突了
    bool save(QString *error = nullptr);

private:
    void load();
    void restoreDefaults();
    QString conflict() const;  // 有冲突返回说明，没有返回空
    void refreshConflict();

    QTableWidget *m_table = nullptr;
    QLabel *m_conflict = nullptr;
};
