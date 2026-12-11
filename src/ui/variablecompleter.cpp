#include "ui/variablecompleter.h"

#include <QAbstractItemView>
#include <QAbstractListModel>
#include <QCompleter>
#include <QCoreApplication>
#include <QFontMetrics>
#include <QHash>
#include <QLineEdit>
#include <QPainter>
#include <QScreen>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QVector>

#include "data/filestore.h"
#include "ui/theme.h"

namespace VariableCompleter {

namespace {

struct Candidate
{
    QString value;
    QString kind;    // "choice" | "tag" | "file"
    QString detail;  // 关联说明：标签对应哪些文件，或文件有哪些标签
};

QString kindLabel(const QString &kind)
{
    if (kind == QLatin1String("tag"))
        return QCoreApplication::translate("VariableCompleter", "标签");
    if (kind == QLatin1String("file"))
        return QCoreApplication::translate("VariableCompleter", "文件");
    return QCoreApplication::translate("VariableCompleter", "可选");
}

class CandidateModel : public QAbstractListModel
{
public:
    CandidateModel(QVector<Candidate> items, QObject *parent)
        : QAbstractListModel(parent), m_items(std::move(items))
    {}

    int rowCount(const QModelIndex &parent = QModelIndex()) const override
    {
        return parent.isValid() ? 0 : int(m_items.size());
    }

    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override
    {
        if (!index.isValid() || index.row() < 0 || index.row() >= m_items.size())
            return {};
        const Candidate &c = m_items.at(index.row());
        switch (role) {
        case Qt::DisplayRole:
        case Qt::EditRole:
            return c.value;
        case KindRole:
            return c.kind;
        case DetailRole:
            return c.detail;
        case Qt::ToolTipRole: {
            const QString tag = kindLabel(c.kind);
            if (c.detail.isEmpty())
                return QStringLiteral("[%1] %2").arg(tag, c.value);
            if (c.kind == QLatin1String("tag"))
                return QCoreApplication::translate("VariableCompleter", "标签：%1\n对应文件：%2").arg(c.value, c.detail);
            if (c.kind == QLatin1String("file"))
                return QCoreApplication::translate("VariableCompleter", "文件：%1\n标签：%2").arg(c.value, c.detail);
            return QStringLiteral("[%1] %2 · %3").arg(tag, c.value, c.detail);
        }
        default:
            return {};
        }
    }

private:
    QVector<Candidate> m_items;
};

class CandidateDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    static constexpr int kPadX = 8;
    static constexpr int kBadgeGap = 8;
    static constexpr int kBadgePadX = 6;
    static constexpr int kBadgeMinW = 34;

    static QFont smallBadgeFont(const QFont &baseFont)
    {
        QFont font = baseFont;
        font.setPointSizeF(qMax(8.0, baseFont.pointSizeF() - 1.5));
        return font;
    }

    static QString badgeText(const QString &kind, const QString &value)
    {
        return kind == QLatin1String("tag") ? value : kindLabel(kind);
    }

    static int badgeWidth(const QFont &baseFont, const QString &text)
    {
        const QFontMetrics bfm(smallBadgeFont(baseFont));
        return qMax(kBadgeMinW, bfm.horizontalAdvance(text) + kBadgePadX * 2);
    }

    static int rowWidth(const QFont &baseFont, const QString &value, const QString &detail,
                        const QString &kind)
    {
        const QFontMetrics fm(baseFont);
        const QString badge = badgeText(kind, value);
        int w = kPadX * 2 + badgeWidth(baseFont, badge) + kBadgeGap;
        if (kind != QLatin1String("tag"))
            w += fm.horizontalAdvance(value);
        if (!detail.isEmpty())
            w += fm.horizontalAdvance((kind == QLatin1String("tag") ? QString() : QStringLiteral("  ·  ")) + detail);
        return w;
    }

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        const QFontMetrics fm(option.font);
        const QString value = index.data(Qt::DisplayRole).toString();
        const QString detail = index.data(DetailRole).toString();
        const QString kind = index.data(KindRole).toString();
        return {rowWidth(option.font, value, detail, kind), qMax(26, fm.height() + 8)};
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);

        const QRect r = option.rect;
        const bool selected = option.state & QStyle::State_Selected;
        const bool hovered = option.state & QStyle::State_MouseOver;
        if (selected || hovered) {
            painter->setPen(Qt::NoPen);
            painter->setBrush(Theme::color(selected ? QStringLiteral("accentSoft") : QStringLiteral("rowHoverBg")));
            painter->drawRoundedRect(r.adjusted(2, 1, -2, -1), 4, 4);
        }

        const QString value = index.data(Qt::DisplayRole).toString();
        const QString kind = index.data(KindRole).toString();
        const QString detail = index.data(DetailRole).toString();

        // 左侧固定宽度角标：一眼区分「标签 / 文件 / 可选」
        const QFont pillFont = smallBadgeFont(option.font);
        const QString pillText = badgeText(kind, value);
        const int bw = badgeWidth(option.font, pillText);
        const int bh = qMin(r.height() - 6, QFontMetrics(pillFont).height() + 4);
        const QRect badgeRect(r.left() + kPadX, r.top() + (r.height() - bh) / 2, bw, bh);

        QColor badgeBg = Theme::color(QStringLiteral("buttonBg"));
        QColor badgeFg = Theme::color(QStringLiteral("mutedText"));
        if (kind == QLatin1String("tag")) {
            badgeBg = Theme::color(QStringLiteral("accentSoft"));
            badgeFg = Theme::color(QStringLiteral("accent"));
        } else if (kind == QLatin1String("choice")) {
            badgeBg = Theme::color(QStringLiteral("successSoft"));
            badgeFg = Theme::color(QStringLiteral("success"));
        }
        painter->setPen(Qt::NoPen);
        painter->setBrush(badgeBg);
        painter->drawRoundedRect(badgeRect, 4, 4);
        painter->setFont(pillFont);
        painter->setPen(badgeFg);
        painter->drawText(badgeRect, Qt::AlignCenter, pillText);

        // 右侧主值 + 灰色关联说明
        const int textLeft = badgeRect.right() + 1 + kBadgeGap;
        const int textRight = r.right() - kPadX;
        const int availW = qMax(0, textRight - textLeft);
        painter->setFont(option.font);
        const QFontMetrics fm(option.font);
        if (kind == QLatin1String("tag")) {
            // 标签值已经在左侧蓝色胶囊里，右边只显示关联文件
            if (!detail.isEmpty()) {
                painter->setPen(Theme::color(QStringLiteral("mutedText")));
                painter->drawText(QRect(textLeft, r.top(), availW, r.height()),
                                  Qt::AlignVCenter | Qt::AlignLeft,
                                  fm.elidedText(detail, Qt::ElideMiddle, availW));
            }
        } else {
            const int valueFullW = fm.horizontalAdvance(value);
            if (detail.isEmpty() || valueFullW >= availW - 24) {
                const QString elided = fm.elidedText(value, Qt::ElideMiddle, availW);
                painter->setPen(Theme::color(QStringLiteral("text")));
                painter->drawText(QRect(textLeft, r.top(), availW, r.height()),
                                  Qt::AlignVCenter | Qt::AlignLeft, elided);
            } else {
                painter->setPen(Theme::color(QStringLiteral("text")));
                painter->drawText(QRect(textLeft, r.top(), valueFullW, r.height()),
                                  Qt::AlignVCenter | Qt::AlignLeft, value);
                const QString sep = QStringLiteral("  ·  ");
                const int detailLeft = textLeft + valueFullW;
                const int detailAvail = qMax(0, textRight - detailLeft);
                const QString elidedDetail = fm.elidedText(sep + detail, Qt::ElideMiddle, detailAvail);
                painter->setPen(Theme::color(QStringLiteral("mutedText")));
                painter->drawText(QRect(detailLeft, r.top(), detailAvail, r.height()),
                                  Qt::AlignVCenter | Qt::AlignLeft, elidedDetail);
            }
        }

        painter->restore();
    }
};

}  // namespace

void attach(QLineEdit *edit,
            const QStringList &choices,
            const FileStore *files,
            std::function<void(const QString &)> onActivated)
{
    if (!edit)
        return;

    QVector<Candidate> items;
    QSet<QString> seenChoices;
    for (const QString &choice : choices) {
        if (!choice.isEmpty() && !seenChoices.contains(choice)) {
            seenChoices.insert(choice);
            items.append({choice, QStringLiteral("choice"), QString()});
        }
    }

    if (files && files->count() > 0) {
        // 先收集每个标签对应的文件名列表，联想标签时一并提示关联文件
        QHash<QString, QStringList> tagFiles;
        for (int i = 0; i < files->count(); ++i) {
            const FileEntry &entry = files->at(i);
            for (const QString &tag : entry.tags) {
                if (!tag.isEmpty() && !tagFiles[tag].contains(entry.name))
                    tagFiles[tag].append(entry.name);
            }
        }
        QSet<QString> seenTags;
        for (const QString &tag : files->allTags()) {
            if (!tag.isEmpty() && !seenTags.contains(tag)) {
                seenTags.insert(tag);
                items.append({tag, QStringLiteral("tag"),
                              tagFiles.value(tag).join(QStringLiteral("、"))});
            }
        }
        QSet<QString> seenFiles;
        for (int i = 0; i < files->count(); ++i) {
            const FileEntry &entry = files->at(i);
            if (!entry.name.isEmpty() && !seenFiles.contains(entry.name)) {
                seenFiles.insert(entry.name);
                items.append({entry.name, QStringLiteral("file"),
                              entry.tags.join(QStringLiteral("、"))});
            }
        }
    }

    if (items.isEmpty()) {
        edit->setCompleter(nullptr);
        return;
    }

    auto *completer = new QCompleter(edit);
    completer->setModel(new CandidateModel(std::move(items), completer));
    completer->setCaseSensitivity(Qt::CaseInsensitive);
    completer->setFilterMode(Qt::MatchContains);

    if (QAbstractItemView *popup = completer->popup()) {
        popup->setItemDelegate(new CandidateDelegate(popup));
        popup->setMouseTracking(true);
        popup->setTextElideMode(Qt::ElideMiddle);
    }

    auto updatePopupWidth = [edit, completer] {
        QAbstractItemView *popup = completer->popup();
        QAbstractItemModel *model = completer->completionModel();
        if (!popup || !model)
            return;
        int maxW = 0;
        const int rows = qMin(model->rowCount(), 50);
        for (int r = 0; r < rows; ++r) {
            const QModelIndex idx = model->index(r, 0);
            maxW = qMax(maxW, CandidateDelegate::rowWidth(popup->font(),
                                                          idx.data(Qt::DisplayRole).toString(),
                                                          idx.data(DetailRole).toString(),
                                                          idx.data(KindRole).toString()));
        }
        const int scrollW = popup->style()->pixelMetric(QStyle::PM_ScrollBarExtent, nullptr, popup);
        // 不再固定 520px：长标签 / 文件名按屏幕可用宽度展开，超出屏幕才截断
        const QScreen *screen = popup->screen() ? popup->screen() : edit->screen();
        const int screenCap = screen ? qMax(520, screen->availableGeometry().width() - 48) : 1200;
        const int width = qMax(edit->width(), qMin(maxW + scrollW + 16, screenCap));
        popup->setMinimumWidth(width);
        if (popup->isVisible() && popup->width() != width) {
            popup->resize(width, popup->height());
            if (QScreen *screen = popup->screen()) {
                const QRect avail = screen->availableGeometry();
                if (popup->geometry().right() > avail.right())
                    popup->move(qMax(avail.left(), avail.right() - width + 1), popup->y());
            }
        }
    };
    if (QAbstractItemModel *cm = completer->completionModel()) {
        QObject::connect(cm, &QAbstractItemModel::modelReset, completer, updatePopupWidth);
        QObject::connect(cm, &QAbstractItemModel::rowsInserted, completer, updatePopupWidth);
        QObject::connect(cm, &QAbstractItemModel::rowsRemoved, completer, updatePopupWidth);
        QObject::connect(cm, &QAbstractItemModel::layoutChanged, completer, updatePopupWidth);
    }
    updatePopupWidth();

    if (onActivated) {
        QObject::connect(completer, qOverload<const QString &>(&QCompleter::activated), edit,
                         [cb = std::move(onActivated)](const QString &text) { cb(text.trimmed()); });
    }
    edit->setCompleter(completer);
}

}  // namespace VariableCompleter
