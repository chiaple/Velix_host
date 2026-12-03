#include "ui/tilecatalogdialog.h"
#include "ui/theme.h"
#include <QApplication>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QVBoxLayout>
#include <cmath>

namespace {
QPixmap preview(const QString &type, qreal ratio)
{
    QPixmap image(QSize(240, 132) * ratio);
    image.setDevicePixelRatio(ratio);
    image.fill(Qt::transparent);
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);
    auto solid = [](const char *key) {
        auto c = Theme::color(QString::fromLatin1(key));
        c.setAlpha(255);
        return c;
    };
    const QColor bg = solid("plotBg"), grid = solid("plotGrid"), accent = solid("accent"), text = solid("text");
    const QColor secondary = solid("success"), muted = solid("mutedText"), warm = solid("warning");
    p.setPen(QPen(solid("cardBorder"), 1));
    p.setBrush(bg);
    p.drawRoundedRect(QRectF(1, 1, 238, 130), 8, 8);
    p.setClipRect(QRectF(8, 8, 224, 116));
    auto line = [&](QPointF a, QPointF b, QColor color = QColor()) {
        p.setPen(QPen(color.isValid() ? color : grid, 1));
        p.drawLine(a, b);
    };
    auto label = [&](const QRectF &r, const QString &value, int points = 13) {
        auto font = QApplication::font();
        font.setPointSize(points);
        p.setFont(font);
        p.setPen(text);
        p.drawText(r, Qt::AlignCenter, value);
    };
    auto plotGrid = [&] {
        for (int x = 20; x <= 220; x += 40)
            line({qreal(x), 16}, {qreal(x), 116});
        for (int y = 16; y <= 116; y += 25)
            line({20, qreal(y)}, {220, qreal(y)});
    };
    if (type == "button" || type == "select" || type == "switch") {
        p.setPen(QPen(accent, 1));
        p.setBrush(type == "switch" ? secondary : accent);
        p.drawRoundedRect(QRectF(35, 44, 170, 44), type == "switch" ? 22 : 7, type == "switch" ? 22 : 7);
        if (type == "switch") {
            p.setBrush(text);
            p.drawEllipse(QRectF(162, 49, 34, 34));
            label({42, 44, 110, 44}, QStringLiteral("ON"));
        } else if (type == "select") {
            line({91, 44}, {91, 88}, bg);
            line({148, 44}, {148, 88}, bg);
            label({35, 44, 170, 44}, QStringLiteral("idle   ready   run"), 11);
        } else
            label({35, 44, 170, 44}, QObject::tr("执行"));
    } else if (type == "slider" || type == "number") {
        if (type == "slider") {
            line({28, 66}, {210, 66}, muted);
            p.setPen(QPen(accent, 5));
            p.drawLine(QPointF(28, 66), QPointF(137, 66));
            p.setBrush(text);
            p.setPen(Qt::NoPen);
            p.drawEllipse(QPointF(137, 66), 7, 7);
            label({65, 80, 110, 28}, QStringLiteral("42.0"));
        } else {
            p.setPen(QPen(grid, 2));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(QRectF(42, 42, 156, 50), 6, 6);
            label({42, 42, 125, 50}, QStringLiteral("42.0"), 24);
            label({166, 43, 29, 46}, QStringLiteral("+\n−"));
        }
    } else if (type == "knob" || type == "gauge" || type == "joystick") {
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(grid, 9));
        p.drawArc(QRectF(72, 18, 96, 96), -45 * 16, 270 * 16);
        p.setPen(QPen(accent, 8));
        p.drawArc(QRectF(72, 18, 96, 96), 30 * 16, 190 * 16);
        if (type == "joystick") {
            line({72, 66}, {168, 66});
            line({120, 18}, {120, 114});
            p.setBrush(accent);
            p.drawEllipse(QPointF(139, 49), 13, 13);
        } else {
            line({120, 66}, {146, 39}, accent);
            label({75, 77, 90, 30}, type == "gauge" ? QStringLiteral("1500") : QStringLiteral("42"), 16);
        }
    } else if (type == "value" || type == "indicator" || type == "enum") {
        if (type == "value")
            label({15, 25, 210, 80}, QStringLiteral("24.8 °C"), 29);
        else if (type == "enum") {
            p.setBrush(secondary);
            p.setPen(Qt::NoPen);
            p.drawRoundedRect(QRectF(48, 44, 144, 44), 6, 6);
            label({48, 44, 144, 44}, QObject::tr("运行"), 20);
        } else {
            const QColor colors[] = {secondary, warm, muted};
            for (int i = 0; i < 3; ++i) {
                p.setPen(Qt::NoPen);
                p.setBrush(colors[i]);
                p.drawEllipse(QPointF(65 + 55 * i, 60), 16, 16);
            }
            label({20, 87, 200, 26}, QObject::tr("状态监控"), 11);
        }
    } else if (type == "heatmap" || type == "array" || type == "waterfall" || type == "bars") {
        p.setPen(Qt::NoPen);
        for (int x = 0; x < 20; ++x)
            for (int y = 0; y < 10; ++y) {
                const double v = (std::sin(x * .47 + y * .63) + 1) / 2;
                p.setBrush(type == "bars" ? (y >= 10 - int(2 + 7 * (std::sin(x * .7) + 1) / 2) ? accent : grid)
                                          : QColor::fromRgbF(bg.redF() * (1 - v) + accent.redF() * v,
                                                bg.greenF() * (1 - v) + secondary.greenF() * v,
                                                bg.blueF() * (1 - v) + accent.blueF() * v));
                p.drawRect(QRectF(20 + x * 10, 16 + y * 10, type == "bars" ? 7 : 9, type == "array" ? 8 : 9));
            }
    } else if (type == "console" || type == "feed" || type == "frames" || type == "params") {
        for (int i = 0; i < 5; ++i) {
            p.setPen(i == 3 ? warm : (type == "console" ? secondary : muted));
            p.drawText(QRectF(20, 15 + i * 20, 208, 20), Qt::AlignVCenter,
                type == "frames"       ? QStringLiteral("RX  AA 55 01 00  %1").arg(i, 2, 16, QLatin1Char('0'))
                    : type == "params" ? QStringLiteral("CH%1       %2    V").arg(i).arg(12.5 + i * .2, 0, 'f', 1)
                    : type == "feed"   ? QObject::tr("%1  设备运行正常").arg(i + 1)
                                       : QStringLiteral("> DATA %1  OK").arg(i));
        }
    } else if (type == "image" || type == "imagecontour" || type == "attitude") {
        if (type == "image") {
            p.setBrush(warm);
            p.setPen(Qt::NoPen);
            p.drawEllipse(QPointF(177, 38), 13, 13);
        }
        if (type == "attitude")
            plotGrid();
        QPolygonF shape = type == "attitude"
            ? QPolygonF{{32, 85}, {145, 32}, {126, 65}, {208, 92}, {120, 85}, {100, 113}, {95, 83}}
            : QPolygonF{{22, 108}, {77, 41}, {120, 83}, {158, 59}, {218, 108}};
        p.setPen(QPen(accent, 2));
        p.setBrush(type == "imagecontour" ? QBrush(Qt::NoBrush) : QBrush(accent));
        p.drawPolygon(shape);
    } else if (type.startsWith(QLatin1String("custom:"))) {
        p.setPen(QPen(accent, 1.8));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(QRectF(44, 24, 152, 84), 8, 8);
        line({44, 44}, {196, 44}, grid);
        p.setBrush(accent);
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPointF(56, 34), 3, 3);
        p.drawEllipse(QPointF(66, 34), 3, 3);
        p.drawEllipse(QPointF(76, 34), 3, 3);
        label({44, 48, 152, 56}, QStringLiteral("</>"), 24);
    } else if (type == "particles") {
        for (int i = 0; i < 48; ++i) {
            const double a = i * 6.283185307 / 48;
            const double r = 16 + (i % 7) * 5;
            p.setBrush(i % 3 == 0 ? accent : secondary);
            p.setPen(Qt::NoPen);
            p.drawEllipse(QPointF(120 + r * std::cos(a) * 1.6, 66 + r * std::sin(a)), 2.5, 2.5);
        }
    } else {
        plotGrid();
        for (int c = 0; c < 2; ++c) {
            QPainterPath path;
            for (int i = 0; i <= 200; ++i) {
                const double a = i / 200.0;
                QPointF point;
                if (type == "xy" || type == "trajectory")
                    point = {120 + 80 * std::cos(a * 6.283185307 + c * .5),
                        66 + 40 * std::sin(a * 6.283185307 * (type == "xy" ? 2 : 1))};
                else if (type == "bode")
                    point = {20 + i * 1.0, 22 + c * 51 + 33 * std::atan(a * 5) / 1.57};
                else
                    point = {20 + i * 1.0, 66 + 30 * std::sin(a * 13 + c * 1.4)};
                if (i == 0)
                    path.moveTo(point);
                else
                    path.lineTo(point);
            }
            p.setPen(QPen(c ? secondary : accent, 2));
            p.setBrush(Qt::NoBrush);
            p.drawPath(path);
        }
    }
    return image;
}
} // namespace

TileCatalogDialog::TileCatalogDialog(const QList<TileCatalogEntry> &entries, QWidget *parent)
    : QDialog(parent)
    , m_entries(entries)
    , m_search(new QLineEdit(this))
    , m_categories(new QListWidget(this))
    , m_tiles(new QListWidget(this))
    , m_description(new QLabel(this))
    , m_count(new QLabel(this))
    , m_add(new QPushButton(tr("添加到当前页"), this))
{
    setWindowTitle(tr("控件库"));
    resize(1000, 700);
    setMinimumSize(640, 400);
    m_search->setObjectName(QStringLiteral("catalogSearch"));
    m_search->setPlaceholderText(tr("搜索控件名称或用途…"));
    m_categories->setObjectName(QStringLiteral("catalogCategories"));
    m_categories->setFixedWidth(152);
    m_categories->addItem(tr("全部控件"));
    QStringList categories;
    for (const auto &entry : entries)
        if (!categories.contains(entry.category)) {
            categories.append(entry.category);
            m_categories->addItem(entry.category);
        }
    m_tiles->setObjectName(QStringLiteral("catalogTiles"));
    m_tiles->setViewMode(QListView::IconMode);
    m_tiles->setMovement(QListView::Static);
    m_tiles->setResizeMode(QListView::Adjust);
    m_tiles->setWrapping(true);
    m_tiles->setIconSize(QSize(240, 132));
    m_tiles->setGridSize(QSize(264, 178));
    m_tiles->setUniformItemSizes(true);
    m_tiles->setSelectionMode(QAbstractItemView::SingleSelection);
    for (const auto &entry : entries) {
        auto *item = new QListWidgetItem(entry.title, m_tiles);
        item->setData(Qt::UserRole, entry.type);
        item->setToolTip(entry.description);
        item->setSizeHint(QSize(260, 174));
        item->setTextAlignment(Qt::AlignHCenter);
    }
    refreshPreviews();
    m_description->setWordWrap(true);
    m_description->setMinimumHeight(38);
    m_description->setProperty("role", "note");
    m_count->setProperty("role", "note");
    m_add->setObjectName(QStringLiteral("catalogAdd"));
    m_add->setDefault(true);
    m_add->setProperty("role", "primary");
    m_studioBtn = new QPushButton(tr("自定义控件开发…"), this);
    m_studioBtn->hide();
    m_importBtn = new QPushButton(tr("导入控件…"), this);
    m_importBtn->hide();
    auto *cancel = new QPushButton(tr("取消"), this);
    auto *bottom = new QHBoxLayout;
    bottom->addWidget(m_count);
    bottom->addWidget(m_studioBtn);
    bottom->addWidget(m_importBtn);
    bottom->addStretch();
    bottom->addWidget(cancel);
    bottom->addWidget(m_add);
    auto *body = new QHBoxLayout;
    body->addWidget(m_categories);
    body->addWidget(m_tiles, 1);
    auto *layout = new QVBoxLayout(this);
    layout->addWidget(m_search);
    layout->addLayout(body, 1);
    layout->addWidget(m_description);
    layout->addLayout(bottom);
    connect(m_search, &QLineEdit::textChanged, this, &TileCatalogDialog::filter);
    connect(m_categories, &QListWidget::currentRowChanged, this, &TileCatalogDialog::filter);
    connect(m_tiles, &QListWidget::currentItemChanged, this, &TileCatalogDialog::updateSelection);
    connect(m_add, &QPushButton::clicked, this, [this] {
        if (!selectedType().isEmpty())
            accept();
    });
    connect(m_tiles, &QListWidget::itemDoubleClicked, this, [this] {
        if (!selectedType().isEmpty())
            accept();
    });
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(Theme::notifier(), &Theme::Notifier::changed, this, &TileCatalogDialog::refreshPreviews);
    m_categories->setCurrentRow(0);
}
QString TileCatalogDialog::selectedType() const
{
    const auto *item = m_tiles->currentItem();
    return item && !item->isHidden() ? item->data(Qt::UserRole).toString() : QString();
}

void TileCatalogDialog::setEntries(const QList<TileCatalogEntry> &entries)
{
    const QString prevCategory = m_categories->currentItem() ? m_categories->currentItem()->text() : QString();
    const QString prevType = selectedType();
    m_entries = entries;

    m_categories->blockSignals(true);
    m_categories->clear();
    m_categories->addItem(tr("全部控件"));
    QStringList categories;
    int restoreCatRow = 0;
    for (const auto &entry : m_entries) {
        if (!categories.contains(entry.category)) {
            categories.append(entry.category);
            m_categories->addItem(entry.category);
            if (entry.category == prevCategory)
                restoreCatRow = m_categories->count() - 1;
        }
    }
    m_categories->setCurrentRow(restoreCatRow);
    m_categories->blockSignals(false);

    m_tiles->clear();
    int restoreTileRow = -1;
    for (int i = 0; i < m_entries.size(); ++i) {
        const auto &entry = m_entries[i];
        auto *item = new QListWidgetItem(entry.title, m_tiles);
        item->setData(Qt::UserRole, entry.type);
        item->setToolTip(entry.description);
        item->setSizeHint(QSize(260, 174));
        item->setTextAlignment(Qt::AlignHCenter);
        if (entry.type == prevType)
            restoreTileRow = i;
    }
    refreshPreviews();
    if (restoreTileRow >= 0)
        m_tiles->setCurrentRow(restoreTileRow);
    filter();
}

void TileCatalogDialog::setCustomTileActions(std::function<void()> openStudio, std::function<void()> importTile)
{
    if (m_studioBtn) {
        disconnect(m_studioBtn, &QPushButton::clicked, nullptr, nullptr);
        if (openStudio) {
            connect(m_studioBtn, &QPushButton::clicked, this, [openStudio] { openStudio(); });
            m_studioBtn->show();
        } else {
            m_studioBtn->hide();
        }
    }
    if (m_importBtn) {
        disconnect(m_importBtn, &QPushButton::clicked, nullptr, nullptr);
        if (importTile) {
            connect(m_importBtn, &QPushButton::clicked, this, [importTile] { importTile(); });
            m_importBtn->show();
        } else {
            m_importBtn->hide();
        }
    }
}
void TileCatalogDialog::refreshPreviews()
{
    for (int i = 0; i < m_tiles->count(); ++i)
        m_tiles->item(i)->setIcon(QIcon(preview(m_entries[i].type, devicePixelRatioF())));
}
void TileCatalogDialog::filter()
{
    const QString query = m_search->text().trimmed();
    const QString category = m_categories->currentItem() ? m_categories->currentItem()->text() : QString();
    int first = -1, count = 0;
    for (int i = 0; i < m_entries.size(); ++i) {
        const auto &entry = m_entries[i];
        const bool show = (m_categories->currentRow() <= 0 || category == entry.category) &&
            (entry.title + QLatin1Char(' ') + entry.description + QLatin1Char(' ') + entry.type)
                .contains(query, Qt::CaseInsensitive);
        m_tiles->item(i)->setHidden(!show);
        if (show) {
            if (first < 0)
                first = i;
            ++count;
        }
    }
    if (selectedType().isEmpty())
        m_tiles->setCurrentRow(first);
    m_count->setText(tr("%1 个控件").arg(count));
    updateSelection();
}
void TileCatalogDialog::updateSelection()
{
    const QString type = selectedType();
    m_add->setEnabled(!type.isEmpty());
    const int row = m_tiles->currentRow();
    m_description->setText(type.isEmpty() ? tr("没有匹配的控件，请尝试其他关键词或分类。")
                                          : m_entries[row].description + tr(" · 双击预览可添加"));
}
