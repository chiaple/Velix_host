// 主窗口的录制：开始 / 停止录制、事件标记、CSV 流式写入、录制按钮状态
#include "ui/mainwindow.h"

#include <QComboBox>
#include <QFileDialog>
#include <QInputDialog>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QSettings>
#include <QStatusBar>

#include "comm/customprotocolstore.h"
#include "comm/recording.h"
#include "comm/recordingframes.h"
#include "data/channelstore.h"
#include "data/functionmanager.h"
#include "data/timewindow.h"
#include "data/userdirectory.h"
#include "ui/consolepanel.h"
#include "ui/theme.h"
#include "ui/workspace.h"

void MainWindow::toggleRecording()
{
#ifdef __EMSCRIPTEN__
    if (m_web) {
        if (m_webRecordingPending) return;
        m_webRecordingPending = true;
        m_recordButton->setEnabled(false);
        const bool recording = m_webRecording.value("active").toBool();
        webTool("manage_files_and_recording", {{"action", recording ? "stop_recording" : "start_recording"}},
                [this] { m_webRecordingPending = false; refreshWebControls(); });
        return;
    }
#endif
    if (m_recorder->isRecording()) {
        m_recorder->stop();
        m_console->appendInfo(tr("录制结束，存在 %1(%L2 字节)").arg(m_recorder->path()).arg(m_recorder->bytesRecorded()));
        if (m_csvStream.isActive()) {
            m_csvTimer->stop();
            waitForFunctions(tr("停止录制"));  // 等 function 在后台算完，最后一点的输出才不是空的
            m_csvStream.stop(*m_store, m_workspace->timeWindow()->frameIntervalUs());
            m_console->appendInfo(m_csvStream.framesLost() > 0
                                      ? tr("CSV 存在 %1(%L2 行；%L3 帧来不及写，被挤出了缓冲区)")
                                            .arg(m_csvStream.path()).arg(m_csvStream.rowsWritten())
                                            .arg(m_csvStream.framesLost())
                                      : tr("CSV 存在 %1(%L2 行)").arg(m_csvStream.path()).arg(m_csvStream.rowsWritten()));
        }
        updateRecordButton();
        return;
    }
    const QString name = QCoreApplication::translate("MainWindow", "Velix 录制 %1.vxrec").arg(QDateTime::currentDateTime().toString("yyyyMMdd-hhmmss"));
    const QString path = QFileDialog::getSaveFileName(this, tr("录制到"),
                                                      QDir(UserDirectory::defaultExportsDir()).filePath(name),
                                                      tr("Velix 录制 (*.vxrec)"));
    QString error;
    QJsonObject metadata;
    // 名字沿用 virtualTimeOrigin：老版本的录制文件也是这个键
    metadata.insert(QStringLiteral("virtualTimeOrigin"), m_functions->currentTime());
    metadata.insert(QStringLiteral("functions"), m_functions->functions());
    metadata.insert("frameIntervalUs", m_workspace->timeWindow()->frameIntervalUs());
    QJsonArray channelMeta;
    for (int c = 0; c < m_store->actualChannelCount(); ++c) {
        const auto &channel = m_store->channel(m_store->actualChannelIndex(c));
        channelMeta.append(QJsonObject{{"name", channel.deviceName}, {"unit", channel.deviceUnit}});
    }
    metadata.insert("channelMeta", channelMeta);
    // 录制时选的协议：参考波形直接读录制文件时按它解析(RecordingFrames)
    {
        const QString key = m_protocolBox ? m_protocolBox->currentData().toString() : QString();
        QJsonObject custom;
        if (const CustomProtocolDefinition *definition = protocolDefinition(key))
            custom = definition->toJson();
        const QJsonObject protocol = RecordingFrames::protocolMetadata(key, custom);
        for (auto it = protocol.begin(); it != protocol.end(); ++it)
            metadata.insert(it.key(), it.value());
    }
    if (path.isEmpty() || !m_recorder->start(path, metadata, &error)) {
        if (!error.isEmpty())
            QMessageBox::warning(this, tr("录制"), tr("开始不了录制：%1").arg(error));
        updateRecordButton();
        return;
    }
    m_lastRecordedEvent.clear(); m_lastRecordedEventMs = -1000;
    m_console->appendInfo(tr("开始录制到 %1").arg(path));
    // 「设置」→「数据」里打开了：同时把解析后的通道数据边收边写进同名的 .csv
    if (QSettings().value(QStringLiteral("data/recordCsv"), false).toBool()) {
        const QFileInfo info(path);
        const QString csvPath = info.dir().filePath(info.completeBaseName() + QStringLiteral(".csv"));
        QString csvError;
        if (m_csvStream.start(csvPath, *m_store, &csvError)) {
            if (!m_csvTimer) {
                m_csvTimer = new QTimer(this);
                connect(m_csvTimer, &QTimer::timeout, this, &MainWindow::flushCsvStream);
            }
            m_csvTimer->start(200);
            m_console->appendInfo(tr("同时把通道数据写进 %1").arg(csvPath));
        } else {
            m_console->appendInfo(tr("CSV 开不了：%1(录制照常)").arg(csvError));
        }
    }
    updateRecordButton();
}

void MainWindow::addRecordingMarker()
{
    if (!m_recorder->isRecording()) {
        statusBar()->showMessage(tr("请先开始录制"), 3000);
        return;
    }
    bool ok = false;
    const QString text = QInputDialog::getText(this, tr("录制事件标记"), tr("标记内容"), QLineEdit::Normal, {}, &ok);
    if (!ok || text.trimmed().isEmpty()) return;
    QString error;
    if (!m_recorder->addMarker(text, "manual", &error)) QMessageBox::warning(this, tr("录制标记"), error);
    else statusBar()->showMessage(tr("已标记：%1").arg(text.trimmed()), 3000);
    updateRecordButton();
}

void MainWindow::maybeRecordEvent(const QString &text)
{
    if (!m_recordAutomaticEvents || !m_recorder->isRecording()) return;
    const bool error = text.contains("[ERROR]", Qt::CaseInsensitive) || text.contains(QStringLiteral("[错误]"));
    const bool warning = text.contains("[WARN]", Qt::CaseInsensitive) || text.contains(QStringLiteral("[警告]"));
    if (!error && !warning) return;
    const qint64 now = m_recorder->elapsedMs();
    if (text == m_lastRecordedEvent && now - m_lastRecordedEventMs < 1000) return;
    m_lastRecordedEvent = text; m_lastRecordedEventMs = now;
    m_recorder->addMarker(text, error ? "error" : "warning");
}

void MainWindow::flushCsvStream()
{
    QString error;
    // 只写到 function 输出都写好的那一帧：后台算时最近几帧的输出还没回来，先不写，下次再写
    if (!m_csvStream.flush(*m_store, m_workspace->timeWindow()->frameIntervalUs(), &error, m_functions->readyFrames())) {
        m_csvTimer->stop();
        m_console->appendInfo(tr("CSV 写不进去了，停了：%1(录制照常)").arg(error));
    }
}

void MainWindow::updateRecordButton()
{
    bool recording = m_recorder->isRecording();
    qint64 seconds = m_recorder->elapsedMs() / 1000;
#ifdef __EMSCRIPTEN__
    if (m_web) {
        recording = m_webRecording.value("active").toBool();
        seconds = m_webRecording.value("elapsedMs").toInteger() / 1000;
    }
#endif
    m_recordButton->setChecked(recording);
    const qreal ratio = m_recordButton->devicePixelRatioF();
    QPixmap icon(QSize(qRound(20 * ratio), qRound(20 * ratio)));
    icon.setDevicePixelRatio(ratio);
    icon.fill(Qt::transparent);
    {
        QPainter painter(&icon);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(Theme::color(recording ? QStringLiteral("danger") : QStringLiteral("text")));
        if (recording) painter.drawRoundedRect(QRectF(4, 4, 12, 12), 1.5, 1.5);
        else painter.drawEllipse(QRectF(4, 4, 12, 12));
    }
    m_recordButton->setIcon(QIcon(icon));
    m_recordButton->setText(QString());
    m_recordButton->setAccessibleName(recording ? tr("停止录制") : tr("开始录制"));
    const QString tip = recording
        ? tr("正在录制 %1:%2，点击停止录制").arg(seconds / 60, 2, 10, QLatin1Char('0'))
                                               .arg(seconds % 60, 2, 10, QLatin1Char('0'))
        : tr("开始录制：保存收到的原始数据为 .vxrec，可通过「回放文件」重放");
#ifdef __EMSCRIPTEN__
    if (m_web) {
        m_recordButton->setToolTip(tr("桌面端 · %1").arg(tip));
        m_recordButton->setAccessibleDescription(tip);
        return;
    }
#endif
    m_recordButton->setToolTip(tip + tr("\n右键可添加事件标记、设置自动标记警告和错误"));
    m_recordButton->setAccessibleDescription(tip);
}
