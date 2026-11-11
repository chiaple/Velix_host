#include "ui/feedtile.h"

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QJsonArray>
#include <QMenu>
#include <QPainter>
#include <QVBoxLayout>

#include <algorithm>
#include <deque>

#include "ui/consolepanel.h"
#include "ui/screenstyle.h"

namespace {

// 命令行记录的四类，marker 是 ConsolePanel::logLine 给的箭头
struct Kind
{
    const char *marker;
    const char *tag;     // 显示的小标签
    const char *label;   // 设置里的名字
    const char *color;   // 颜色名(colors.json)，跟命令行一样
};
const Kind kKinds[] = {
    {"←", "rx", QT_TRANSLATE_NOOP("FeedTile", "收到的(rx)"), "consoleReceived"},
    {"→", "tx", QT_TRANSLATE_NOOP("FeedTile", "发出的(tx)"), "consoleSent"},
    {"⚙", "auto", QT_TRANSLATE_NOOP("FeedTile", "自动化(auto)"), "automationLog"},
    {"•", "info", QT_TRANSLATE_NOOP("FeedTile", "上位机提示(info)"), "infoLog"},
};
constexpr int kKindCount = int(std::size(kKinds));
constexpr int kMaxLines = 300;

int kindOf(const QString &marker)
{
    for (int i = 0; i < kKindCount; ++i) {
        if (marker == QString::fromUtf8(kKinds[i].marker))
            return i;
    }
    return 3;  // 不认识的当提示
}

}  // namespace

class FeedView : public QWidget
{
public:
    explicit FeedView(QWidget *parent)
        : QWidget(parent)
    {
    }

    bool shown[kKindCount] = {true, true, true, true};

    void append(const QString &marker, const QString &text)
    {
        const int kind = kindOf(marker);
        ++m_sequence;  // 不显示的也编号：序号跳了说明中间有被藏起来的
        if (!shown[kind])
            return;
        // 一条里有换行(设备一次发了几行)：拆开，各占一行
        for (const QString &line : text.split(QLatin1Char('\n'))) {
            const QString trimmed = line.trimmed();
            if (trimmed.isEmpty())
                continue;
            m_lines.push_back({m_sequence, kind, trimmed});
        }
        while (int(m_lines.size()) > kMaxLines)
            m_lines.pop_front();
        update();
    }

    void clear()
    {
        m_lines.clear();
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override;

private:
    struct Line
    {
        quint64 sequence;
        int kind;
        QString text;
    };
    std::deque<Line> m_lines;
    quint64 m_sequence = 0;
};

void FeedView::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    const ScreenStyle::Palette pal = ScreenStyle::palette(this);
    painter.fillRect(rect(), pal.background);

    const int px = std::clamp(height() / 18, 10, 13);
    const QFont font = ScreenStyle::font(px);
    const QFont bold = ScreenStyle::font(px, true);
    const QFontMetricsF metrics(font);
    const double lineHeight = metrics.height() * 1.3;
    const double top = 26;  // 左上角是名字标签
    if (m_lines.empty()) {
        painter.setFont(font);
        painter.setPen(pal.dim);
        painter.drawText(rect(), Qt::AlignCenter, tr("等设备说话…\n收到的、发出的、自动化日志都会一行行出来"));
        return;
    }

    const double numberWidth = metrics.horizontalAdvance(QStringLiteral("0000")) + 8;
    const double tagWidth = QFontMetricsF(bold).horizontalAdvance(QStringLiteral("auto")) + 12;
    const double textLeft = 10 + numberWidth + tagWidth;
    const int visible = std::max(1, int((height() - top - 6) / lineHeight));
    const int count = std::min(visible, int(m_lines.size()));
    for (int i = 0; i < count; ++i) {
        const Line &line = m_lines[m_lines.size() - count + i];
        const double y = top + i * lineHeight;
        // 最新的最亮，往上越旧越淡
        const double fade = count > 1 ? 0.35 + 0.65 * double(i) / (count - 1) : 1.0;
        auto faded = [fade](QColor c) {
            c.setAlphaF(float(c.alphaF() * fade));
            return c;
        };
        const QRectF row(10, y, width() - 20, lineHeight);
        painter.setFont(font);
        painter.setPen(faded(pal.dim));
        painter.drawText(row, Qt::AlignLeft | Qt::AlignVCenter,
                         QStringLiteral("%1").arg(line.sequence % 10000, 4, 10, QLatin1Char('0')));
        painter.setFont(bold);
        painter.setPen(faded(Theme::color(QString::fromLatin1(kKinds[line.kind].color))));
        painter.drawText(row.adjusted(numberWidth, 0, 0, 0), Qt::AlignLeft | Qt::AlignVCenter,
                         QString::fromLatin1(kKinds[line.kind].tag));
        painter.setFont(font);
        painter.setPen(faded(pal.text));
        painter.drawText(QRectF(textLeft, y, width() - 10 - textLeft, lineHeight), Qt::AlignLeft | Qt::AlignVCenter,
                         metrics.elidedText(line.text, Qt::ElideRight, width() - 10 - textLeft));
    }
}

// ---------- 控件 ----------

FeedTile::FeedTile(const QString &title, ConsolePanel *console, QWidget *parent)
    : Tile(title, parent)
    , m_view(new FeedView(this))
{
    enableSettings();
    setContent(m_view);
    connect(console, &ConsolePanel::logLine, m_view, [this](const QString &marker, const QString &text) {
        m_view->append(marker, text);
    });
    connect(console, &ConsolePanel::logCleared, m_view, [this] { m_view->clear(); });
}

void FeedTile::fillContextMenu(QMenu *menu)
{
    menu->addAction(tr("清空"), m_view, [this] { m_view->clear(); });
}

void FeedTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("事件流设置"));
    auto *layout = new QVBoxLayout(&dialog);
    QCheckBox *boxes[kKindCount];
    for (int i = 0; i < kKindCount; ++i) {
        boxes[i] = new QCheckBox(tr(kKinds[i].label), &dialog);
        boxes[i]->setChecked(m_view->shown[i]);
        layout->addWidget(boxes[i]);
    }
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return;
    for (int i = 0; i < kKindCount; ++i)
        m_view->shown[i] = boxes[i]->isChecked();
}

// 保存显示哪几类：{"hide": ["tx"]}。记录本身不存
QJsonObject FeedTile::saveSettings() const
{
    QJsonArray hidden;
    for (int i = 0; i < kKindCount; ++i) {
        if (!m_view->shown[i])
            hidden.append(QString::fromLatin1(kKinds[i].tag));
    }
    return {{"hide", hidden}};
}

void FeedTile::loadSettings(const QJsonObject &settings)
{
    const QJsonArray hidden = settings.value("hide").toArray();
    for (int i = 0; i < kKindCount; ++i)
        m_view->shown[i] = !hidden.contains(QString::fromLatin1(kKinds[i].tag));
}
