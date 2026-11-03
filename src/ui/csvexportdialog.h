#pragma once

#include <QDialog>
#include <QList>

#include "data/csvexport.h"

class ChannelStore;
class TimeWindow;
class QListWidget;
class QRadioButton;

// 「配置」→「导出数据 (CSV)…」：选导出哪一段(缓冲区全部 / 测量游标 A~B 之间)和哪些通道
class CsvExportDialog : public QDialog
{
    Q_OBJECT

public:
    CsvExportDialog(const ChannelStore *store, const TimeWindow *window, QWidget *parent = nullptr);

    QList<int> channels() const;     // 勾上的通道(ChannelStore 下标)，按列表顺序
    CsvExport::Range range() const;  // 选的那一段

private:
    QRadioButton *m_all = nullptr;
    QRadioButton *m_cursors = nullptr;
    QListWidget *m_list = nullptr;
    CsvExport::Range m_allRange;
    CsvExport::Range m_cursorRange;
};
