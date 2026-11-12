#pragma once
#include <QWidget>
#include <QVector>
class BackgroundLog;
class QPlainTextEdit;
class QLineEdit;
class QComboBox;
class QCheckBox;
class QLabel;

// 两侧收起后的交互日志：共享背景日志的来源及格式，关键词仅筛选当前视图。
class FocusLogView : public QWidget
{
    Q_OBJECT
public:
    explicit FocusLogView(BackgroundLog *log, QWidget *parent = nullptr);
    void refresh();
private:
    BackgroundLog *m_log;
    QPlainTextEdit *m_text;
    QLineEdit *m_search;
    QComboBox *m_source;
    QCheckBox *m_follow;
    QLabel *m_count;
    QVector<quint64> m_ids;
    bool m_updating = false;
};
