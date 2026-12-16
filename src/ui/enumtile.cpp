#include "ui/enumtile.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>
#include <QSpinBox>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <cmath>

#include "data/channelstore.h"
#include "ui/theme.h"
#include "ui/helptext.h"

namespace {

// 能选的颜色：样式表里 QLabel[role="enumText"][state="..."] 对应的那几种(颜色本身写在 theme.qss，跟着主题变)
struct ColorChoice
{
    const char *key;
    const char *label;
};
const ColorChoice kColors[] = {
    {"", QT_TRANSLATE_NOOP("EnumTile", "普通")},
    {"accent", QT_TRANSLATE_NOOP("EnumTile", "蓝(强调)")},
    {"success", QT_TRANSLATE_NOOP("EnumTile", "绿(正常)")},
    {"warning", QT_TRANSLATE_NOOP("EnumTile", "橙(警告)")},
    {"danger", QT_TRANSLATE_NOOP("EnumTile", "红(故障)")},
};

bool isKnownColor(const QString &key)
{
    for (const ColorChoice &choice : kColors) {
        if (key == QLatin1String(choice.key))
            return true;
    }
    return false;
}

} // namespace

EnumTile::EnumTile(const QString &title, ChannelStore *store, QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    // 新放的控件先带一个常见的例子，用户照着改比对着空表猜要填什么容易
    , m_items({{0, tr("停机"), QString()}, {1, tr("运行"), QStringLiteral("success")}, {2, tr("故障"), QStringLiteral("danger")}})
    , m_text(new QLabel(this))
    , m_raw(new QLabel(this))
{
    m_text->setProperty("role", "enumText");
    m_text->setAlignment(Qt::AlignCenter);
    m_raw->setProperty("role", "unit");
    m_raw->setAlignment(Qt::AlignCenter);

    // 文字和原始数值上下排，在名字下面剩下的地方居中(上边留出名字的高度，不然大字会压在名字上)
    auto *content = new QWidget(this);
    auto *layout = new QVBoxLayout(content);
    layout->setContentsMargins(8, 24, 8, 4);
    layout->setSpacing(0);
    layout->addStretch();
    layout->addWidget(m_text);
    layout->addWidget(m_raw);
    layout->addStretch();

    enableSettings();
    setContent(content);

    m_timer = new QTimer(this);
    m_timer->setInterval(100);
    connect(m_timer, &QTimer::timeout, this, &EnumTile::refresh);
    refresh();
}

void EnumTile::showEvent(QShowEvent *event)
{
    Tile::showEvent(event);
    refresh();
    if (m_timer)
        m_timer->start();
}

void EnumTile::hideEvent(QHideEvent *event)
{
    if (m_timer)
        m_timer->stop();
    Tile::hideEvent(event);
}

void EnumTile::refresh()
{
    QString text = QStringLiteral("—");
    QString raw;
    QString color;
    if (m_channel < m_store->count() && !m_store->channel(m_channel).samples.isEmpty()) {
        const float value = m_store->displayValue(m_channel, displayLag(), 1);
        if (std::isfinite(value)) {
            // 设备发的 2 传过来可能是 1.99999，先四舍五入再查表
            const qint64 key = std::llround(value);
            text = tr("未定义");
            for (const Item &item : m_items) {
                if (item.value == key) {
                    text = item.text;
                    color = item.color;
                    break;
                }
            }
            raw = tr("值 %1").arg(QString::number(value, 'g', 6));
        }
    }

    // 每秒 10 次：跟上次一样就不动，免得一直重新套样式
    if (m_text->text() != text)
        m_text->setText(text);
    m_raw->setText(raw);
    m_raw->setVisible(m_showRaw && !raw.isEmpty());
    if (m_text->property("state").toString() != color) {
        m_text->setProperty("state", color);
        Theme::repolish(m_text);  // 样式表按 state 属性选颜色，属性改了要让它重新套一遍
    }
}

void EnumTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("枚举显示设置"));

    // 列出现有通道；还没有数据时也能先按编号选好
    auto *channelBox = new QComboBox(&dialog);
    const int count = qMax(m_store->count(), m_channel + 1);
    for (int i = 0; i < count; ++i) {
        const QString name = i < m_store->count() ? m_store->channel(i).name : QStringLiteral("CH%1").arg(i);
        channelBox->addItem(QStringLiteral("%1  (CH%2)").arg(name).arg(i), i);
    }
    channelBox->setCurrentIndex(m_channel);

    auto *showRaw = new QCheckBox(tr("文字下面显示原始数值"), &dialog);
    showRaw->setChecked(m_showRaw);

    // 对照表：每行一个 数值 → 文字 → 颜色，右边 ✕ 删掉这一行。行多了可以滚动
    struct Row
    {
        QWidget *widget;
        QSpinBox *value;
        QLineEdit *text;
        QComboBox *color;
    };
    QList<Row> rows;
    auto *rowsWidget = new QWidget;
    auto *rowsLayout = new QVBoxLayout(rowsWidget);
    rowsLayout->setContentsMargins(0, 0, 0, 0);
    rowsLayout->setSpacing(6);
    rowsLayout->addStretch();  // 行都加在这个弹簧上面，行少的时候往上靠

    auto *scroll = new QScrollArea(&dialog);
    scroll->setWidget(rowsWidget);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setMinimumHeight(160);

    auto *error = new QLabel(&dialog);
    error->setProperty("role", "hintError");
    error->hide();

    auto addRow = [&](const Item &item) {
        auto *widget = new QWidget(rowsWidget);
        auto *value = new QSpinBox(widget);
        value->setRange(-1000000000, 1000000000);
        value->setValue(int(qBound(qint64(-1000000000), item.value, qint64(1000000000))));
        value->setMinimumWidth(90);
        auto *text = new QLineEdit(item.text, widget);
        text->setPlaceholderText(tr("显示的文字"));
        auto *color = new QComboBox(widget);
        for (const ColorChoice &choice : kColors)
            color->addItem(tr(choice.label), QString::fromLatin1(choice.key));
        color->setCurrentIndex(qMax(0, color->findData(item.color)));
        auto *remove = new QToolButton(widget);
        remove->setObjectName(QStringLiteral("closeButton"));
        Theme::setButtonIcon(remove, QStringLiteral("close"), QStringLiteral("iconText"), 11);
        remove->setToolTip(tr("删掉这一行"));

        auto *layout = new QHBoxLayout(widget);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(value);
        layout->addWidget(text, 1);
        layout->addWidget(color);
        layout->addWidget(remove);
        rowsLayout->insertWidget(rowsLayout->count() - 1, widget);  // 插在弹簧前面
        rows.append({widget, value, text, color});

        connect(remove, &QToolButton::clicked, &dialog, [&rows, widget] {
            for (int i = 0; i < rows.size(); ++i) {
                if (rows[i].widget == widget) {
                    rows.removeAt(i);
                    break;
                }
            }
            widget->deleteLater();  // deleteLater：等这次点击处理完再删，不能在按钮自己的信号里马上删掉它
        });
    };
    for (const Item &item : m_items)
        addRow(item);

    auto *add = new QPushButton(tr("＋ 添加行"), &dialog);
    add->setProperty("size", "small");
    connect(add, &QPushButton::clicked, &dialog, [&] {
        // 新的一行数值接着最大的往下排，省得每次手改
        qint64 next = 0;
        for (const Row &row : rows)
            next = qMax<qint64>(next, row.value->value() + 1);
        addRow({next, QString(), QString()});
        rows.last().text->setFocus();
    });

    auto *header = new QLabel(tr("数值 → 显示的文字和颜色(通道的值四舍五入成整数再查表，表里没有的显示「未定义」)"), &dialog);
    header->setProperty("role", "note");
    header->setWordWrap(true);
    HelpText::attach(header);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Save)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        // 同一个数值写了两行：不知道该显示哪个，不关窗口，说清楚
        QSet<int> seen;
        for (const Row &row : rows) {
            if (seen.contains(row.value->value())) {
                error->setText(tr("数值 %1 写了不止一行").arg(row.value->value()));
                error->show();
                return;
            }
            seen.insert(row.value->value());
        }
        dialog.accept();
    });

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("通道"), channelBox);
    form->addRow(QString(), showRaw);
    form->addRow(header);
    form->addRow(scroll);
    form->addRow(add);
    form->addRow(error);
    form->addRow(buttons);
    dialog.resize(480, dialog.sizeHint().height());

    if (dialog.exec() != QDialog::Accepted)
        return;

    const int channel = channelBox->currentData().toInt();
    if (channel != m_channel && channel < m_store->count())
        setTitle(m_store->channel(channel).name);  // 换了通道，标题跟着换成通道名(之后还可以双击改)
    m_channel = channel;
    m_showRaw = showRaw->isChecked();
    m_items.clear();
    for (const Row &row : rows)
        m_items.append({row.value->value(), row.text->text().trimmed(), row.color->currentData().toString()});
    refresh();
}

// 保存：{"channel": 0, "showRaw": true,
//        "items": [{"value": 0, "text": "停机"}, {"value": 1, "text": "运行", "color": "success"}]}
QJsonObject EnumTile::saveSettings() const
{
    QJsonArray items;
    for (const Item &item : m_items) {
        QJsonObject json{{"value", item.value}, {"text", item.text}};
        if (!item.color.isEmpty())
            json.insert("color", item.color);
        items.append(json);
    }
    return {{"channel", m_channel}, {"showRaw", m_showRaw}, {"items", items}};
}

void EnumTile::loadSettings(const QJsonObject &settings)
{
    m_channel = qMax(0, settings.value("channel").toInt());
    m_showRaw = settings.value("showRaw").toBool(true);
    if (settings.contains("items")) {  // 没有这一项(手写的布局)就留着默认的例子
        m_items.clear();
        for (const QJsonValue &value : settings.value("items").toArray()) {
            const QJsonObject json = value.toObject();
            const QString color = json.value("color").toString();
            m_items.append({json.value("value").toInteger(), json.value("text").toString(),
                            isKnownColor(color) ? color : QString()});  // 不认识的颜色(手改错了)用普通颜色
        }
    }
    refresh();
}

// 删了 / 插了一个 function 通道：记着的编号跟着挪。正好删的是自己的通道时编号不动(这类控件总得指着一个通道)
void EnumTile::channelRemoved(int index)
{
    m_channel = afterRemoval(m_channel, index, m_channel);
    update();
}

void EnumTile::channelInserted(int index)
{
    m_channel = afterInsertion(m_channel, index);
    update();
}
