#include "ui/agentpanel.h"
#include "ui/agentcodeblock.h"

#include <QAbstractTextDocumentLayout>
#include <QAction>
#include <QTextBlock>
#include <QTextEdit>
#include <QTextTable>
#include <QClipboard>
#include <QFontDatabase>
#include <QFrame>
#include <QGraphicsOpacityEffect>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHash>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLineEdit>
#include <QLocale>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QRegularExpression>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QShowEvent>
#include <QStyle>
#include <QtMath>
#include <QTextDocument>
#include <QTextLayout>
#include <QTextOption>
#include <QTime>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <QWindow>

#include <memory>
#include <vector>

#include "ui/theme.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr int kTerminalAttachLines = 40;

// 自动换行的标签，缓存「给定宽度下的高度」。
class WrapLabel : public QLabel
{
public:
    explicit WrapLabel(const QString &text, QWidget *parent) : QLabel(text, parent) { init(); }
    explicit WrapLabel(QWidget *parent) : QLabel(parent) { init(); }

    int heightForWidth(int width) const override
    {
        const QString current = text();
        if (current != m_cachedText || textFormat() != m_cachedFormat) {
            m_cache.clear();
            m_cachedText = current;
            m_cachedFormat = textFormat();
        }
        auto it = m_cache.constFind(width);
        if (it != m_cache.cend()) {
            m_lastWidth = width;
            return it.value();
        }
        if (m_cache.size() > 8)
            m_cache.clear();
        const int height = QLabel::heightForWidth(width);
        m_cache.insert(width, height);
        m_lastWidth = width;
        return height;
    }

    QSize sizeHint() const override
    {
        if (text() == m_cachedText && textFormat() == m_cachedFormat && m_lastWidth > 0)
            return {m_lastWidth, m_cache.value(m_lastWidth)};
        const int w = width() > 0 ? width() : 200;
        return {w, heightForWidth(w)};
    }
    QSize minimumSizeHint() const override { return {0, fontMetrics().height()}; }

protected:
    void changeEvent(QEvent *event) override
    {
        if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange)
            m_cache.clear();
        QLabel::changeEvent(event);
    }

private:
    void init()
    {
        setWordWrap(true);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);  // 横向跟着卡片宽度走
    }

    mutable QHash<int, int> m_cache;  // 宽度 → 高度
    mutable QString m_cachedText;
    mutable Qt::TextFormat m_cachedFormat = Qt::AutoText;
    mutable int m_lastWidth = -1;
};

// 正在执行像素马赛克解码的单个字符（或代理对）
struct MosaicGlyph
{
    int start = 0;        // 在 m_fadeText 中的 UTF-16 起点
    int length = 1;       // 1，或代理对为 2
    float progress = 0.f; // 0.0 -> 1.0
    quint32 seed = 0;     // 由位置与码点派生的稳定种子
};

inline quint32 mosaicHash(quint32 x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

// 流式像素马赛克解码专用的整段纯文本标签：
// 1. 全程使用同一个控件，绝不拆行再合并，高度始终严格单调不减，彻底避免滚动条回弹；
// 2. 用 QTextLayout 原生绘制文字，并在解码中的字位置叠加 ctOS 风格细碎像素马赛克，零横向抖动；
// 3. 仅在文字或宽度变化时才重新排布 QTextLayout；仅在高度变化时才调用 updateGeometry()，
//    纯粹推进解码与透明度时只调 update() 重绘。
class FadeBlockLabel : public WrapLabel
{
public:
    explicit FadeBlockLabel(QWidget *parent) : WrapLabel(parent)
    {
        setTextFormat(Qt::PlainText);
        setTextInteractionFlags(Qt::TextSelectableByMouse);
    }

    // 返回高度是否发生变化
    bool setFadeState(const QString &plain,
                      const QList<QTextLayout::FormatRange> &formats,
                      const QList<MosaicGlyph> &mosaicGlyphs = {},
                      qint64 animTimeMs = 0)
    {
        if (formats.isEmpty() && mosaicGlyphs.isEmpty()) {
            const bool wasFading = m_fadingActive;
            m_fadingActive = false;
            m_fadeFormats.clear();
            m_mosaicGlyphs.clear();
            m_fadeText.clear();
            m_animTimeMs = 0;
            setProperty("fading", false);
            if (wasFading || text() != plain) {
                const int oldH = m_lastSentHeight;
                setTextFormat(Qt::PlainText);
                QLabel::setText(plain);
                const int w = width() > 0 ? width() : 200;
                const int newH = WrapLabel::heightForWidth(w);
                m_lastSentHeight = newH;
                return oldH != newH || wasFading;
            }
            return false;
        }

        const bool textChanged = !m_fadingActive || (m_fadeText != plain);
        // 只重画从「正在淡入的第一个字」所在行到底部这一段：前面已经定型的字不变。
        // 上一帧还在淡入、这一帧刚定型的字也要补画一次，所以取两帧里靠前的那个位置
        int firstFading = int(plain.size());
        if (!formats.isEmpty())
            firstFading = qMin(firstFading, formats.first().start);
        if (!mosaicGlyphs.isEmpty())
            firstFading = qMin(firstFading, mosaicGlyphs.first().start);
        const int repaintFrom = m_fadingActive ? qMin(m_fadeFrom, firstFading) : 0;
        m_fadeFrom = firstFading;
        m_fadingActive = true;
        setProperty("fading", true);
        m_fadeText = plain;
        m_fadeFormats = formats;
        m_mosaicGlyphs = mosaicGlyphs;
        m_animTimeMs = animTimeMs;
        if (textChanged)
            m_layoutDirty = true;

        const int w = width() > 0 ? width() : 200;
        const int newH = layoutHeightForWidth(w);
        const bool heightChanged = (newH != m_lastSentHeight);
        if (heightChanged) {
            m_lastSentHeight = newH;
            updateGeometry();
        } else {
            const int top = qMax(0, lineTopForPosition(repaintFrom));
            update(QRect(0, top, width(), height() - top));
        }
        return heightChanged;
    }

    bool hasHeightForWidth() const override
    {
        return m_fadingActive || WrapLabel::hasHeightForWidth();
    }

    int heightForWidth(int width) const override
    {
        if (m_fadingActive)
            return layoutHeightForWidth(width);
        return WrapLabel::heightForWidth(width);
    }

    QSize sizeHint() const override
    {
        if (m_fadingActive) {
            const int w = width() > 0 ? width() : 200;
            return {w, layoutHeightForWidth(w)};
        }
        return WrapLabel::sizeHint();
    }

protected:
    void paintEvent(QPaintEvent *event) override
    {
        if (!m_fadingActive) {
            WrapLabel::paintEvent(event);
            return;
        }
        const QRect cr = contentsRect();
        const int drawW = cr.width() > 0 ? cr.width() : (width() > 0 ? width() : 200);
        ensureLayout(drawW);
        QPainter painter(this);
        const QColor textColor = palette().color(QPalette::WindowText);
        painter.setPen(textColor);
        // 先绘制已完成或正在渐显的真实字形
        const QRectF clipRect = event->rect();
        const QPointF origin = cr.topLeft();
        drawParagraphs(&painter, origin, clipRect);

        if (m_mosaicGlyphs.isEmpty())
            return;

        // 在正在解码的字符矩形上叠加 Watch Dogs ctOS 风格像素马赛克
        painter.setRenderHint(QPainter::Antialiasing, false);
        painter.setPen(Qt::NoPen);
        QColor accentColor = palette().color(QPalette::Highlight);
        if (!accentColor.isValid())
            accentColor = QColor(56, 189, 248);

        const quint32 step = quint32(qMax<qint64>(0, m_animTimeMs) / 42);

        for (const MosaicGlyph &g : std::as_const(m_mosaicGlyphs)) {
            if (g.start < 0 || g.start + g.length > m_fadeText.size())
                continue;
            if (m_fadeText.at(g.start).isSpace())
                continue;

            const Paragraph *para = paragraphAt(g.start);
            if (!para)
                continue;
            QTextLine line = para->layout->lineForTextPosition(g.start - para->start);
            if (!line.isValid())
                continue;

            const qreal lineTop = origin.y() + para->y + line.y();
            const qreal lineBottom = lineTop + line.height();
            if (lineBottom < clipRect.top() || lineTop > clipRect.bottom())
                continue;

            const qreal x1 = line.cursorToX(g.start - para->start);
            const qreal x2 = line.cursorToX(g.start - para->start + g.length);
            const qreal gx = origin.x() + qMin(x1, x2);
            const qreal gw = qMax(qAbs(x2 - x1), 3.0);
            const qreal gy = lineTop + line.height() * 0.14;
            const qreal gh = qMax(4.0, line.height() * 0.74);

            const int cols = (gw >= gh * 0.72) ? 3 : 2;
            const int rows = 3;
            const qreal cellW = gw / cols;
            const qreal cellH = gh / rows;
            const qreal gapX = cellW >= 3.2 ? 1.0 : 0.0;
            const qreal gapY = cellH >= 3.2 ? 1.0 : 0.0;
            const float p = qBound(0.0f, g.progress, 1.0f);

            for (int r = 0; r < rows; ++r) {
                for (int c = 0; c < cols; ++c) {
                    const quint32 cellId = quint32(r * 4 + c);
                    const quint32 baseH = mosaicHash(g.seed ^ (cellId * 0x9e3779b9u));
                    const float cellThresh = 0.24f + float(baseH & 0xFFu) / 255.0f * 0.56f;
                    const quint32 dynH = mosaicHash(baseH ^ (step * 0x85ebca6bu));

                    bool draw = false;
                    bool useAccent = false;
                    int alpha = 0;

                    if (p < 0.28f) {
                        if ((dynH & 0xFFu) < 178u) {
                            draw = true;
                            useAccent = ((dynH >> 8) & 0xFFu) < 78u;
                            const float fadeInRamp = qBound(0.0f, p / 0.08f, 1.0f);
                            const int rawAlpha = 130 + int((dynH >> 16) & 0x7Fu);
                            alpha = qRound(rawAlpha * fadeInRamp);
                        }
                    } else if (p < 0.82f) {
                        if (p <= cellThresh + 0.08f) {
                            if (p >= cellThresh - 0.06f) {
                                draw = true;
                                useAccent = true;
                                const float sparkT = qBound(0.0f, (cellThresh + 0.08f - p) / 0.14f, 1.0f);
                                alpha = qRound(225.0f * sparkT);
                            } else if ((dynH & 0xFFu) < 180u) {
                                draw = true;
                                useAccent = ((dynH >> 8) & 0xFFu) < 92u;
                                const float taper = qBound(0.0f, (cellThresh - p) / 0.45f, 1.0f);
                                const int rawAlpha = 115 + int((dynH >> 16) & 0x7Fu);
                                alpha = qRound(rawAlpha * (0.45f + 0.55f * taper));
                            }
                        }
                    } else {
                        const int totalCells = cols * rows;
                        if ((g.seed & 3u) == 0u && int(cellId) == int(baseH % quint32(totalCells))) {
                            draw = true;
                            useAccent = true;
                            const float tailT = qBound(0.0f, (1.0f - p) / 0.18f, 1.0f);
                            alpha = qRound(150.0f * tailT);
                        }
                    }

                    if (!draw || alpha <= 2)
                        continue;

                    QColor color = useAccent ? accentColor : textColor;
                    color.setAlpha(qBound(0, alpha, 255));
                    const QRect rect(qRound(gx + c * cellW),
                                     qRound(gy + r * cellH),
                                     qMax(1, qRound(cellW - gapX)),
                                     qMax(1, qRound(cellH - gapY)));
                    painter.fillRect(rect, color);
                }
            }
        }
    }

    void changeEvent(QEvent *event) override
    {
        if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange)
            m_layoutDirty = true;
        WrapLabel::changeEvent(event);
    }

private:
    // 每个自然段一个 QTextLayout。回复只会在末尾追加，所以文字变了只重排最后一段和新加的段，
    // 前面的段落不动：每帧的排版开销跟新增的字数有关，跟整段回复多长无关
    struct Paragraph
    {
        int start = 0;   // 在 m_fadeText 中的起点
        int length = 0;  // 不含换行符
        qreal y = 0;
        qreal height = 0;
        std::unique_ptr<QTextLayout> layout;
    };

    void layoutParagraph(Paragraph &para, int width) const
    {
        para.layout = std::make_unique<QTextLayout>(m_fadeText.mid(para.start, para.length), font());
        QTextOption opt;
        opt.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        para.layout->setTextOption(opt);
        para.layout->beginLayout();
        qreal y = 0;
        for (;;) {
            QTextLine line = para.layout->createLine();
            if (!line.isValid())
                break;
            line.setLineWidth(width);
            line.setPosition(QPointF(0, y));
            y += line.height();
        }
        para.layout->endLayout();
        para.height = y;
    }

    void ensureLayout(int width) const
    {
        const int w = qMax(1, width);
        if (!m_layoutDirty && m_layoutWidth == w && m_layoutText.size() == m_fadeText.size()
            && m_layoutText == m_fadeText)
            return;

        // 宽度、字体没变，新文字只是在后面追加：保留最后一段之前的段落
        size_t keep = 0;
        if (!m_layoutDirty && m_layoutWidth == w && !m_paragraphs.empty() && m_fadeText.startsWith(m_layoutText))
            keep = m_paragraphs.size() - 1;
        m_paragraphs.resize(keep);

        int start = keep > 0 ? m_paragraphs.back().start + m_paragraphs.back().length + 1 : 0;
        qreal y = keep > 0 ? m_paragraphs.back().y + m_paragraphs.back().height : 0;
        for (;;) {
            const int newline = int(m_fadeText.indexOf(QLatin1Char('\n'), start));
            Paragraph para;
            para.start = start;
            para.length = (newline < 0 ? int(m_fadeText.size()) : newline) - start;
            para.y = y;
            layoutParagraph(para, w);
            y += para.height;
            m_paragraphs.push_back(std::move(para));
            if (newline < 0)
                break;
            start = newline + 1;
        }

        m_layoutHeight = y;
        m_layoutWidth = w;
        m_layoutText = m_fadeText;
        m_layoutDirty = false;
    }

    const Paragraph *paragraphAt(int pos) const
    {
        // 淡入的字都在末尾，从后往前找
        for (auto it = m_paragraphs.rbegin(); it != m_paragraphs.rend(); ++it) {
            if (pos >= it->start)
                return pos <= it->start + it->length ? &*it : nullptr;
        }
        return nullptr;
    }

    int lineTopForPosition(int pos) const
    {
        const Paragraph *para = paragraphAt(qMin(pos, int(m_fadeText.size())));
        if (!para)
            return 0;
        const QTextLine line = para->layout->lineForTextPosition(pos - para->start);
        return contentsRect().top() + qFloor(para->y + (line.isValid() ? line.y() : 0));
    }

    void drawParagraphs(QPainter *painter, const QPointF &origin, const QRectF &clip) const
    {
        QList<QTextLayout::FormatRange> local;
        for (const Paragraph &para : m_paragraphs) {
            const qreal top = origin.y() + para.y;
            if (top > clip.bottom())
                break;
            if (top + para.height < clip.top())
                continue;
            local.clear();
            for (const QTextLayout::FormatRange &range : m_fadeFormats) {
                const int from = qMax(range.start, para.start);
                const int to = qMin(range.start + range.length, para.start + para.length);
                if (from >= to)
                    continue;
                QTextLayout::FormatRange r = range;
                r.start = from - para.start;
                r.length = to - from;
                local.append(r);
            }
            const QPointF pos(origin.x(), top);
            para.layout->draw(painter, pos, local, clip);  // clip 用绘制坐标，draw 自己减去 pos
        }
    }

    int layoutHeightForWidth(int width) const
    {
        const QMargins cm = contentsMargins();
        const int innerW = qMax(1, width - cm.left() - cm.right() - 2 * margin());
        ensureLayout(innerW);
        return qMax(fontMetrics().height(), qCeil(m_layoutHeight)) + cm.top() + cm.bottom() + 2 * margin();
    }

    bool m_fadingActive = false;
    QString m_fadeText;
    QList<QTextLayout::FormatRange> m_fadeFormats;
    QList<MosaicGlyph> m_mosaicGlyphs;
    qint64 m_animTimeMs = 0;
    int m_fadeFrom = 0;
    mutable std::vector<Paragraph> m_paragraphs;
    mutable qreal m_layoutHeight = 0;
    mutable int m_layoutWidth = -1;
    mutable QString m_layoutText;
    mutable bool m_layoutDirty = true;
    int m_lastSentHeight = -1;
};

// 模型输出不可信。禁止从本地或网络加载资源，图片只显示替代文字。
class ReplyDocument final : public QTextDocument
{
public:
    using QTextDocument::QTextDocument;

protected:
    QVariant loadResource(int, const QUrl &) override { return {}; }
};

// 流式阶段仍用增量排版。整段结束后只解析一次，和打开历史会话走相同路径。
class MarkdownReply final : public QTextEdit
{
public:
    MarkdownReply(const QString &source, QWidget *parent) : QTextEdit(parent)
    {
        setObjectName(QStringLiteral("aiMarkdownReply"));
        setReadOnly(true);
        setAcceptDrops(false);
        setTextInteractionFlags(Qt::TextSelectableByMouse);
        setFrameShape(QFrame::NoFrame);
        setStyleSheet(QStringLiteral("QTextEdit#aiMarkdownReply { background: transparent; padding: 0; border: none; }"));
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        auto *doc = new ReplyDocument(this);
        doc->setDefaultFont(font());
        doc->setDocumentMargin(0);
        doc->setIndentWidth(21);
        doc->setUndoRedoEnabled(false);
        setDocument(doc);
        const QTextDocument::MarkdownFeatures features = QTextDocument::MarkdownDialectGitHub;
        doc->setMarkdown(source, features | QTextDocument::MarkdownNoHTML);
        QTextCursor image(doc);
        while (!(image = doc->find(QString(QChar::ObjectReplacementCharacter), image)).isNull()) {
            if (image.charFormat().isImageFormat()) {
                const QString alt = image.charFormat().stringProperty(QTextFormat::ImageAltText);
                image.insertText(alt.isEmpty() ? QStringLiteral("[…]") : alt, QTextCharFormat());
            }
        }
        for (auto *frame : doc->rootFrame()->childFrames()) {
            if (auto *table = qobject_cast<QTextTable *>(frame)) {
                auto format = table->format();
                format.setBorderBrush(Theme::color(QStringLiteral("border")));
                format.setCellPadding(4);
                table->setFormat(format);
            }
        }
        for (auto block = doc->begin(); block.isValid(); block = block.next()) {
            auto format = block.blockFormat();
            if (format.hasProperty(QTextFormat::BlockCodeLanguage) || format.nonBreakableLines()) {
                format.setNonBreakableLines(true);
                format.setBackground(Theme::color(QStringLiteral("accentSoft")));
                QTextCursor(block).setBlockFormat(format);
            }
        }
        // 正文高度跟随侧栏宽度；放不下的代码和宽表格允许横向滚动。
        connect(doc->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged,
                this, [this] { fitHeight(); });
        doc->setTextWidth(qMax(200, parent->width()));
        fitHeight();
    }

protected:
    void wheelEvent(QWheelEvent *event) override
    {
        if ((event->angleDelta().x() || event->pixelDelta().x()) && horizontalScrollBar()->maximum())
            QTextEdit::wheelEvent(event);
        else
            event->ignore(); // 纵向滚动始终交给整个对话
    }

private:
    void fitHeight()
    {
        const auto size = document()->size();
        const int bar = size.width() > viewport()->width() ? horizontalScrollBar()->sizeHint().height() : 0;
        setFixedHeight(qCeil(size.height()) + bar);
    }
};

// 按行识别 Markdown 围栏，保留缩进、空行以及代码中的较短围栏。
void addReplyParts(QWidget *body, const QString &source)
{
    static const QRegularExpression opening(QStringLiteral(R"(^ {0,3}(`{3,}|~{3,})[ \t]*([^ \t]*).*$)"));
    const auto lines = QStringView(source).split('\n');
    const auto slice = [&](int begin, int end) {
        if (begin >= end)
            return QString();
        const auto *first = lines[begin].data();
        const auto last = lines[end - 1];
        return QString(first, last.data() + last.size() - first);
    };
    int start = 0;
    const auto prose = [&](int end) {
        while (start < end && lines[start].trimmed().isEmpty())
            ++start;
        while (start < end && lines[end - 1].trimmed().isEmpty())
            --end;
        if (start < end)
            body->layout()->addWidget(new MarkdownReply(slice(start, end), body));
    };
    for (int i = 0; i < lines.size(); ++i) {
        const auto match = opening.matchView(lines[i]);
        if (!match.hasMatch() || (match.capturedView(1).front() == QLatin1Char('`')
                                  && lines[i].mid(match.capturedEnd(1)).contains(QLatin1Char('`'))))
            continue;
        prose(i);
        const auto fence = match.capturedView(1);
        const QString language = match.captured(2);
        start = ++i;
        for (; i < lines.size(); ++i) {
            const auto end = lines[i].trimmed();
            if (end.startsWith(fence) && lines[i].indexOf(fence.front()) <= 3
                && std::all_of(end.begin(), end.end(), [&](QChar c) { return c == fence.front(); }))
                break;
        }
        const QString code = slice(start, i);
        body->layout()->addWidget(agentCodeBlock(language, code, body));
        start = i + 1;
    }
    prose(lines.size());
}

void showReply(QWidget *body, const QString &source, FadeBlockLabel *stream = nullptr)
{
    // 普通消息保留原有换行和空行，避免 Markdown 合并单换行。
    static const QRegularExpression markup(QStringLiteral(
        R"((?:[*`\[]|\b_\S|~~|https?://|^ {0,3}(?:#{1,6}\s|>|[-+]\s|\d+[.)]\s|---|===|\|)|\|\s*:?-+|^ {4}\S))"),
        QRegularExpression::MultilineOption);
    if (markup.match(source).hasMatch()) {
        if (stream) {
            stream->hide();
            stream->deleteLater();
        }
        addReplyParts(body, source);
    } else {
        if (!stream) {
            stream = new FadeBlockLabel(body);
            body->layout()->addWidget(stream);
        }
        stream->setFadeState(source, {});
    }
}

} // namespace

AgentPanel::AgentPanel(const Ai::ToolHost &host, QWidget *parent)
    : QWidget(parent)
    , m_host(host)
    , m_client(new Ai::Client(this))
{
    setObjectName("aiPanel");
    setAttribute(Qt::WA_StyledBackground);
    m_scroll = new QScrollArea(this);
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    m_chatBody = new QWidget;
    m_chatLayout = new QVBoxLayout(m_chatBody);
    m_chatLayout->setContentsMargins(0, 4, 0, 4);
    m_chatLayout->setSpacing(12);

    // 空状态欢迎卡 + 快捷提问
    m_welcome = new QFrame(m_chatBody);
    auto *welcomeLayout = new QVBoxLayout(m_welcome);
    welcomeLayout->setContentsMargins(6, 16, 6, 16);
    welcomeLayout->setSpacing(9);
    welcomeLayout->addStretch();
    auto *mark = new QLabel(m_welcome);
    const auto updateMark = [mark] {
        mark->setPixmap(Theme::aiIcon(40).pixmap(QSize(40, 40), mark->devicePixelRatioF()));
    };
    updateMark();
    connect(Theme::notifier(), &Theme::Notifier::changed, mark, updateMark);
    mark->setObjectName("aiMark");
    mark->setAlignment(Qt::AlignCenter);
    welcomeLayout->addWidget(mark);
    m_welcomeTitle = new QLabel(m_welcome);
    m_welcomeTitle->setObjectName("aiWelcomeTitle");
    m_welcomeTitle->setAlignment(Qt::AlignCenter);
    m_welcomeTitle->setWordWrap(true);
    updateWelcomeGreeting();
    welcomeLayout->addWidget(m_welcomeTitle);
    welcomeLayout->addSpacing(10);

    const QList<QPair<QString, QString>> quickPrompts = {
        {tr("分析最近终端日志"), tr("请查看最近的终端日志与软件状态，帮我分析设备当前状态和可能的问题。")},
        {tr("整理工作台控件布局"), tr("请读取当前工作台布局和通道列表，帮我把控件整理排列得更清晰合理。")},
        {tr("检查并优化当前流程"), tr("请读取当前自动化方案，检查现有流程与规则是否有潜在问题，并给出优化建议。")},
    };
    for (const auto &item : quickPrompts) {
        auto *btn = new QPushButton(item.first + QStringLiteral("    ↗"), m_welcome);
        btn->setProperty("role", "aiSuggestion");
        btn->setProperty("size", "small");
        const QString prompt = item.second;
        connect(btn, &QPushButton::clicked, this, [this, prompt] { sendUserInput(prompt); });
        welcomeLayout->addWidget(btn);
    }

    welcomeLayout->addStretch();
    m_chatLayout->addWidget(m_welcome, 3);
    m_chatLayout->addStretch();
    m_scroll->setWidget(m_chatBody);

    // ---- 顶部对话栏：当前对话标题(点开切换、重命名、删除) + 新建对话 ----
    m_conversationButton = new QPushButton(this);
    m_conversationButton->setObjectName(QStringLiteral("aiConversationButton"));
    m_conversationButton->setProperty("role", "aiGhost");
    m_conversationButton->setFlat(true);
    m_conversationButton->setCursor(Qt::PointingHandCursor);
    m_conversationButton->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);  // 宽度不随标题变
    m_conversationButton->setToolTip(tr("对话列表"));
    m_conversationMenu = new QMenu(m_conversationButton);
    connect(m_conversationMenu, &QMenu::aboutToShow, this, &AgentPanel::rebuildConversationMenu);
    m_conversationButton->setMenu(m_conversationMenu);
    m_conversationButton->installEventFilter(this);  // 宽度变了重新截断标题

    m_newConversationButton = new QToolButton(this);
    m_newConversationButton->setObjectName(QStringLiteral("aiNewConversationButton"));
    m_newConversationButton->setProperty("role", "aiGhost");
    m_newConversationButton->setCursor(Qt::PointingHandCursor);
    m_newConversationButton->setAccessibleName(tr("新建对话"));
    m_newConversationButton->setToolTip(tr("新建对话"));
    Theme::setButtonIcon(m_newConversationButton, QStringLiteral("compose"), QStringLiteral("mutedText"), 17,
                         QStringLiteral("text"));
    connect(m_newConversationButton, &QToolButton::clicked, this, &AgentPanel::newConversation);

    m_conversationBar = new QWidget(this);
    auto *topRow = new QHBoxLayout(m_conversationBar);
    topRow->setContentsMargins(0, 0, 0, 0);
    topRow->setSpacing(4);
    topRow->addWidget(m_conversationButton, 1);
    topRow->addWidget(m_newConversationButton);

    // ---- 底部一体化极简输入卡片 ----
    m_composer = new QFrame(this);
    m_composer->setObjectName(QStringLiteral("aiComposer"));
    auto *composerLayout = new QVBoxLayout(m_composer);
    composerLayout->setContentsMargins(10, 9, 10, 9);
    composerLayout->setSpacing(4);

    m_input = new QPlainTextEdit(m_composer);
    m_input->setObjectName(QStringLiteral("aiPromptInput"));
    m_input->setPlaceholderText(tr("输入问题或指令…"));
    m_input->setToolTip(tr("Enter 发送，Shift+Enter 换行"));
    m_input->setFrameShape(QFrame::NoFrame);
    m_input->installEventFilter(this);
    connect(m_input, &QPlainTextEdit::textChanged, this, &AgentPanel::updateInputHeight);
    updateInputHeight();

    m_configButton = new QPushButton(m_composer);
    m_configButton->setObjectName(QStringLiteral("aiConfigButton"));
    m_configButton->setProperty("role", "aiGhost");
    m_configButton->setFlat(true);
    m_configButton->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    m_configButton->setMinimumWidth(0);
    m_configButton->setCursor(Qt::PointingHandCursor);
    connect(m_configButton, &QPushButton::clicked, this, &AgentPanel::configureRequested);

    m_menuButton = new QToolButton(m_composer);
    m_menuButton->setObjectName(QStringLiteral("aiMenuButton"));
    m_menuButton->setProperty("role", "aiGhost");
    Theme::setButtonIcon(m_menuButton, "plus", "text", 16);
    m_menuButton->setAccessibleName(tr("对话选项"));
    m_menuButton->setPopupMode(QToolButton::InstantPopup);
    m_menuButton->setCursor(Qt::PointingHandCursor);

    auto *menu = new QMenu(m_menuButton);
    m_autoApproveAction = menu->addAction(tr("全权自动执行"));
    m_autoApproveAction->setCheckable(true);
    m_autoApproveAction->setChecked(QSettings().value(QStringLiteral("ai/autoApprove"), true).toBool());
    connect(m_autoApproveAction, &QAction::toggled, this, [this](bool on) {
        QSettings().setValue(QStringLiteral("ai/autoApprove"), on);
        updateAutoApproveUi();
    });

    m_attachTerminalAction = menu->addAction(tr("附带终端日志"));
    m_attachTerminalAction->setCheckable(true);
    m_attachTerminalAction->setChecked(false);
    connect(m_attachTerminalAction, &QAction::toggled, this, [this](bool) {
        updateAutoApproveUi();
    });

    menu->addSeparator();
    QAction *configAction = menu->addAction(tr("配置 API…"));
    connect(configAction, &QAction::triggered, this, &AgentPanel::configureRequested);
    m_menuButton->setMenu(menu);
    updateAutoApproveUi();

    m_sendButton = new QPushButton(QStringLiteral("↑"), m_composer);
    m_sendButton->setObjectName(QStringLiteral("aiSendButton"));
    m_sendButton->setFlat(true);
    m_sendButton->setCursor(Qt::PointingHandCursor);
    m_sendButton->setFixedSize(30, 30);
    m_sendButton->setAccessibleName(tr("发送"));
    m_sendButton->setToolTip(tr("发送 (Enter)"));
    m_sendButton->setProperty("hasText", false);
    m_sendButton->setProperty("busy", false);
    connect(m_sendButton, &QPushButton::clicked, this, [this] {
        if (m_client->isBusy()) {
            m_client->abort();
            m_pendingTools.clear();
            flushReveal();
            finalizeInterruptedReply(true);
            m_streamingBody = nullptr;
            setBusy(false);
            appendErrorCard(tr("已停止生成"));
            saveConversation();
            return;
        }
        sendUserInput();
    });

    auto *bottomRow = new QHBoxLayout;
    bottomRow->setContentsMargins(0, 0, 0, 0);
    bottomRow->setSpacing(4);
    bottomRow->addWidget(m_menuButton);
    bottomRow->addStretch(1);
    bottomRow->addWidget(m_configButton);
    bottomRow->addWidget(m_sendButton);

    composerLayout->addWidget(m_input);
    composerLayout->addLayout(bottomRow);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(11, 5, 11, 11);
    layout->setSpacing(9);
    layout->addWidget(m_conversationBar);
    layout->addWidget(m_scroll, 1);
    layout->addWidget(m_composer);

    // ---- 统一动画定时器（文字淡入 + 弹簧跟随同帧完成，和屏幕刷新率匹配）----
    m_animTimer = new QTimer(this);
    m_animTimer->setTimerType(Qt::PreciseTimer);
    updateAnimInterval();
    connect(m_animTimer, &QTimer::timeout, this, &AgentPanel::animTick);
    m_animClock.start();

    connect(m_scroll->verticalScrollBar(), &QScrollBar::valueChanged, this, [this](int value) {
        if (m_scrollingByAnimation)
            return;  // 自动跟随在改位置：不是用户翻看
        if (value >= m_scroll->verticalScrollBar()->maximum() - 2)
            m_stickToBottom = true;
    });
    connect(m_scroll->verticalScrollBar(), &QScrollBar::rangeChanged, this, [this](int, int) {
        if (m_stickToBottom)
            smoothScrollToBottom();
    });
    // 用户动了滚轮、拖了滚动条：停下自动跟随，交给用户
    m_scroll->viewport()->installEventFilter(this);
    connect(m_scroll->verticalScrollBar(), &QScrollBar::sliderPressed, this, [this] { stopFollowing(); });

    connect(m_client, &Ai::Client::deltaText, this, [this](const QString &chunk) {
        if (!m_streamingBody) {
            flushReveal();  // 上一段回复还没显示完：先显示完再开新卡片
            m_streamingBody = appendReplyCard();
            m_revealBody = m_streamingBody;
            m_revealLabel = new FadeBlockLabel(m_revealBody);
            m_revealBody->layout()->addWidget(m_revealLabel);
            m_revealPlain.clear();
            m_solidLen = 0;
            m_fadingChars.clear();
        }
        queueReveal(chunk);
    });
    connect(m_client, &Ai::Client::responseFinished, this, [this](const Ai::Message &assistantMsg) {
        m_streamingBody = nullptr;
        if (m_revealBody && m_revealPending.isEmpty() && m_fadingChars.isEmpty())
            finishReveal();
        const bool emptyReply = assistantMsg.content.isEmpty() && assistantMsg.toolCalls.isEmpty()
                                && assistantMsg.anthropicContent.isEmpty();
        if (emptyReply) {
            setBusy(false);
            appendErrorCard(tr("模型返回了空回复"));
            return;
        }
        m_history.append(assistantMsg);
        if (assistantMsg.toolCalls.isEmpty()) {
            setBusy(false);
            saveConversation();
            return;
        }
        m_pendingTools = assistantMsg.toolCalls;
        processNextPendingTool();
    });
    connect(m_client, &Ai::Client::errorOccurred, this, [this](const QString &err) {
        if (!m_streamingBody && retryWithSmallerContext(err))
            return;
        flushReveal();
        finalizeInterruptedReply(false);
        m_streamingBody = nullptr;
        m_pendingTools.clear();
        setBusy(false);
        appendErrorCard(err);
        saveConversation();
    });

    refreshConfig();

    m_contextChars = qMax(int(kMinContextChars),
                          QSettings().value(QStringLiteral("ai/contextChars"), int(kDefaultContextChars)).toInt());
    // 打开上次的对话
    const QString lastId = QSettings().value(QStringLiteral("ai/currentConversation")).toString();
    if (!lastId.isEmpty() && m_store.load(lastId, &m_conversation)) {
        m_history = m_conversation.messages;
        Ai::repairToolResults(m_history);
        renderHistory();
    } else {
        m_conversation = {};
    }
    updateConversationTitle();
}

void AgentPanel::refreshConfig()
{
    m_config = Ai::Config::load(false);  // 只看有没有 Key，不读出来：发消息时再读
    QString reason;
    if (m_config.isReady(&reason)) {
        const QString elided = m_configButton->fontMetrics().elidedText(m_config.model, Qt::ElideRight, 140);
        m_configButton->setText(elided + QStringLiteral("  ⌄"));
        m_configButton->setToolTip(tr("当前模型：%1\n%2\n点击修改配置").arg(m_config.model, m_config.endpointUrl().toString()));
        m_configButton->setProperty("unconfigured", false);
    } else {
        m_configButton->setText(tr("未配置 API"));
        m_configButton->setToolTip(reason);
        m_configButton->setProperty("unconfigured", true);
    }
    m_configButton->style()->unpolish(m_configButton);
    m_configButton->style()->polish(m_configButton);
}

bool AgentPanel::autoApprove() const
{
    return m_autoApproveAction && m_autoApproveAction->isChecked();
}

void AgentPanel::setAutoApprove(bool enabled)
{
    if (m_autoApproveAction)
        m_autoApproveAction->setChecked(enabled);
}

void AgentPanel::updateAutoApproveUi()
{
    if (!m_menuButton)
        return;
    const QString modeText = autoApprove() ? tr("全权自动执行：开启") : tr("全权自动执行：关闭（写操作需确认）");
    const QString logText = (m_attachTerminalAction && m_attachTerminalAction->isChecked())
                                ? tr("附带终端日志：开启")
                                : tr("附带终端日志：关闭");
    m_menuButton->setToolTip(tr("对话选项\n%1\n%2").arg(modeText, logText));
}

void AgentPanel::updateInputHeight()
{
    if (!m_input)
        return;
    const int lineH = qMax(16, m_input->fontMetrics().lineSpacing());
    const int lines = qBound(2, int(std::ceil(m_input->document()->size().height())), 5);
    const int target = lines * lineH + 10;
    if (m_input->height() != target)
        m_input->setFixedHeight(target);
    if (m_sendButton) {
        const bool hasText = !m_input->toPlainText().trimmed().isEmpty();
        if (m_sendButton->property("hasText").toBool() != hasText) {
            m_sendButton->setProperty("hasText", hasText);
            m_sendButton->style()->unpolish(m_sendButton);
            m_sendButton->style()->polish(m_sendButton);
            m_sendButton->update();
        }
    }
}

void AgentPanel::updateAnimInterval()
{
    if (!m_animTimer)
        return;
    qreal hz = 60.0;
    if (window() && window()->windowHandle() && window()->windowHandle()->screen())
        hz = window()->windowHandle()->screen()->refreshRate();
    else if (QGuiApplication::primaryScreen())
        hz = QGuiApplication::primaryScreen()->refreshRate();
    if (hz < 30.0)
        hz = 60.0;
    const int intervalMs = qBound(7, int(std::round(1000.0 / hz)), 16);
    if (m_animTimer->interval() != intervalMs)
        m_animTimer->setInterval(intervalMs);
}

void AgentPanel::ensureAnimRunning()
{
    updateAnimInterval();
    if (!m_animTimer->isActive())
        m_animTimer->start();
}

void AgentPanel::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    updateAnimInterval();
    if (m_welcome && m_welcome->isVisible())
        updateWelcomeGreeting();
}

QString AgentPanel::greetingForHour(int hour)
{
    const int h = ((hour % 24) + 24) % 24;
    if (h >= 5 && h <= 8)
        return tr("早上好，今天想做什么？");
    if (h >= 9 && h <= 11)
        return tr("上午好，今天想做什么？");
    if (h >= 12 && h <= 13)
        return tr("中午好，需要协助什么？");
    if (h >= 14 && h <= 17)
        return tr("下午好，现在想做什么？");
    if (h >= 18 && h <= 22)
        return tr("晚上好，今晚想做什么？");
    return tr("夜深了，还在忙什么？");
}

void AgentPanel::updateWelcomeGreeting()
{
    if (m_welcomeTitle)
        m_welcomeTitle->setText(greetingForHour(QTime::currentTime().hour()));
}

bool AgentPanel::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == m_conversationButton && event->type() == QEvent::Resize) {
        updateConversationTitle();
        return QWidget::eventFilter(watched, event);
    }
    if (watched == m_scroll->viewport() && event->type() == QEvent::Wheel) {
        auto *wheel = static_cast<QWheelEvent *>(event);
        const int dy = wheel->pixelDelta().y() != 0 ? wheel->pixelDelta().y() : wheel->angleDelta().y();
        if (dy > 0)
            stopFollowing();  // 往上滚：哪怕只动了一点，也不再把视图拉回底部
        return QWidget::eventFilter(watched, event);
    }
    if (watched == m_input) {
        if (event->type() == QEvent::FocusIn || event->type() == QEvent::FocusOut) {
            if (m_composer) {
                m_composer->setProperty("focused", event->type() == QEvent::FocusIn);
                m_composer->style()->unpolish(m_composer);
                m_composer->style()->polish(m_composer);
                m_composer->update();
            }
        } else if (event->type() == QEvent::KeyPress) {
            auto *ke = static_cast<QKeyEvent *>(event);
            if ((ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter)
                && !(ke->modifiers() & Qt::ShiftModifier)) {
                if (!m_client->isBusy() && !m_executingTool && m_pendingTools.isEmpty() && !m_awaitingApproval)
                    sendUserInput();
                return true;
            }
        }
    }
    return QWidget::eventFilter(watched, event);
}

void AgentPanel::sendUserInput(const QString &overridePrompt)
{
    if (m_client->isBusy() || m_executingTool || !m_pendingTools.isEmpty() || m_awaitingApproval)
        return;

    m_config = Ai::Config::load();
    QString reason;
    if (!m_config.isReady(&reason)) {
        appendErrorCard(reason);
        return;
    }

    const QString text = overridePrompt.isEmpty() ? m_input->toPlainText().trimmed() : overridePrompt.trimmed();
    if (text.isEmpty())
        return;
    if (overridePrompt.isEmpty())
        m_input->clear();

    const bool wasWelcome = m_welcome->isVisible();
    m_welcome->hide();
    appendUserMessage(text);
    if (wasWelcome) {
        if (m_chatBody->layout())
            m_chatBody->layout()->activate();
        m_chatBody->adjustSize();
        m_followActive = false;
        m_followPos = 0;
        m_followVelocity = 0;
        m_followTargetLast = 0;
        m_followTargetVel = 0;
        m_scrollingByAnimation = true;
        m_scroll->verticalScrollBar()->setValue(0);
        m_scrollingByAnimation = false;
    }

    QString contentForModel = text;
    if (m_attachTerminalAction && m_attachTerminalAction->isChecked() && m_host.readRecentTerminal) {
        const QStringList lines = m_host.readRecentTerminal(kTerminalAttachLines);
        if (!lines.isEmpty()) {
            contentForModel += QStringLiteral("\n\n[Recent terminal output]\n") + lines.join(QLatin1Char('\n'));
        }
    }

    // 系统提示词每次用最新的(读回的旧对话里可能是旧版本的)
    QString sys = Ai::defaultSystemPrompt();
    if (!m_config.extraSystemPrompt.trimmed().isEmpty())
        sys += QStringLiteral("\n\n## User Custom Instructions\n") + m_config.extraSystemPrompt.trimmed();
    if (!m_history.isEmpty() && m_history.first().role == QLatin1String("system"))
        m_history.first().content = sys;
    else
        m_history.prepend(Ai::Message{QStringLiteral("system"), sys, {}, {}, {}, {}});
    m_history.append(Ai::Message{QStringLiteral("user"), contentForModel, {}, {}, {}, {}});
    m_stepCount = 0;
    saveConversation();
    startModelTurn();
}

void AgentPanel::startModelTurn()
{
    if (m_stepCount >= kMaxAgentSteps) {
        setBusy(false);
        appendErrorCard(tr("已达到单次对话最大工具调用步数（%1 步），请继续追问以接着执行").arg(kMaxAgentSteps));
        return;
    }
    if (!m_config.keyLoaded) {
        m_config = Ai::Config::load();
        QString reason;
        if (!m_config.isReady(&reason)) {
            setBusy(false);
            appendErrorCard(reason);
            return;
        }
    }
    ++m_stepCount;
    m_contextRetried = false;
    setBusy(true);
    m_streamingBody = nullptr;
    m_client->send(m_config, Ai::compactHistory(m_history, m_contextChars), Ai::defaultTools());
}

void AgentPanel::processNextPendingTool()
{
    if (!m_pendingTools.isEmpty()) {
        const Ai::ToolCall call = m_pendingTools.takeFirst();
        if (!autoApprove() && Ai::toolRequiresApproval(call.name)) {
            m_awaitingApproval = true;
            setBusy(false);
            appendApprovalCard(call);
            return;
        }
        executePendingTool(call, [this, call](Ai::ToolResult res) {
            appendToolPill(Ai::toolDisplayTitle(call.name), res.ok, res.output.left(240));
            finishPendingTool(call, res.output, res.ok);
        });
        return;
    }
    startModelTurn();
}

void AgentPanel::executePendingTool(const Ai::ToolCall &call, Ai::ToolDone done)
{
    const QPointer<AgentPanel> guard(this);
    m_executingTool = true;
    m_sendButton->setEnabled(false);
    m_input->setReadOnly(true);
    Ai::executeTool(call, m_host, [guard, done = std::move(done)](Ai::ToolResult result) {
        if (!guard)
            return;
        QTimer::singleShot(0, guard, [guard, done, result = std::move(result)] {
            guard->m_executingTool = false;
            done(result);
        });
    });
}

void AgentPanel::finishPendingTool(const Ai::ToolCall &call, const QString &resultText, bool ok)
{
    m_awaitingApproval = false;
    Ai::Message result{QStringLiteral("tool"), resultText, {}, call.id, call.name, {}};
    result.toolOk = ok;
    m_history.append(result);
    processNextPendingTool();
}

void AgentPanel::finalizeInterruptedReply(bool aborted)
{
    if (m_streamingBody && !m_revealPlain.isEmpty()) {
        m_history.append(Ai::Message{QStringLiteral("assistant"), m_revealPlain, {}, {}, {}, {}});
        return;
    }
    if (!aborted && !m_history.isEmpty() && m_history.last().role == QLatin1String("user"))
        m_history.removeLast();
}

void AgentPanel::clearConversation()
{
    m_client->abort();
    m_animTimer->stop();
    m_followActive = false;
    m_followVelocity = 0;
    m_followTargetLast = 0;
    m_followTargetVel = 0;
    m_stickToBottom = true;
    m_revealPending.clear();
    m_revealBody = nullptr;
    m_revealLabel = nullptr;
    m_revealPlain.clear();
    m_solidLen = 0;
    m_fadingChars.clear();
    m_pendingTools.clear();
    m_awaitingApproval = false;
    m_history.clear();
    m_streamingBody = nullptr;
    m_stepCount = 0;
    setBusy(false);

    // 删除除欢迎卡和末尾 stretch 外的所有消息卡片
    while (m_chatLayout->count() > 2) {
        QLayoutItem *item = m_chatLayout->takeAt(1);
        if (QWidget *w = item->widget())
            w->deleteLater();
        delete item;
    }
    updateWelcomeGreeting();
    m_welcome->show();
}

void AgentPanel::setBusy(bool busy)
{
    m_sendButton->setText(busy ? QStringLiteral("■") : QStringLiteral("↑"));
    m_sendButton->setAccessibleName(busy ? tr("停止生成") : tr("发送"));
    m_sendButton->setProperty("busy", busy);
    m_sendButton->style()->unpolish(m_sendButton);
    m_sendButton->style()->polish(m_sendButton);
    m_sendButton->update();
    // 等待确认时不能发新消息：先在确认卡片上选择「执行」或「拒绝」
    m_sendButton->setEnabled(busy || !m_awaitingApproval);
    m_sendButton->setToolTip(busy ? tr("停止生成")
                                  : (m_awaitingApproval ? tr("请先处理上方的确认卡片") : tr("发送 (Enter)")));
    m_input->setReadOnly(busy || m_awaitingApproval);
}

void AgentPanel::scrollToBottom(bool force)
{
    if (force)
        m_stickToBottom = true;
    else if (!m_stickToBottom)
        return;  // 用户往上翻着看：不打扰
    QTimer::singleShot(0, this, [this] {  // 等新卡片排好版、滚动范围更新后再滑
        if (m_stickToBottom)
            smoothScrollToBottom();
    });
}

void AgentPanel::smoothScrollToBottom()
{
    QScrollBar *bar = m_scroll->verticalScrollBar();
    if (bar->value() == bar->maximum() && !m_followActive)
        return;
    if (!m_followActive) {
        m_followPos = bar->value();
        m_followVelocity = 0;
        m_followTargetLast = bar->maximum();
        m_followTargetVel = 0;
        m_followClock.start();
        m_followActive = true;
    }
    ensureAnimRunning();
}

bool AgentPanel::followStep()
{
    if (!m_followActive)
        return false;
    QScrollBar *bar = m_scroll->verticalScrollBar();
    if (!m_stickToBottom) {
        stopFollowing();
        return false;
    }
    // 临界阻尼弹簧的闭式解析解 + 内容增长速度前馈：
    // 既有 250 ms 平滑阻尼手感，又在高速流式输出时保持紧贴底部不掉队
    const double rawDt = m_followClock.restart() / 1000.0;
    const double dt = qMin(0.05, qMax(0.001, rawDt));
    const double omega = 10.0 * 1000.0 / kScrollAnimMs;
    const double target = bar->maximum();
    const double dTarget = qMax(0.0, target - m_followTargetLast);
    m_followTargetLast = target;
    const double instVel = qMin(2000.0, dTarget / dt);
    const double velBlend = 1.0 - std::exp(-omega * 0.5 * dt);
    m_followTargetVel += (instVel - m_followTargetVel) * velBlend;

    const double effectiveTarget = target + 1.5 * m_followTargetVel / omega;
    const double x0 = m_followPos - effectiveTarget;
    const double v0 = m_followVelocity;
    const double decay = std::exp(-omega * dt);
    m_followPos = effectiveTarget + (x0 + (v0 + omega * x0) * dt) * decay;
    m_followVelocity = (v0 - omega * (v0 + omega * x0) * dt) * decay;
    if (m_followPos > target) {
        m_followPos = target;
        m_followVelocity = qMin(m_followVelocity, m_followTargetVel);
    }
    m_scrollingByAnimation = true;
    bar->setValue(qRound(m_followPos));
    m_scrollingByAnimation = false;
    if (qAbs(target - m_followPos) < 0.5 && m_followTargetVel < 5.0 && qAbs(m_followVelocity) < 5.0) {
        m_scrollingByAnimation = true;
        bar->setValue(bar->maximum());
        m_scrollingByAnimation = false;
        m_followActive = false;
        m_followVelocity = 0;
        m_followTargetVel = 0;
        return false;
    }
    return true;
}

void AgentPanel::stopFollowing()
{
    m_followActive = false;
    m_followVelocity = 0;
    m_followTargetVel = 0;
    m_stickToBottom = false;
    if (!m_revealBody || (m_revealPending.isEmpty() && m_fadingChars.isEmpty()))
        m_animTimer->stop();
}

QWidget *AgentPanel::appendReplyCard()
{
    auto *card = new QFrame(m_chatBody);
    card->setObjectName(QStringLiteral("aiReplyCard"));
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(3, 1, 3, 0);
    layout->setSpacing(5);
    auto *body = new QWidget(card);
    body->setObjectName(QStringLiteral("aiReplyBody"));
    auto *bodyLayout = new QVBoxLayout(body);
    bodyLayout->setContentsMargins(0, 0, 0, 0);
    bodyLayout->setSpacing(10);
    auto *copy = new QPushButton(card);
    copy->setAccessibleName(tr("复制这段回答"));
    copy->setObjectName(QStringLiteral("aiCopyButton"));
    copy->setProperty("role", "aiGhost");
    Theme::setButtonIcon(copy, "copy", "mutedText", 15, "text");
    copy->setToolTip(tr("复制这段回答"));
    connect(copy, &QPushButton::clicked, body, [body, copy] {
        QGuiApplication::clipboard()->setText(body->property("fullText").toString());
        copy->setText(tr("已复制"));
        QTimer::singleShot(1500, copy, [copy] { copy->setText(QString()); });
    });

    layout->addWidget(body);
    layout->addWidget(copy, 0, Qt::AlignLeft);
    m_chatLayout->insertWidget(m_chatLayout->count() - 1, card);
    scrollToBottom(false);
    return body;
}

void AgentPanel::appendUserMessage(const QString &text)
{
    auto *row = new QWidget(m_chatBody);
    auto *rowLayout = new QHBoxLayout(row);
    rowLayout->setContentsMargins(0, 0, 0, 0);
    rowLayout->setSpacing(0);
    auto *card = new QFrame(row);
    card->setObjectName(QStringLiteral("aiUserMessage"));
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(13, 9, 13, 9);
    layout->setSpacing(3);

    auto *body = new WrapLabel(text, card);
    body->setTextFormat(Qt::PlainText);
    body->setTextInteractionFlags(Qt::TextSelectableByMouse);
    body->ensurePolished();
    const int textWidth = body->fontMetrics().size(Qt::TextExpandTabs, text).width();
    card->setMaximumWidth(qMax(24, textWidth + 4) + layout->contentsMargins().left() + layout->contentsMargins().right()
                          + 2 * card->frameWidth());

    layout->addWidget(body);
    rowLayout->addStretch(1);
    rowLayout->addWidget(card, 4);
    m_chatLayout->insertWidget(m_chatLayout->count() - 1, row);
    fadeIn(card);
    scrollToBottom(true);
}

void AgentPanel::appendToolPill(const QString &title, bool ok, const QString &detail)
{
    auto *label = new WrapLabel(ok ? tr("✓ %1").arg(title) : tr("✕ %1").arg(title), m_chatBody);
    label->setObjectName(ok ? "aiToolDone" : "aiToolError");
    label->setTextFormat(Qt::PlainText);
    label->setToolTip(detail);
    label->setWordWrap(true);
    m_chatLayout->insertWidget(m_chatLayout->count() - 1, label);
    scrollToBottom(false);
}

void AgentPanel::appendApprovalCard(const Ai::ToolCall &call)
{
    auto *card = new QFrame(m_chatBody);
    card->setObjectName("aiApproval");
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(10, 8, 10, 8);
    layout->setSpacing(6);

    auto *title = new QLabel(tr("待确认操作：%1").arg(Ai::toolDisplayTitle(call.name)), card);
    title->setProperty("role", "sectionTitle");

    auto *preview = new WrapLabel(Ai::describeApproval(call, m_host), card);
    preview->setTextFormat(Qt::PlainText);
    preview->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    preview->setWordWrap(true);
    preview->setTextInteractionFlags(Qt::TextSelectableByMouse);
    preview->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    auto *status = new WrapLabel(card);
    status->setProperty("role", "commandContent");
    status->hide();

    auto *approveBtn = new QPushButton(tr("批准执行"), card);
    approveBtn->setObjectName(QStringLiteral("aiApproveButton"));
    approveBtn->setProperty("role", "primary");
    approveBtn->setProperty("size", "small");
    auto *rejectBtn = new QPushButton(tr("拒绝"), card);
    rejectBtn->setObjectName(QStringLiteral("aiRejectButton"));
    rejectBtn->setProperty("size", "small");

    auto *btnRow = new QHBoxLayout;
    btnRow->addStretch();
    btnRow->addWidget(rejectBtn);
    btnRow->addWidget(approveBtn);

    layout->addWidget(title);
    layout->addWidget(preview);
    layout->addWidget(status);
    layout->addLayout(btnRow);

    connect(approveBtn, &QPushButton::clicked, this, [this, call, approveBtn, rejectBtn, status] {
        if (m_executingTool)
            return;
        approveBtn->setEnabled(false);
        rejectBtn->setEnabled(false);
        approveBtn->hide();
        rejectBtn->hide();
        status->setText(tr("正在执行…"));
        status->show();
        executePendingTool(call, [this, call, status = QPointer<QLabel>(status)](Ai::ToolResult res) {
            if (status)
                status->setText(res.ok ? tr("✓ 已执行：%1").arg(res.output) : tr("✕ 执行失败：%1").arg(res.output));
            finishPendingTool(call, res.output, res.ok);
        });
    });
    connect(rejectBtn, &QPushButton::clicked, this, [this, call, approveBtn, rejectBtn, status] {
        approveBtn->setEnabled(false);
        rejectBtn->setEnabled(false);
        approveBtn->hide();
        rejectBtn->hide();
        status->setText(tr("已拒绝执行"));
        status->show();
        finishPendingTool(call, QStringLiteral("User declined to execute this action."), false);
    });

    m_chatLayout->insertWidget(m_chatLayout->count() - 1, card);
    fadeIn(card);
    scrollToBottom(true);  // 要用户处理的确认卡片：滚到能看见
}

void AgentPanel::appendErrorCard(const QString &error)
{
    auto *label = new WrapLabel(error, m_chatBody);
    label->setProperty("role", "hint");
    label->setProperty("error", true);
    label->setWordWrap(true);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_chatLayout->insertWidget(m_chatLayout->count() - 1, label);
    scrollToBottom(false);
}

void AgentPanel::queueReveal(const QString &chunk)
{
    QString normalized = chunk;
    if (normalized.contains(QLatin1Char('\r')))
        normalized.remove(QLatin1Char('\r'));
    m_revealPending += normalized;
    if (m_revealBody)
        m_revealBody->setProperty("fullText", m_revealBody->property("fullText").toString() + normalized);
    if (!m_animTimer->isActive() || (m_revealPending.size() == normalized.size() && m_fadingChars.isEmpty())) {
        m_revealCarry = 0;
        m_revealClock.start();
    }
    ensureAnimRunning();
}

void AgentPanel::animTick()
{
    const bool revealMore = revealStep();
    const bool followMore = followStep();
    if (!revealMore && !followMore)
        m_animTimer->stop();
}

bool AgentPanel::revealStep()
{
    if (!m_revealBody || !m_revealLabel)
        return false;

    bool addedText = false;
    if (!m_revealPending.isEmpty()) {
        const double elapsedMs = double(m_revealClock.restart());
        const double perSecond = qMax(double(kRevealMinCharsPerSecond),
                                      m_revealPending.size() * 1000.0 / kRevealCatchUpMs);
        m_revealCarry += perSecond * elapsedMs / 1000.0;
        const int count = qMin(int(m_revealCarry), int(m_revealPending.size()));
        if (count > 0) {
            m_revealCarry -= count;
            const qint64 now = m_animClock.elapsed();
            int i = 0;
            while (i < count) {
                const QChar c = m_revealPending.at(i);
                const int width = (c.isHighSurrogate() && i + 1 < m_revealPending.size()) ? 2 : 1;
                const QString piece = m_revealPending.mid(i, width);
                m_fadingChars.append({piece, now});
                i += width;
            }
            m_revealPlain += m_revealPending.left(i);
            m_revealPending.remove(0, i);
            m_revealBody->setProperty("revealedText", m_revealPlain);
            addedText = true;
        }
    } else {
        m_revealClock.restart();
    }

    const bool heightChanged = renderReveal();
    if ((addedText || heightChanged) && m_stickToBottom) {
        if (m_revealBody->layout())
            m_revealBody->layout()->activate();
        if (m_chatBody->layout())
            m_chatBody->layout()->activate();
        smoothScrollToBottom();
    }

    if (m_revealPending.isEmpty() && m_fadingChars.isEmpty()) {
        if (!m_streamingBody)
            finishReveal();
        return false;
    }
    return true;
}

bool AgentPanel::renderReveal()
{
    if (!m_revealLabel)
        return false;
    const qint64 now = m_animClock.elapsed();
    const QColor base = m_revealLabel->palette().color(QPalette::WindowText);

    while (!m_fadingChars.isEmpty() && now - m_fadingChars.first().shownAt >= kCharFadeMs)
        m_solidLen += int(m_fadingChars.takeFirst().text.size());

    auto *fadeLabel = static_cast<FadeBlockLabel *>(m_revealLabel);
    if (m_fadingChars.isEmpty())
        return fadeLabel->setFadeState(m_revealPlain, {}, {}, 0);

    QList<QTextLayout::FormatRange> formats;
    QList<MosaicGlyph> mosaicGlyphs;
    mosaicGlyphs.reserve(m_fadingChars.size());

    int pos = m_solidLen;
    int lastAlpha = -1;
    int runStart = pos;
    int runLen = 0;
    auto flushRun = [&] {
        if (runLen <= 0)
            return;
        QTextLayout::FormatRange range;
        range.start = runStart;
        range.length = runLen;
        range.format.setForeground(QColor(base.red(), base.green(), base.blue(), lastAlpha));
        formats.append(range);
        runLen = 0;
    };

    for (const FadingChar &c : std::as_const(m_fadingChars)) {
        const double progress = qBound(0.0, double(now - c.shownAt) / kCharFadeMs, 1.0);
        int textAlpha = 255;
        if (progress < 0.30) {
            textAlpha = 0;
        } else if (progress < 0.78) {
            const double t = (progress - 0.30) / 0.48;
            const double eased = 1.0 - (1.0 - t) * (1.0 - t);
            textAlpha = (qRound(eased * 15.0) * 255) / 15;
        }

        const int len = int(c.text.size());
        if (textAlpha != lastAlpha) {
            flushRun();
            lastAlpha = textAlpha;
            runStart = pos;
        }
        runLen += len;

        if (!c.text.isEmpty() && !c.text.at(0).isSpace()) {
            const quint32 seed = mosaicHash((quint32(pos) * 2654435761u) ^ quint32(c.text.at(0).unicode()));
            mosaicGlyphs.append({pos, len, float(progress), seed});
        }
        pos += len;
    }
    flushRun();

    return fadeLabel->setFadeState(m_revealPlain, formats, mosaicGlyphs, now);
}

void AgentPanel::finishReveal()
{
    m_fadingChars.clear();
    m_solidLen = int(m_revealPlain.size());
    if (m_revealBody)
        m_revealBody->setProperty("revealedText", m_revealPlain);
    if (m_revealLabel) {
        showReply(m_revealBody, m_revealPlain, static_cast<FadeBlockLabel *>(m_revealLabel));
        m_revealLabel = nullptr;
        scrollToBottom(false);
    }
    if (!m_followActive)
        m_animTimer->stop();
}

void AgentPanel::flushReveal()
{
    if (m_revealBody && !m_revealPending.isEmpty())
        m_revealPlain += m_revealPending;
    m_revealPending.clear();
    finishReveal();
}

void AgentPanel::fadeIn(QWidget *widget)
{
    // 静态卡片 180 ms 淡入，结束后立即移除透明度效果
    auto *effect = new QGraphicsOpacityEffect(widget);
    effect->setOpacity(0.0);
    widget->setGraphicsEffect(effect);
    auto *animation = new QPropertyAnimation(effect, "opacity", widget);
    animation->setDuration(180);
    animation->setStartValue(0.0);
    animation->setEndValue(1.0);
    animation->setEasingCurve(QEasingCurve::OutCubic);
    connect(animation, &QPropertyAnimation::finished, widget, [widget] { widget->setGraphicsEffect(nullptr); });
    animation->start(QAbstractAnimation::DeleteWhenStopped);
}

// ---- 对话列表 ----

void AgentPanel::saveConversation()
{
    const bool hasUser = std::any_of(m_history.cbegin(), m_history.cend(),
                                     [](const Ai::Message &m) { return m.role == QLatin1String("user"); });
    if (!hasUser)
        return;  // 还没说话的空对话不存
    m_conversation.messages = m_history;
    if (m_conversation.title.isEmpty())
        m_conversation.title = Ai::ConversationStore::titleFor(m_history);
    if (m_store.save(m_conversation))
        QSettings().setValue(QStringLiteral("ai/currentConversation"), m_conversation.id);
    updateConversationTitle();
}

void AgentPanel::newConversation()
{
    if (m_executingTool)
        return;
    if (m_client->isBusy()) {
        m_client->abort();
        flushReveal();
        finalizeInterruptedReply(true);
    }
    saveConversation();
    clearConversation();
    m_conversation = {};
    QSettings().remove(QStringLiteral("ai/currentConversation"));
    updateConversationTitle();
    m_input->setFocus();
}

void AgentPanel::openConversation(const QString &id)
{
    if (m_executingTool || id == m_conversation.id)
        return;
    Ai::Conversation loaded;
    if (!m_store.load(id, &loaded)) {
        appendErrorCard(tr("无法读取该对话记录"));
        return;
    }
    if (m_client->isBusy()) {
        m_client->abort();
        flushReveal();
        finalizeInterruptedReply(true);
    }
    saveConversation();
    clearConversation();
    m_conversation = loaded;
    m_history = loaded.messages;
    Ai::repairToolResults(m_history);
    QSettings().setValue(QStringLiteral("ai/currentConversation"), id);
    renderHistory();
    updateConversationTitle();
}

void AgentPanel::renameConversation()
{
    if (m_conversation.id.isEmpty())
        return;
    bool ok = false;
    const QString title = QInputDialog::getText(this, tr("重命名对话"), tr("对话名称："), QLineEdit::Normal,
                                                m_conversation.title, &ok)
                              .trimmed();
    if (!ok || title.isEmpty())
        return;
    m_conversation.title = title;
    saveConversation();
}

void AgentPanel::deleteConversation()
{
    if (m_executingTool || m_conversation.id.isEmpty())
        return;
    const auto answer = QMessageBox::question(this, tr("删除对话"),
                                              tr("确定删除对话「%1」？删除后无法恢复。").arg(m_conversation.title),
                                              QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel);
    if (answer != QMessageBox::Yes || m_executingTool)
        return;
    if (m_client->isBusy())
        m_client->abort();
    m_store.remove(m_conversation.id);
    clearConversation();
    m_conversation = {};
    QSettings().remove(QStringLiteral("ai/currentConversation"));
    updateConversationTitle();
}

void AgentPanel::updateConversationTitle()
{
    if (!m_conversationButton)
        return;
    const QString title = m_conversation.id.isEmpty() ? tr("新对话") : m_conversation.title;
    const int width = qMax(60, m_conversationButton->width() - 30);
    m_conversationButton->setText(m_conversationButton->fontMetrics().elidedText(title, Qt::ElideRight, width)
                                  + QStringLiteral(" ▾"));
}

void AgentPanel::rebuildConversationMenu()
{
    m_conversationMenu->clear();
    const QList<Ai::ConversationInfo> all = m_store.list();
    constexpr int kMenuItems = 30;
    if (all.isEmpty()) {
        m_conversationMenu->addAction(tr("暂无对话记录"))->setEnabled(false);
    }
    const QFontMetrics fm(m_conversationMenu->font());
    for (int i = 0; i < all.size() && i < kMenuItems; ++i) {
        const Ai::ConversationInfo &info = all.at(i);
        const QString when = QLocale().toString(info.updated, QLocale::ShortFormat);
        QAction *action = m_conversationMenu->addAction(
            fm.elidedText(info.title, Qt::ElideRight, 220) + QStringLiteral("\t") + when);
        action->setCheckable(true);
        action->setChecked(info.id == m_conversation.id);
        const QString id = info.id;
        connect(action, &QAction::triggered, this, [this, id] { openConversation(id); });
    }
    m_conversationMenu->addSeparator();
    QAction *newAction = m_conversationMenu->addAction(tr("新建对话"));
    connect(newAction, &QAction::triggered, this, &AgentPanel::newConversation);
    QAction *renameAction = m_conversationMenu->addAction(tr("重命名对话…"));
    renameAction->setEnabled(!m_conversation.id.isEmpty());
    connect(renameAction, &QAction::triggered, this, &AgentPanel::renameConversation);
    QAction *deleteAction = m_conversationMenu->addAction(tr("删除对话"));
    deleteAction->setEnabled(!m_conversation.id.isEmpty());
    connect(deleteAction, &QAction::triggered, this, &AgentPanel::deleteConversation);
}

void AgentPanel::renderHistory()
{
    bool any = false;
    for (const Ai::Message &m : std::as_const(m_history)) {
        if (m.role == QLatin1String("user")) {
            QString text = m.content;
            const int cut = text.indexOf(QStringLiteral("\n\n[Recent terminal output]\n"));
            if (cut >= 0)
                text = text.left(cut);
            appendUserMessage(text);
            any = true;
        } else if (m.role == QLatin1String("assistant")) {
            if (m.content.trimmed().isEmpty())
                continue;
            QWidget *body = appendReplyCard();
            showReply(body, m.content);
            body->setProperty("fullText", m.content);
            body->setProperty("revealedText", m.content);
        } else if (m.role == QLatin1String("tool")) {
            appendToolPill(Ai::toolDisplayTitle(m.toolName), m.toolOk, m.content.left(240));
        }
    }
    if (!any)
        updateWelcomeGreeting();
    m_welcome->setVisible(!any);
    // 打开时停在最下面
    m_stickToBottom = true;
    QTimer::singleShot(0, this, [this] {
        m_scrollingByAnimation = true;
        m_scroll->verticalScrollBar()->setValue(m_scroll->verticalScrollBar()->maximum());
        m_scrollingByAnimation = false;
    });
}

bool AgentPanel::retryWithSmallerContext(const QString &error)
{
    // 各家接口的「上下文太长」报错说法不同，按常见关键词判断
    static const QRegularExpression kContextError(
        QStringLiteral("context.{0,20}(length|window|limit)|maximum context|too many tokens|prompt is too long|"
                       "input is too long|reduce the length|token limit|tokens? exceed"),
        QRegularExpression::CaseInsensitiveOption);
    if (m_contextRetried || !kContextError.match(error).hasMatch() || m_contextChars <= kMinContextChars)
        return false;
    m_contextChars = qMax(int(kMinContextChars), m_contextChars / 2);
    m_contextRetried = true;  // 这一步只缩小重试一次；本次运行期间之后都按缩小后的长度发
    m_streamingBody = nullptr;
    QTimer::singleShot(0, this, [this] {
        m_client->send(m_config, Ai::compactHistory(m_history, m_contextChars), Ai::defaultTools());
    });
    return true;
}
