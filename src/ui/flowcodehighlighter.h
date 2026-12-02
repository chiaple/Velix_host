#pragma once

#include <QList>
#include <QSyntaxHighlighter>
#include <QTextCharFormat>

// 流程代码视图的语法高亮：关键字、文本、数字、变量、表达式、步骤名、注释各用一种颜色，
// 一眼分清哪些是数字、哪些是文本、哪些是变量。颜色从主题取(colors.json 的「代码视图」一组)，切换主题时跟着变
class FlowCodeHighlighter : public QSyntaxHighlighter
{
    Q_OBJECT

public:
    enum class Kind { Keyword, String, Number, Variable, Expression, Label, Comment };
    struct Span
    {
        int start = 0;
        int length = 0;
        Kind kind = Kind::Keyword;
    };
    // 把一行代码分成要上色的几段(没列出的部分用默认文字颜色)。不依赖界面，单元测试直接调用
    static QList<Span> classify(const QString &line, bool inTripleQuote = false, bool *outInTripleQuote = nullptr);
    // 每种类型对应的主题颜色名
    static QString colorKey(Kind kind);

    explicit FlowCodeHighlighter(QTextDocument *document);

protected:
    void highlightBlock(const QString &text) override;
};
