#include "ui/mainwindow.h"

#include <QComboBox>
#include <QIcon>
#include <QLabel>
#include <QPushButton>
#include <QSerialPortInfo>
#include <QSplitter>
#include <QStatusBar>
#include <QTimer>
#include <QToolBar>

#include "comm/serialsource.h"
#include "data/channelstore.h"
#include "ui/channelpanel.h"
#include "ui/consolepanel.h"
#include "ui/theme.h"
#include "ui/waveformpanel.h"

#include <algorithm>

namespace {

// 串口排序用：越像单片机串口排得越前面，数字越小越靠前
//   0  USB 转串口(CH340、CP2102、FT232、ST-Link 虚拟串口……)，系统能读到 USB 厂商号
//   1  其他
//   2  蓝牙虚拟串口、macOS 的 debug-console 这类系统自带的，基本不会是要连的设备
int portRank(const QSerialPortInfo &info)
{
    const QString name = info.portName();
    if (name.contains(QLatin1String("Bluetooth"), Qt::CaseInsensitive)
        || name.contains(QLatin1String("debug-console"), Qt::CaseInsensitive))
        return 2;
    if (info.hasVendorIdentifier() || name.contains(QLatin1String("usb"), Qt::CaseInsensitive))
        return 0;
    return 1;
}

} // namespace

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , m_source(new SerialSource(this))
    , m_decoder(new StreamDecoder(this))
    , m_store(new ChannelStore(200000, this))
{
    setWindowTitle(tr("Velix 上位机"));
    resize(1200, 760);

    setupToolBar();
    setupCentralArea();
    setupStatusBar();
    connectDataFlow();

    refreshPorts();
    updateConnectionState();
}

void MainWindow::setupToolBar()
{
    QToolBar *bar = addToolBar(tr("连接"));
    bar->setMovable(false);

    // 左上角：应用图标 + VELIX 字样。
    // pixmap 按屏幕像素密度取图(Retina 屏是 2 倍)，缩小后不会糊
    auto *logo = new QLabel(bar);
    logo->setPixmap(QIcon(QStringLiteral(":/icon/app-icon.png"))
                        .pixmap(QSize(28, 28), devicePixelRatioF()));

    auto *brand = new QLabel(QStringLiteral("VELIX"), bar);
    brand->setObjectName(QStringLiteral("brand"));

    m_portBox = new QComboBox(bar);
    m_portBox->setSizeAdjustPolicy(QComboBox::AdjustToContents);

    m_refreshButton = new QPushButton(tr("刷新"), bar);

    // 可编辑：列表外的波特率直接输入
    m_baudBox = new QComboBox(bar);
    m_baudBox->setEditable(true);
    m_baudBox->addItems({"2000000", "1000000", "921600", "460800", "115200"});

    // 协议：默认自动识别，同一条数据流里的波形帧和文字会自动分开；误判时可以手动锁定
    m_protocolBox = new QComboBox(bar);
    m_protocolBox->addItem(tr("自动识别"), int(StreamDecoder::Mode::Auto));
    m_protocolBox->addItem(tr("仅 JustFloat"), int(StreamDecoder::Mode::JustFloatOnly));
    m_protocolBox->addItem(tr("仅文字 / FireWater"), int(StreamDecoder::Mode::TextOnly));

    m_connectButton = new QPushButton(bar);
    m_connectButton->setObjectName(QStringLiteral("connectButton"));

    bar->addWidget(logo);
    bar->addWidget(brand);
    bar->addWidget(new QLabel(tr("串口"), bar));
    bar->addWidget(m_portBox);
    bar->addWidget(m_refreshButton);
    bar->addSeparator();
    bar->addWidget(new QLabel(tr("波特率"), bar));
    bar->addWidget(m_baudBox);
    bar->addSeparator();
    bar->addWidget(new QLabel(tr("协议"), bar));
    bar->addWidget(m_protocolBox);
    bar->addWidget(m_connectButton);
}

// 布局：
//   ┌────────────────────────────┬──────────┐
//   │           波形区            │          │
//   ├────────────────────────────┤  通道列表 │
//   │           命令行            │          │
//   └────────────────────────────┴──────────┘
// 用 QSplitter 分隔，分隔条可以用鼠标拖动调整大小
void MainWindow::setupCentralArea()
{
    m_console = new ConsolePanel(this);

    auto *middle = new QSplitter(Qt::Vertical, this);
    middle->setHandleWidth(10);  // 分隔条透明，宽度就是面板之间的间距
    middle->addWidget(new WaveformPanel(m_store, middle));
    middle->addWidget(m_console);
    middle->setSizes({480, 180});     // 初始高度，像素
    middle->setStretchFactor(0, 1);   // 之后窗口变高时，多出来的高度只给波形区

    auto *channels = new ChannelPanel(m_store, this);
    channels->setMinimumWidth(240);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setHandleWidth(12);
    splitter->setContentsMargins(12, 12, 12, 12);
    splitter->addWidget(middle);
    splitter->addWidget(channels);
    splitter->setSizes({900, 280});
    splitter->setStretchFactor(0, 1);  // 窗口变宽时，多出来的宽度只给波形
    splitter->setChildrenCollapsible(false);

    setCentralWidget(splitter);
}

void MainWindow::setupStatusBar()
{
    m_stateLabel = new QLabel(this);
    m_stateLabel->setObjectName(QStringLiteral("connectionState"));
    m_statsLabel = new QLabel(this);
    statusBar()->addWidget(m_stateLabel);
    statusBar()->addPermanentWidget(m_statsLabel);  // 靠右，不会被临时消息盖住

    // 每秒刷新一次链路统计
    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &MainWindow::updateLinkStats);
    timer->start(1000);
}

// 信号与槽：左边的对象发出信号时，自动调用右边的函数
void MainWindow::connectDataFlow()
{
    // 工具栏
    connect(m_refreshButton, &QPushButton::clicked, this, &MainWindow::refreshPorts);
    connect(m_connectButton, &QPushButton::clicked, this, &MainWindow::toggleConnection);
    connect(m_protocolBox, &QComboBox::currentIndexChanged, this, [this] {
        m_decoder->setMode(StreamDecoder::Mode(m_protocolBox->currentData().toInt()));
    });

    // 数据源 -> 解码器 -> 数据中心 / 命令行
    connect(m_source, &DataSource::bytesReceived, m_decoder, [this](const QByteArray &data) {
        m_decoder->feed(data);
    });
    connect(m_decoder, &StreamDecoder::framesDecoded, m_store, &ChannelStore::appendFrames);
    connect(m_decoder, &StreamDecoder::textReceived, m_console, &ConsolePanel::appendReceived);
    connect(m_decoder, &StreamDecoder::channelInfoReceived, this, [this](const QList<ChannelMeta> &channels) {
        m_store->applyMeta(channels);
        m_console->appendInfo(tr("设备更新了 %1 个通道的名称").arg(channels.size()));
    });

    // 命令行 -> 数据源
    connect(m_console, &ConsolePanel::sendRequested, this, &MainWindow::sendToDevice);

    // 连接状态
    connect(m_source, &DataSource::opened, this, [this] {
        m_decoder->reset();  // 上次连接留下的半截数据和锁定的通道数不能带过来
        m_lastStats = m_decoder->stats();
        m_console->appendInfo(tr("已连接 %1").arg(m_source->description()));
        updateConnectionState();
    });
    connect(m_source, &DataSource::closed, this, [this] {
        m_console->appendInfo(tr("已断开"));
        updateConnectionState();
    });
    connect(m_source, &DataSource::errorOccurred, this, [this](const QString &message) {
        statusBar()->showMessage(message, 5000);
        m_console->appendInfo(message);
    });
}

void MainWindow::refreshPorts()
{
    const QString previous = m_portBox->currentData().toString();
    m_portBox->clear();

    QList<QSerialPortInfo> ports = QSerialPortInfo::availablePorts();
    // stable_sort：同一类里保持系统原来的顺序；比较规则用 lambda 现写
    std::stable_sort(ports.begin(), ports.end(), [](const QSerialPortInfo &a, const QSerialPortInfo &b) {
        return portRank(a) < portRank(b);
    });

    for (const QSerialPortInfo &info : ports) {
#ifdef Q_OS_MACOS
        // macOS 上同一个设备会出现 tty.* 和 cu.* 两项，主动连接惯例用 cu.*，只列这个
        if (info.portName().startsWith(QLatin1String("tty.")))
            continue;
#endif
        QString text = info.portName();
        if (!info.description().isEmpty())
            text += QStringLiteral("  (%1)").arg(info.description());

        // 下拉框每一项存两样东西：显示的文字，和背后的数据(真正的端口名)
        m_portBox->addItem(text, info.portName());
    }

    // 刷新前选中的串口还在的话，保持选中它；否则选排在最前面的
    const int index = m_portBox->findData(previous);
    m_portBox->setCurrentIndex(index >= 0 ? index : 0);
}

void MainWindow::toggleConnection()
{
    if (m_source->isOpen()) {
        m_source->close();
        return;
    }

    const QString port = m_portBox->currentData().toString();
    if (port.isEmpty()) {
        statusBar()->showMessage(tr("没有可用的串口"), 3000);
        return;
    }

    bool ok = false;
    const qint32 baud = m_baudBox->currentText().toInt(&ok);
    if (!ok || baud <= 0) {
        statusBar()->showMessage(tr("波特率无效"), 3000);
        return;
    }

    m_source->open(port, baud);
}

void MainWindow::updateConnectionState()
{
    const bool open = m_source->isOpen();

    m_connectButton->setText(open ? tr("断开") : tr("连接"));

    // 连接中不能换串口和波特率
    m_portBox->setEnabled(!open);
    m_baudBox->setEnabled(!open);
    m_refreshButton->setEnabled(!open);

    m_stateLabel->setText(open ? tr("● 已连接 %1").arg(m_source->description()) : tr("● 未连接"));

    // 样式表里按 connected 属性给按钮和状态文字换颜色，改完属性要刷新样式
    m_connectButton->setProperty("connected", open);
    m_stateLabel->setProperty("connected", open);
    Theme::repolish(m_connectButton);
    Theme::repolish(m_stateLabel);

    m_statsLabel->clear();
}

// 状态栏右侧：这一秒收到多少帧、多少行文字、多少认不出的字节、多少数据量
void MainWindow::updateLinkStats()
{
    const StreamDecoder::Stats now = m_decoder->stats();
    const StreamDecoder::Stats &last = m_lastStats;

    if (m_source->isOpen()) {
        QString text = tr("%L1 帧/s · 文字 %L2 行/s · 未识别 %L3 B/s · %4 KB/s")
                           .arg(now.frames - last.frames)
                           .arg(now.lines - last.lines)
                           .arg(now.unknownBytes - last.unknownBytes)
                           .arg((now.bytes - last.bytes) / 1024.0, 0, 'f', 1);
        if (m_decoder->lockedChannels() > 0)
            text.prepend(tr("JustFloat %1 通道 · ").arg(m_decoder->lockedChannels()));
        m_statsLabel->setText(text);
    }
    m_lastStats = now;
}

void MainWindow::sendToDevice(const QByteArray &data)
{
    const QString shown = QString::fromUtf8(data).trimmed();
    if (!m_source->isOpen()) {
        m_console->appendInfo(tr("未连接，没有发送：%1").arg(shown));
        return;
    }
    m_source->write(data);
    m_console->appendSent(shown);
}
