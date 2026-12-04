#include "ui/settingsformdialog.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QSpinBox>

#include <limits>

namespace {

// 选项可以写成 {"value", "label"}，也可以直接写文字(值就是文字)
QList<QPair<QString, QString>> optionsOf(const QJsonObject &field)
{
    QList<QPair<QString, QString>> options;
    for (const QJsonValue &option : field.value(QStringLiteral("options")).toArray()) {
        if (option.isObject()) {
            const QJsonObject o = option.toObject();
            const QString value = o.value(QStringLiteral("value")).toVariant().toString();
            const QString label = o.value(QStringLiteral("label")).toString(value);
            options.append({value, label});
        } else {
            const QString value = option.toVariant().toString();
            options.append({value, value});
        }
    }
    return options;
}

// 颜色按钮：按钮上画一块颜色，点了弹调色板。颜色记在 "color" 属性里
void showColor(QPushButton *button, const QColor &color)
{
    QPixmap swatch(28, 14);
    swatch.fill(Qt::transparent);
    QPainter painter(&swatch);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    painter.drawRoundedRect(QRectF(0, 0, 28, 14), 3, 3);
    painter.end();
    button->setIcon(swatch);
    button->setIconSize(swatch.size());
    button->setText(color.name());
    button->setProperty("color", color.name());
}

} // namespace

SettingsFormDialog::SettingsFormDialog(const QString &title, const QJsonArray &form, const QJsonObject &values,
                                       const QStringList &channels, QWidget *parent)
    : QDialog(parent), m_base(values), m_form(form), m_error(new QLabel(this))
{
    setWindowTitle(title);
    auto *layout = new QFormLayout(this);

    for (const QJsonValue &item : form) {
        const QJsonObject field = item.toObject();
        const QString type = field.value(QStringLiteral("type")).toString();
        const QString key = field.value(QStringLiteral("key")).toString();
        const QString label = field.value(QStringLiteral("label")).toString();
        if (type == QLatin1String("section")) {
            auto *title = new QLabel(label, this);
            title->setProperty("role", "sectionTitle");
            layout->addRow(title);
            continue;
        }
        if (key.isEmpty())
            continue;  // 没有键存不下来，不显示
        const QJsonValue value = values.contains(key) ? values.value(key) : field.value(QStringLiteral("default"));
        QWidget *editor = nullptr;
        QString rowLabel = label;

        if (type == QLatin1String("channel")) {
            // 可以选现有的通道，也可以直接写名字(通道还没出来时先填上)
            auto *box = new QComboBox(this);
            box->setEditable(true);
            box->addItems(channels);
            box->setCurrentText(value.toString());
            editor = box;
        } else if (type == QLatin1String("number")) {
            auto *box = new QDoubleSpinBox(this);
            box->setDecimals(field.value(QStringLiteral("decimals")).toInt(2));
            box->setRange(field.value(QStringLiteral("min")).toDouble(-1e9), field.value(QStringLiteral("max")).toDouble(1e9));
            const QString unit = field.value(QStringLiteral("unit")).toString();
            if (!unit.isEmpty())
                box->setSuffix(QLatin1Char(' ') + unit);
            box->setValue(value.toDouble());
            editor = box;
        } else if (type == QLatin1String("integer")) {
            auto *box = new QSpinBox(this);
            box->setRange(field.value(QStringLiteral("min")).toInt(std::numeric_limits<int>::min()),
                          field.value(QStringLiteral("max")).toInt(std::numeric_limits<int>::max()));
            const QString unit = field.value(QStringLiteral("unit")).toString();
            if (!unit.isEmpty())
                box->setSuffix(QLatin1Char(' ') + unit);
            box->setValue(value.toInt());
            editor = box;
        } else if (type == QLatin1String("text")) {
            auto *edit = new QLineEdit(value.toString(), this);
            edit->setPlaceholderText(field.value(QStringLiteral("placeholder")).toString());
            editor = edit;
        } else if (type == QLatin1String("toggle")) {
            auto *check = new QCheckBox(label, this);
            check->setChecked(value.toBool());
            editor = check;
            rowLabel.clear();  // 名字写在勾选框旁边
        } else if (type == QLatin1String("choice")) {
            auto *box = new QComboBox(this);
            const QString current = value.toVariant().toString();
            for (const auto &option : optionsOf(field))
                box->addItem(option.second, option.first);
            const int index = box->findData(current);
            box->setCurrentIndex(index >= 0 ? index : 0);
            editor = box;
        } else if (type == QLatin1String("color")) {
            auto *button = new QPushButton(this);
            const QColor color(value.toString());
            showColor(button, color.isValid() ? color : QColor(Qt::white));
            connect(button, &QPushButton::clicked, this, [this, button, label] {
                const QColor picked = QColorDialog::getColor(QColor(button->property("color").toString()), this, label);
                if (picked.isValid())
                    showColor(button, picked);
            });
            editor = button;
        } else {
            continue;  // 不认识的类型(更新版本的 SDK 加的)：跳过，不影响别的项
        }
        editor->setObjectName(key);
        m_editors.insert(key, editor);
        if (rowLabel.isEmpty())
            layout->addRow(editor);
        else
            layout->addRow(rowLabel, editor);
        const QString hint = field.value(QStringLiteral("hint")).toString();
        if (!hint.isEmpty()) {
            auto *note = new QLabel(hint, this);
            note->setProperty("role", "note");
            note->setWordWrap(true);
            layout->addRow(QString(), note);
        }
    }

    m_error->setProperty("role", "hintError");
    m_error->setWordWrap(true);
    m_error->hide();
    layout->addRow(m_error);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Save)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, this, &SettingsFormDialog::trySave);
    layout->addRow(buttons);
}

QJsonObject SettingsFormDialog::values() const
{
    QJsonObject result = m_base;
    for (const QJsonValue &item : m_form) {
        const QJsonObject field = item.toObject();
        const QString key = field.value(QStringLiteral("key")).toString();
        QWidget *editor = m_editors.value(key);
        if (!editor)
            continue;
        const QString type = field.value(QStringLiteral("type")).toString();
        if (type == QLatin1String("channel"))
            result.insert(key, static_cast<QComboBox *>(editor)->currentText().trimmed());
        else if (type == QLatin1String("number"))
            result.insert(key, static_cast<QDoubleSpinBox *>(editor)->value());
        else if (type == QLatin1String("integer"))
            result.insert(key, static_cast<QSpinBox *>(editor)->value());
        else if (type == QLatin1String("text"))
            result.insert(key, static_cast<QLineEdit *>(editor)->text());
        else if (type == QLatin1String("toggle"))
            result.insert(key, static_cast<QCheckBox *>(editor)->isChecked());
        else if (type == QLatin1String("choice"))
            result.insert(key, static_cast<QComboBox *>(editor)->currentData().toString());
        else if (type == QLatin1String("color"))
            result.insert(key, editor->property("color").toString());
    }
    return result;
}

void SettingsFormDialog::trySave()
{
    const QString problem = m_checker ? m_checker(values()) : QString();
    if (!problem.isEmpty()) {
        m_error->setText(problem);
        m_error->show();
        return;
    }
    accept();
}
