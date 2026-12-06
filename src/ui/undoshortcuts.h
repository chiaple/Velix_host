#pragma once

#include <QKeySequence>
#include <QList>

// 重做的快捷键：系统默认的(macOS 是 ⌘⇧Z，Windows 是 Ctrl+Y / Ctrl+Shift+Z)，再补上另一种常见写法，
// 两种习惯都能用(macOS 上 Ctrl 就是 ⌘：⌘Y 也能重做)
inline QList<QKeySequence> redoShortcuts()
{
    QList<QKeySequence> keys = QKeySequence::keyBindings(QKeySequence::Redo);
    for (const QKeySequence &extra : {QKeySequence(Qt::CTRL | Qt::Key_Y), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Z)})
        if (!keys.contains(extra))
            keys.append(extra);
    return keys;
}
