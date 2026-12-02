// 主窗口的文件传输：手动发文件(弹窗口选传输方式)、开始 / 结束传输、流程「传输文件」步骤
#include "ui/mainwindow.h"
#include "automation/describe.h"
#include "ui/variableprompt.h"
#include "comm/pluginprotocol.h"
#include "comm/recordingframes.h"
#include "data/pluginregistry.h"
#include "data/perfmonitor.h"
#include "ui/ambientrenderer.h"
#include "ui/connectionpopover.h"

#include "ui/glowfader.h"

#include "comm/replaysource.h"
#include "comm/serverbridge.h"
#include "ui/pluginmanager.h"

#include <QCoreApplication>
#include <QApplication>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QSpinBox>
#include <QLineEdit>
#include <QTextBrowser>
#include <QVBoxLayout>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QEventLoop>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QMenu>
#include <QMouseEvent>
#include <QFileDialog>
#include <QFontDatabase>
#include <QSaveFile>
#include <QIcon>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLabel>
#include <QGraphicsDropShadowEffect>
#include <QHBoxLayout>
#include <QLocale>
#include <QMessageBox>
#include <QPainter>
#include <QProgressBar>
#include <QProgressDialog>
#include "comm/appupdater.h"
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QStyle>
#include <QStyleOptionToolBar>
#include <QSplitter>
#include <QStandardPaths>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QWindow>
#include <QUuid>


#include <cmath>
#include <optional>

#include "automation/automationstore.h"
#include "automation/profilestore.h"
#include "automation/flowrunner.h"
#include "automation/rule.h"
#include "comm/updatechecker.h"
#include "comm/customprotocol.h"
#include "comm/customprotocolstore.h"
#include "comm/modbussource.h"
#include "comm/filetransfer.h"
#include "comm/datasource.h"
#include "comm/recording.h"
#include "data/channelstore.h"
#include "data/channelsender.h"
#include "comm/csvsource.h"
#include "data/functiondefinition.h"
#include "data/functionmanager.h"
#include "data/safeconfigfile.h"
#include "data/commandstore.h"
#include "data/filestore.h"
#include "data/terminalscreen.h"
#include "data/timewindow.h"
#include "data/frametime.h"
#include "ui/appearancedialog.h"
#include "ui/settingsdialog.h"
#include "ui/shortcutdialog.h"
#include "ui/imageeffects.h"
#ifdef Q_OS_MACOS
#include "ui/macwindow.h"
#endif
#ifdef Q_OS_WIN
#include "ui/winwindow.h"
#endif
#include "ui/channelpanel.h"
#include "ui/commandpanel.h"
#include "ui/consolepanel.h"
#include "ui/configdialog.h"
#include "ui/csvexportdialog.h"
#include "ui/channelprofilesdialog.h"
#include "ui/customprotocoldialog.h"
#include "ui/connection/modbuspanel.h"
#ifdef VELIX_HAS_RTT
#include "ui/connection/rttpanel.h"
#include "ui/connection/memorypanel.h"
#endif
#include "ui/connection/canpanel.h"
#ifdef VELIX_HAS_SERIALBUS
#include "ui/connection/canbuspanel.h"
#endif
#include "ui/connection/mqttpanel.h"
#include "ui/connection/networkpanels.h"
#include "ui/connection/replaypanel.h"
#include "ui/connection/csvpanel.h"
#include "ui/matcheditor.h"
#include "ui/shortcuts.h"
#include "ui/waveformview.h"
#include "ui/connection/serialpanel.h"
#include "ui/connection/simulatedpanel.h"
#ifdef VELIX_HAS_WEBSOCKETS
#include "ui/connection/websocketpanel.h"
#endif
#ifdef VELIX_HAS_LIBSSH
#include "ui/connection/sshpanel.h"
#endif
#include "ui/consoletile.h"
#include "ui/filepanel.h"
#include "ui/flowpanel.h"
#include "ui/sidebar.h"
#include "ui/soundplayer.h"
#include "ui/theme.h"
#include "ui/transferoptionseditor.h"
#include "ui/workspace.h"
#include "ui/helptext.h"
#include "ui/logsettings.h"
#include "data/applog.h"

#include <algorithm>
#include <climits>
#include <memory>
#include <utility>

// 手动发文件(文件区的「发送」、命令行的「文件」菜单)：每次弹窗口选传输方式再发，传错方式板子那边没反应、容易误会。
// 窗口里先填上次手动发用的；第一次用老版本在这个文件上设的；都没有用默认的(YMODEM)。
// 流程的「传输文件」步骤在步骤里设好，不弹
void MainWindow::sendFile(const QString &fileId)
{
    const int index = m_files->indexOf(fileId);
    if (index < 0)
        return;
    const FileEntry file = m_files->at(index);  // 拷一份：窗口开着时文件区可能变

    TransferOptions options;
    QSettings settings;
    const QJsonObject last = QJsonDocument::fromJson(settings.value(QStringLiteral("transfer/lastManual")).toByteArray()).object();
    if (!last.isEmpty())
        TransferOptions::fromJson(last, options, nullptr);
    else if (file.hasLegacyOptions)
        options = file.legacyOptions;

    QDialog dialog(this);
    dialog.setWindowTitle(tr("发送文件"));
    auto *what = new QLabel(tr("「%1」 · %2").arg(file.name, QDir::toNativeSeparators(file.path)), &dialog);
    what->setProperty("role", "commandContent");
    what->setWordWrap(true);
    auto *editor = new TransferOptionsEditor(&dialog);
    editor->setObjectName(QStringLiteral("manualTransferOptions"));
    editor->setValue(options);
    auto *note = new QLabel(tr("请按设备端接收方式选择（Bootloader 协议）。下次手动发送将默认沿用本次设置；"
                               "流程中的「传输文件」步骤需在对应步骤中单独配置"),
                            &dialog);
    note->setProperty("role", "hint");
    note->setWordWrap(true);
    HelpText::attach(note);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("发送"));
    buttons->button(QDialogButtonBox::Ok)->setProperty("role", "primary");
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(what);
    layout->addWidget(editor);
    layout->addWidget(note);
    layout->addWidget(buttons);
    layout->setSizeConstraint(QLayout::SetFixedSize);
    if (dialog.exec() != QDialog::Accepted)
        return;
    options = editor->value();
    settings.setValue(QStringLiteral("transfer/lastManual"), QJsonDocument(options.toJson()).toJson(QJsonDocument::Compact));

    const QString label = tr("%1 · %2").arg(file.name, options.describe());
    if (!confirmManualSend(label))  // 流程正在跑时，跟手动发命令一样先问一下
        return;

    QByteArray data;
    QString error;
    if (!file.read(&data, &error) || !startTransfer(data, file.fileName(), options, label, false, &error)) {
        m_console->appendInfo(tr("没有发送文件：%1").arg(error));
        statusBar()->showMessage(tr("没有发送文件：%1").arg(error), 5000);
    }
}

bool MainWindow::startTransfer(const QByteArray &data, const QString &fileName, const TransferOptions &options,
                               const QString &label, bool fromFlow, QString *error)
{
    // 外部烧录工具自己连调试器 / USB：没连接也能烧
    DataSource *source = activeSource();
    if (!source && options.protocol != TransferOptions::Protocol::Programmer) {
        *error = tr("未连接");
        return false;
    }
    if (m_transfer) {
        *error = tr("「%1」尚未传输完成").arg(m_transferLabel);
        return false;
    }

    m_transfer = FileTransfer::create(options, this);
    m_transferLabel = label;
    m_transferFromFlow = fromFlow;
    m_decoder->discardPending();  // 解码器里攒着的半截文字(比如设备一直发的 CCC)不要了

    // 传输协议要发的字节直接写给设备，不进命令行(都是二进制)；进度、结果显示在状态栏和命令行
    connect(m_transfer, &FileTransfer::sendRequested, this, [this](const QByteArray &bytes) {
        if (DataSource *current = activeSource())
            current->write(bytes);
    });
    connect(m_transfer, &FileTransfer::logMessage, m_console, &ConsolePanel::appendInfo);
    connect(m_transfer, &FileTransfer::received, m_console, &ConsolePanel::appendReceived);
    connect(m_transfer, &FileTransfer::progress, this, [this](qint64 done, qint64 total) {
        m_transferProgress->setValue(total > 0 ? int(done * 1000 / total) : 1000);
        m_transferText->setText(tr("%1  %2 / %3").arg(m_transferLabel, QLocale().formattedDataSize(done),
                                                        QLocale().formattedDataSize(total)));
    });
    connect(m_transfer, &FileTransfer::finished, this, [this](FileTransfer::Result result, const QString &message) {
        onTransferFinished(int(result), message);
    });

    m_transferProgress->setRange(0, 1000);
    m_transferProgress->setValue(0);
    m_transferText->setText(tr("%1  %2").arg(label, QLocale().formattedDataSize(data.size())));
    m_transferBar->show();
    m_statsLabel->hide();  // 传输时链路统计没什么用，状态栏的位置让给进度
    m_console->appendInfo(tr("开始传输 %1(%2，%3 字节)").arg(label, fileName).arg(data.size()));
    m_transfer->start(data, fileName);
    m_console->flushPending();  // 传输开始了：这几行提示马上显示，排在设备之后的回复前面
    return true;
}

void MainWindow::onTransferFinished(int result, const QString &message)
{
    const auto outcome = FileTransfer::Result(result);
    const QString text = tr("传输 %1 %2：%3").arg(m_transferLabel, FileTransfer::resultText(outcome), message);
    m_console->appendInfo(text);
    m_console->flushPending();  // 传输结果马上显示，设备紧接着打印的文字(收完的报告)排在它后面
    statusBar()->showMessage(text, 8000);
    m_transferBar->hide();
    m_statsLabel->show();

    // 传输对象正在发 finished 信号，不能马上 delete，等这次事件处理完再删
    m_transfer->deleteLater();
    m_transfer = nullptr;

    // 流程发起的：告诉执行引擎结果，流程接着往下走(放在最后：它可能马上又发起下一次传输)
    if (std::exchange(m_transferFromFlow, false))
        m_runner->transferFinished(outcome == FileTransfer::Result::Success, message);
}

void MainWindow::startFlowTransfer(const QString &file, bool ownOptions, const QJsonObject &options,
                                   FileStore::Match fileBy)
{
    // 按编号、名字、标签依次找；找不到或者有好几个对得上，流程这一步失败并说明原因
    QString error;
    const int index = m_files->find(file, fileBy, &error);
    if (index < 0) {
        m_runner->transferFinished(false, error);
        return;
    }
    const FileEntry &entry = m_files->at(index);
    // 步骤里设了传输方式就用它；老流程没设的，用老版本在文件上设的(都没有就是默认的)
    TransferOptions transfer = entry.legacyOptions;
    if (ownOptions && !TransferOptions::fromJson(options, transfer, &error)) {
        m_runner->transferFinished(false, error);
        return;
    }
    QByteArray data;
    const QString label = tr("%1 · %2").arg(entry.name, transfer.describe());
    if (!entry.read(&data, &error) || !startTransfer(data, entry.fileName(), transfer, label, true, &error))
        m_runner->transferFinished(false, error);
}
