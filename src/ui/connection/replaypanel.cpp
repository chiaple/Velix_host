#include "ui/connection/replaypanel.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

#include "comm/replaysource.h"

ReplayPanel::ReplayPanel(QWidget *parent)
    : ConnectionPanel(parent)
    , m_source(new ReplaySource(this))
    , m_name(new QLabel(this))
    , m_choose(new QPushButton(tr("选择录制文件…"), this))
    , m_speed(new QComboBox(this))
    , m_loop(new QCheckBox(tr("循环"), this))
{
    // 倍速：下拉框每项背后存一个数，0 表示不等、越快越好
    for (double speed : {0.25, 0.5, 1.0, 2.0, 5.0, 10.0})
        m_speed->addItem(tr("%1 倍速").arg(speed), speed);
    m_speed->addItem(tr("最快"), 0.0);
    m_speed->setCurrentIndex(2);
    m_speed->setToolTip(tr("按录制时的节奏放；倍速越大放得越快，「最快」不等直接全放完"));

    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->setAlignment(Qt::AlignTop);
    auto *layout = new QHBoxLayout;
    outer->addLayout(layout);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    layout->addWidget(m_choose);
    layout->addWidget(m_name);
    layout->addWidget(m_speed);
    layout->addWidget(m_loop);
    layout->addStretch();

    connect(m_choose, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("选择录制文件"), m_path,
                                                          tr("Velix 录制 (*.vxrec);;所有文件 (*)"));
        if (!path.isEmpty())
            setPath(path);
    });
    m_events = new QComboBox(this);
    m_events->setObjectName(QStringLiteral("replayEvents"));
    m_events->setMinimumContentsLength(24);
    m_events->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_events->setToolTip(tr("录制中的手动标记与警告、错误。定位后暂停示波器显示，回放继续接收；底部「继续」可回到最新。"));
    m_jump = new QPushButton(tr("定位事件"), this);
    m_events->setPlaceholderText(tr("打开录制后显示事件标记"));
    m_events->setEnabled(false);
    m_jump->setEnabled(false);
    auto *eventsRow = new QHBoxLayout;
    eventsRow->addWidget(new QLabel(tr("录制事件"), this));
    eventsRow->addWidget(m_events, 1);
    eventsRow->addWidget(m_jump);
    outer->addLayout(eventsRow);
    connect(m_source, &DataSource::opened, this, [this] {
        const auto previous = m_events->currentData();
        m_events->clear();
        for (const auto &event : m_source->markers())
            m_events->addItem(tr("%1 s · %2").arg(event.timeMs / 1000.0, 0, 'f', 3).arg(event.text), event.timeMs);
        const int selected = m_events->findData(previous);
        if (selected >= 0) m_events->setCurrentIndex(selected);
        m_events->setEnabled(m_events->count() > 0);
        m_jump->setEnabled(m_events->count() > 0);
    });
    connect(m_jump, &QPushButton::clicked, this, [this] {
        if (m_events->currentIndex() >= 0) emit seekRequested(m_events->currentData().toUInt());
    });
    setPath({});
}

DataSource *ReplayPanel::source() const
{
    return m_source;
}

void ReplayPanel::setPath(const QString &path)
{
    m_path = path;
    if (m_events) { m_events->clear(); m_events->setEnabled(false); m_jump->setEnabled(false); }
    m_name->setText(path.isEmpty() ? tr("未选择文件") : QFileInfo(path).fileName());
    m_name->setToolTip(path);
}

bool ReplayPanel::open(QString *error)
{
    if (m_path.isEmpty()) {
        *error = tr("先选一个录制文件(连着设备时点「录制」录下来的 .vxrec)");
        return false;
    }
    return m_source->open(m_path, m_speed->currentData().toDouble(), m_loop->isChecked());
}

void ReplayPanel::setConnected(bool connected)
{
    m_choose->setEnabled(!connected);
    m_speed->setEnabled(!connected);
    m_loop->setEnabled(!connected);
}

QJsonObject ReplayPanel::saveSettings() const
{
    return {{"path", m_path}, {"speed", m_speed->currentData().toDouble()}, {"loop", m_loop->isChecked()}};
}

void ReplayPanel::loadSettings(const QJsonObject &settings)
{
    setPath(settings.value("path").toString());
    const int speed = m_speed->findData(settings.value("speed").toDouble(1.0));
    if (speed >= 0)
        m_speed->setCurrentIndex(speed);
    m_loop->setChecked(settings.value("loop").toBool());
}

QString ReplayPanel::brief() const
{
    return m_path.isEmpty() ? tr("尚未选择文件") : QFileInfo(m_path).fileName();
}
