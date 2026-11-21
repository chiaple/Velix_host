#pragma once

#include <QPlainTextEdit>

// 写脚本用的编辑框：左边有行号，出错的那一行标红(行号旁边、整行底色)。
// 颜色都从主题取(Theme::color)，不写死
class CodeEditor : public QPlainTextEdit
{
    Q_OBJECT

public:
    explicit CodeEditor(QWidget *parent = nullptr);

    // 标出错的行(从 1 数)；0 = 不标
    void setErrorLine(int line);
    int errorLine() const { return m_errorLine; }
    int lineNumberAreaWidth() const;

protected:
    void resizeEvent(QResizeEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    class LineNumberArea;
    friend class LineNumberArea;
    void paintLineNumbers(QPaintEvent *event);
    void updateMargins();
    void updateHighlight();

    LineNumberArea *m_lineNumbers;
    int m_errorLine = 0;
};
