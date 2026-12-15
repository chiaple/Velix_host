#pragma once

#include <QDialog>
#include <QHash>
#include <QList>

#include "data/configbundle.h"

class QCheckBox;

// 导出 / 导入配置时勾选要哪几部分。
//   导出：每部分都能勾，默认全勾
//   导入：只能勾文件里有的部分，没有的灰掉、旁边写「文件里没有」；默认勾上所有有的
class ConfigDialog : public QDialog
{
    Q_OBJECT

public:
    enum class Mode { Export, Import };

    // available：能选的部分。导出时传全部
    ConfigDialog(Mode mode, const QList<ConfigBundle::Part> &available, QWidget *parent = nullptr);

    QList<ConfigBundle::Part> selected() const;

    bool includeSensitive() const;

private:
    QCheckBox *m_sensitive = nullptr;
    QHash<int, QCheckBox *> m_boxes;  // 键是 int(Part)：枚举当 QHash 的键要转成整数
};
