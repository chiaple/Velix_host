#pragma once

#include <QStringList>
#include <Qt>

#include <functional>

class FileStore;
class QLineEdit;

namespace VariableCompleter {

enum Role {
    KindRole = Qt::UserRole + 1,    // "choice" | "tag" | "file"
    DetailRole = Qt::UserRole + 2,  // 标签对应的文件名，或文件自身的标签列表
};

// 为变量输入框挂载带「可选 / 标签 / 文件」角标与关联提示的联想补全：
// - 下拉列表按候选内容自动加宽(靠屏幕右边时自动左移)，长文件名完整展示并带悬停全文提示
// - 选中候选项后只将纯值填入输入框(不带角标和关联说明)，并调用 onActivated(value)
// - 没有任何候选项时自动移除补全器
void attach(QLineEdit *edit,
            const QStringList &choices,
            const FileStore *files,
            std::function<void(const QString &)> onActivated = {});

}  // namespace VariableCompleter
