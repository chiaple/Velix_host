#include "ui/connection/csvpanel.h"

#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>

#include <cmath>

#include "comm/csvsource.h"

CsvPanel::CsvPanel(QWidget *parent)
    : ConnectionPanel(parent), m_source(new CsvSource(this)),
      m_choose(new QPushButton(tr("选择 CSV…"), this)), m_name(new QLabel(this))
{
    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(m_choose);
    layout->addWidget(m_name);
    layout->addStretch();
    connect(m_choose, &QPushButton::clicked, this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("选择 CSV"), m_path, tr("CSV 表格 (*.csv)"));
        if (!path.isEmpty()) setPath(path);
    });
    setPath({});
}

DataSource *CsvPanel::source() const { return m_source; }

void CsvPanel::setPath(const QString &path)
{
    m_path = path;
    m_name->setText(path.isEmpty() ? tr("未选择文件") : QFileInfo(path).fileName());
    m_name->setToolTip(path);
}

bool CsvPanel::open(QString *error)
{
    if (m_path.isEmpty()) { if (error) *error = tr("请先选择 CSV 文件"); return false; }
    if (!m_source->load(m_path, error)) return false;
    const auto &data = m_source->data();
    double intervalUs = data.intervalUs;
    if (intervalUs <= 0) {
        bool accepted = false;
        intervalUs = QInputDialog::getDouble(this, tr("采样间隔"), tr("每帧间隔（微秒）："),
                                             1000, 0.001, 3600e6, 3, &accepted);
        if (!accepted) return false;
    }
    QStringList names;
    for (const ChannelMeta &channel : data.channels)
        names << (channel.unit.isEmpty() ? channel.name : tr("%1 (%2)").arg(channel.name, channel.unit));
    QStringList preview;
    for (int i = 0; i < qMin(3, data.frames.size()); ++i) {
        QStringList cells;
        for (float value : data.frames.at(i))
            cells << (std::isnan(value) ? tr("空") : QString::number(value));
        preview << cells.join(QStringLiteral(" | "));
    }
    const QString message = tr("通道：%1\n帧数：%2\n采样间隔：%3 μs\n前几帧：\n%4\n\n"
                               "打开后将替换当前通道和数据，最多保留与缓冲区大小相同的帧数(默认 20 万，可在「设置」→「数据」中修改)。")
                                .arg(names.join(QStringLiteral("、"))).arg(data.frames.size())
                                .arg(intervalUs, 0, 'g', 10).arg(preview.join(QLatin1Char('\n')));
    if (QMessageBox::question(this, tr("预览 CSV"), message) != QMessageBox::Yes) return false;
    m_source->start(intervalUs);
    return true;
}

void CsvPanel::setConnected(bool connected) { m_choose->setEnabled(!connected); }
QJsonObject CsvPanel::saveSettings() const { return {{"path", m_path}}; }
void CsvPanel::loadSettings(const QJsonObject &settings) { setPath(settings.value("path").toString()); }

QString CsvPanel::brief() const { return m_path.isEmpty() ? tr("尚未选择文件") : QFileInfo(m_path).fileName(); }
