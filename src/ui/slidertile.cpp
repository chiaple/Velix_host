#include "ui/slidertile.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QEvent>
#include <QFontDatabase>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QHBoxLayout>
#include <QTimer>
#include <QToolTip>

#include <cmath>

#include "ui/lineending.h"
#include "ui/theme.h"

namespace {

const QString kPlaceholder = QStringLiteral("${value}");  // 命令里写它的地方换成滑条的值
constexpr double kMaxPositions = 1000000;                 // 最多分多少档：再细的话拖一个像素就跳好几百档，没意义
constexpr int kSendIntervalMs = 100;

// 从最小值到最大值一共多少档(最后一档不够一个步长也算一档，停在最大值上)
int positionCount(double minimum, double maximum, double step)
{
    return int(std::ceil((maximum - minimum) / step - 1e-9));
}

// 设置里填的数合不合理，不合理返回原因(空 = 没问题)。保存设置和读布局文件都用它
QString checkRange(double minimum, double maximum, double step, int decimals)
{
    if (maximum <= minimum)
        return QObject::tr("最大值要比最小值大");
    if (step <= 0)
        return QObject::tr("步长要大于 0");
    if ((maximum - minimum) / step > kMaxPositions)
        return QObject::tr("步长太小：从最小值到最大值最多分一百万档");
    // 步长比小数位数能表示的还细(比如步长 0.25、小数 1 位)：数值框显示不出来，发出去的值也不对。
    // 从 0 位开始试，找到能把步长写准的最少位数
    auto exact = [step](int places) {
        const double scaled = step * std::pow(10.0, places);
        return std::abs(scaled - std::round(scaled)) < 1e-6 * qMax(1.0, scaled);
    };
    if (!exact(decimals)) {
        for (int places = decimals + 1; places <= 6; ++places) {
            if (exact(places))
                return QObject::tr("步长 %1 要至少 %2 位小数").arg(step).arg(places);
        }
        return QObject::tr("步长最多 6 位小数");
    }
    return {};
}

// 设置里填数的输入框：最多 6 位小数，但不补零(显示 10 而不是 10.000000)。
// 继承 QDoubleSpinBox，只重写"数值 → 显示的文字"这一个虚函数，别的(输入、上下箭头)照旧
class NumberBox : public QDoubleSpinBox
{
public:
    using QDoubleSpinBox::QDoubleSpinBox;  // 构造函数直接用父类的

protected:
    QString textFromValue(double value) const override
    {
        return QString::number(value, 'g', 12);  // 'g'：去掉末尾的 0，12 位有效数字
    }
};

} // namespace

SliderTile::SliderTile(const QString &title, QWidget *parent)
    : Tile(title, parent)
    , m_row(nullptr)
    , m_slider(new QSlider(Qt::Horizontal, this))
    , m_box(new QDoubleSpinBox(this))
    , m_sendTimer(new QTimer(this))
{
    // keyboardTracking 关掉：在框里打 "1500" 的过程中不会先后收到 1、15、150，回车或者离开输入框才算改完
    m_box->setKeyboardTracking(false);
    m_box->setMinimumWidth(72);
    m_box->setAlignment(Qt::AlignRight);

    m_sendTimer->setSingleShot(true);  // 只响一次，不是每 100 ms 一直响
    m_sendTimer->setInterval(kSendIntervalMs);
    connect(m_sendTimer, &QTimer::timeout, this, [this] { sendValue(); });

    connect(m_slider, &QSlider::valueChanged, this, &SliderTile::sliderMoved);
    // 松手：马上把最后的值发出去(攒着没发的那条不用再等了)
    connect(m_slider, &QSlider::sliderReleased, this, [this] {
        m_sendTimer->stop();
        sendValue();
    });
    connect(m_box, &QDoubleSpinBox::valueChanged, this, &SliderTile::valueEdited);

    // 滚轮：Qt 默认鼠标路过滑条、数值框时一滚就改值，在工作台上很容易误碰、把命令发给设备。
    // 改成先点一下(拿到焦点)才能用滚轮调。StrongFocus：点击和 Tab 键都能拿到焦点，滚轮不能
    for (QWidget *widget : {static_cast<QWidget *>(m_slider), static_cast<QWidget *>(m_box)}) {
        widget->setFocusPolicy(Qt::StrongFocus);
        widget->installEventFilter(this);
    }

    // 上面留出名字的位置(见 titleSizeChanged)，下面一行：滑条占满左边，数值框在右边
    auto *content = new QWidget(this);
    m_row = new QHBoxLayout(content);
    m_row->setSpacing(12);
    m_row->addWidget(m_slider, 1);
    m_row->addWidget(m_box);

    enableSettings();
    setContent(content);
    titleSizeChanged(titleSize());  // 基类构造时调不到这个子类版本，这里补一次
    refreshToolTip();
    applyRange();
}

int SliderTile::positionOf(double value) const
{
    const int last = positionCount(m_minimum, m_maximum, m_step);
    return qBound(0, int(std::lround((value - m_minimum) / m_step)), last);
}

double SliderTile::valueAt(int position) const
{
    return qMin(m_maximum, m_minimum + position * m_step);
}

QString SliderTile::noCommandHint()
{
    return tr("还没设置命令，拖滑条不会发送。右键「设置…」填上命令");
}

void SliderTile::refreshToolTip()
{
    // 鼠标停在滑条、数值框上时显示：会发什么命令
    const QString tip = m_command.isEmpty() ? noCommandHint() : tr("发送：%1").arg(m_command);
    m_slider->setToolTip(tip);
    m_box->setToolTip(tip);
}

QString SliderTile::valueText() const
{
    return QString::number(m_value, 'f', m_decimals);
}

void SliderTile::applyRange()
{
    // QSignalBlocker：在它活着的这段代码里，这个控件不发信号。改范围时滑条会自己挪位置，不能当成用户拖了去发命令
    const QSignalBlocker blockSlider(m_slider);
    const QSignalBlocker blockBox(m_box);
    const int last = positionCount(m_minimum, m_maximum, m_step);
    m_slider->setRange(0, last);
    m_slider->setSingleStep(1);
    m_slider->setPageStep(qMax(1, last / 10));  // 点滑轨空白处一次跳十分之一
    m_box->setDecimals(m_decimals);
    m_box->setRange(m_minimum, m_maximum);
    m_box->setSingleStep(m_step);
    setValue(qBound(m_minimum, m_value, m_maximum));
}

void SliderTile::setValue(double value)
{
    m_value = value;
    const QSignalBlocker blockSlider(m_slider);
    const QSignalBlocker blockBox(m_box);
    m_slider->setValue(positionOf(value));
    m_box->setValue(value);
}

void SliderTile::sliderMoved(int position)
{
    m_value = valueAt(position);
    {
        const QSignalBlocker block(m_box);
        m_box->setValue(m_value);
    }
    // 正在拖、又没勾「拖动时也发送」：先不发，等松手(sliderReleased)
    if (m_slider->isSliderDown() && !m_sendWhileDragging)
        return;
    scheduleSend();
}

void SliderTile::valueEdited(double value)
{
    // 框里输入的数可以不在步长的格子上(步长 10 也能填 1234)，原样发；滑条挪到最近的一档
    m_value = value;
    {
        const QSignalBlocker block(m_slider);
        m_slider->setValue(positionOf(value));
    }
    scheduleSend();
}

void SliderTile::scheduleSend()
{
    // 已经在等了就不重新计时：一直在变的话每 100 ms 发一次，而不是一直推迟到不变了才发
    if (!m_sendTimer->isActive())
        m_sendTimer->start();
}

void SliderTile::sendValue(bool force)
{
    if (m_command.isEmpty()) {
        // 还没设置命令：滑条照样能拖，只是不发。在滑条旁边浮出一行提示(不弹设置窗口：随手拖一下就弹窗太打扰)
        QToolTip::showText(m_slider->mapToGlobal(QPoint(0, m_slider->height())), noCommandHint(), m_slider);
        return;
    }
    const QString text = valueText();
    if (text == m_lastSent && !force)
        return;  // 跟上次发的一样(比如来回拖了一圈又回到原处)，不重复发
    m_lastSent = text;
    QString command = m_command;
    emit commandRequested(command.replace(kPlaceholder, text).toUtf8() + m_lineEnding);
}

QPoint SliderTile::titlePosition(const QSize &) const
{
    return {12, 8};
}

void SliderTile::titleSizeChanged(const QSize &titleSize)
{
    // 内容区从控件的 (8, 8) 开始，名字从 y = 8 开始，所以上边留出名字的高度再空 2 像素
    if (m_row)  // 基类构造时就会调一次，那时还没建好
        m_row->setContentsMargins(4, titleSize.height() + 2, 4, 0);
}

bool SliderTile::eventFilter(QObject *watched, QEvent *event)
{
    // 滑条、数值框没有焦点时，滚轮事件不给它们(返回 true = 这个事件到此为止)
    if (event->type() == QEvent::Wheel && (watched == m_slider || watched == m_box)
        && !static_cast<QWidget *>(watched)->hasFocus()) {
        event->ignore();
        return true;
    }
    return Tile::eventFilter(watched, event);
}

void SliderTile::fillContextMenu(QMenu *menu)
{
    // 比如设备重启了、刚连上：值没变，但想让设备再收一次
    menu->addAction(tr("再发一次当前值"), this, [this] { sendValue(true); })->setEnabled(!m_command.isEmpty());
}

void SliderTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("滑条设置"));

    // 数值输入框：范围放得很宽，6 位小数够用
    auto number = [&dialog](double value) {
        auto *box = new NumberBox(&dialog);
        box->setRange(-1e9, 1e9);
        box->setDecimals(6);
        box->setValue(value);
        return box;
    };
    auto *minimum = number(m_minimum);
    auto *maximum = number(m_maximum);
    auto *step = number(m_step);

    auto *decimals = new QSpinBox(&dialog);
    decimals->setRange(0, 6);
    decimals->setValue(m_decimals);

    auto *command = new QLineEdit(m_command, &dialog);
    command->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    command->setPlaceholderText(tr("比如 SPEED ${value}"));
    command->setMinimumWidth(260);

    auto *ending = new QComboBox(&dialog);
    LineEnding::populate(ending, m_lineEnding);

    auto *whileDragging = new QCheckBox(tr("拖动时也发送(最多每 100 ms 一条)"), &dialog);
    whileDragging->setChecked(m_sendWhileDragging);

    // 下面一行实时显示：现在的值填进去会发什么；填错了显示原因
    auto *preview = new QLabel(&dialog);
    preview->setWordWrap(true);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &dialog);
    QPushButton *save = buttons->button(QDialogButtonBox::Save);
    save->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto refresh = [&] {
        QString error = checkRange(minimum->value(), maximum->value(), step->value(), decimals->value());
        const QString text = command->text().trimmed();
        if (error.isEmpty() && !text.isEmpty() && !text.contains(kPlaceholder))
            error = tr("命令里要有 ${value}，发送时换成滑条的值");
        if (error.isEmpty()) {
            const double value = qBound(minimum->value(), m_value, maximum->value());
            QString sample = text;
            sample.replace(kPlaceholder, QString::number(value, 'f', decimals->value()));
            preview->setText(text.isEmpty() ? tr("还没填命令：拖滑条不会发送")
                                            : tr("现在的值会发送：%1").arg(sample));
        } else {
            preview->setText(error);
        }
        // 平时是灰色小字(note)，填错了变红(hintError)。属性改了要让样式表重新套一遍
        preview->setProperty("role", error.isEmpty() ? "note" : "hintError");
        Theme::repolish(preview);
        save->setEnabled(error.isEmpty());
    };
    for (QDoubleSpinBox *box : {minimum, maximum, step})
        connect(box, &QDoubleSpinBox::valueChanged, &dialog, refresh);
    connect(decimals, &QSpinBox::valueChanged, &dialog, refresh);
    connect(command, &QLineEdit::textChanged, &dialog, refresh);
    refresh();

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("最小值"), minimum);
    form->addRow(tr("最大值"), maximum);
    form->addRow(tr("步长"), step);
    form->addRow(tr("小数位数"), decimals);
    form->addRow(tr("发送命令"), command);
    form->addRow(tr("行尾"), ending);
    form->addRow(QString(), whileDragging);
    form->addRow(preview);
    form->addRow(buttons);

    if (dialog.exec() != QDialog::Accepted)
        return;

    m_minimum = minimum->value();
    m_maximum = maximum->value();
    m_step = step->value();
    m_decimals = decimals->value();
    m_command = command->text().trimmed();
    m_lineEnding = ending->currentData().toByteArray();
    m_sendWhileDragging = whileDragging->isChecked();
    m_lastSent.clear();  // 命令可能改了：下次值变了一定发
    refreshToolTip();
    applyRange();
}

// 保存：{"min": 0, "max": 100, "step": 1, "decimals": 0, "command": "SPEED ${value}", "lineEnding": "\r\n",
//        "sendWhileDragging": false, "value": 50}
// 现在的值也存：重启后滑条停在上次的位置(只显示，不会自己发给设备)
QJsonObject SliderTile::saveSettings() const
{
    return {
        {"min", m_minimum},
        {"max", m_maximum},
        {"step", m_step},
        {"decimals", m_decimals},
        {"command", m_command},
        {"lineEnding", QString::fromLatin1(m_lineEnding)},
        {"sendWhileDragging", m_sendWhileDragging},
        {"value", m_value},
    };
}

void SliderTile::loadSettings(const QJsonObject &settings)
{
    const double minimum = settings.value("min").toDouble(0);
    const double maximum = settings.value("max").toDouble(100);
    const double step = settings.value("step").toDouble(1);
    const int decimals = qBound(0, settings.value("decimals").toInt(0), 6);
    if (checkRange(minimum, maximum, step, decimals).isEmpty()) {  // 手改坏了：保留默认的 0 ~ 100
        m_minimum = minimum;
        m_maximum = maximum;
        m_step = step;
        m_decimals = decimals;
    }
    m_command = settings.value("command").toString();
    m_lineEnding = settings.value("lineEnding").toString(QStringLiteral("\r\n")).toLatin1();
    m_sendWhileDragging = settings.value("sendWhileDragging").toBool(false);
    m_value = settings.value("value").toDouble(m_minimum);
    refreshToolTip();
    applyRange();
}
