#include "mainwindow.h"

#include <QComboBox>
#include <QIcon>
#include <QLabel>
#include <QPushButton>
#include <QSerialPortInfo>
#include <QSplitter>
#include <QStatusBar>
#include <QTimer>
#include <QToolBar>

#include "consolepanel.h"
#include "controlpanel.h"
#include "seriallink.h"
#include "statuspanel.h"
#include "theme.h"

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
    , m_link(new SerialLink(this))
{
    setWindowTitle(tr("Velix 上位机"));
    resize(1000, 640);

    setupToolBar();
    setupCentralArea();
    setupStatusBar();

    // 信号与槽：左边的对象发出信号时，自动调用右边的函数
    connect(m_refreshButton, &QPushButton::clicked, this, &MainWindow::refreshPorts);
    connect(m_connectButton, &QPushButton::clicked, this, &MainWindow::toggleConnection);
    connect(m_link, &SerialLink::opened, this, &MainWindow::updateConnectionState);
    connect(m_link, &SerialLink::closed, this, &MainWindow::updateConnectionState);

    // 处理函数只有一两行时，直接写成 lambda(就地定义的匿名函数)
    connect(m_link, &SerialLink::errorOccurred, this, [this](const QString &message) {
        statusBar()->showMessage(message, 5000);
    });
    connect(m_link, &SerialLink::bytesReceived, this, [this](const QByteArray &data) {
        m_rxBytes += data.size();
    });

    // 每秒刷新一次接收速率，相当于固件里的 1Hz 定时器中断
    auto *rateTimer = new QTimer(this);
    connect(rateTimer, &QTimer::timeout, this, &MainWindow::updateRxRate);
    rateTimer->start(1000);

    refreshPorts();
    updateConnectionState();
}

void MainWindow::setupToolBar()
{
    QToolBar *bar = addToolBar(tr("串口"));
    bar->setMovable(false);

    m_portBox = new QComboBox(bar);
    m_portBox->setSizeAdjustPolicy(QComboBox::AdjustToContents);

    m_refreshButton = new QPushButton(tr("刷新"), bar);

    // 固件 USART1 / USART3 都是 2 Mbps，放第一个当默认值；可编辑，列表外的波特率直接输入
    m_baudBox = new QComboBox(bar);
    m_baudBox->setEditable(true);
    m_baudBox->addItems({"2000000", "1000000", "921600", "115200"});

    m_connectButton = new QPushButton(bar);
    m_connectButton->setObjectName(QStringLiteral("connectButton"));

    // 左上角：标志图案 + VELIX 字样。
    // pixmap 按屏幕像素密度渲染(Retina 屏是 2 倍)，SVG 缩放后不会糊
    auto *logo = new QLabel(bar);
    logo->setPixmap(QIcon(QStringLiteral(":/icon/velix-mark.svg"))
                        .pixmap(QSize(24, 24), devicePixelRatioF()));

    auto *brand = new QLabel(QStringLiteral("VELIX"), bar);
    brand->setObjectName(QStringLiteral("brand"));

    bar->addWidget(logo);
    bar->addWidget(brand);
    bar->addWidget(new QLabel(tr("串口"), bar));
    bar->addWidget(m_portBox);
    bar->addWidget(m_refreshButton);
    bar->addSeparator();
    bar->addWidget(new QLabel(tr("波特率"), bar));
    bar->addWidget(m_baudBox);
    bar->addWidget(m_connectButton);
}

// 布局：
//   ┌──────────┬────────────────────┬──────────┐
//   │          │       波形区        │          │
//   │ 控制面板  ├────────────────────┤ 状态面板  │
//   │          │       命令行        │          │
//   └──────────┴────────────────────┴──────────┘
// 用 QSplitter 分隔，中间的分隔条可以用鼠标拖动调整大小
void MainWindow::setupCentralArea()
{
    // 控件创建时指定父对象，父对象销毁时会自动 delete 它，不用手动释放
    auto *waveform = new QLabel(tr("波形区（还没做）"), this);
    waveform->setProperty("role", "placeholder");  // 外观在 dark.qss 里按 role 定义
    waveform->setAlignment(Qt::AlignCenter);

    auto *middle = new QSplitter(Qt::Vertical, this);
    middle->setHandleWidth(10);  // 分隔条透明，宽度就是面板之间的间距
    middle->addWidget(waveform);
    middle->addWidget(new ConsolePanel(middle));
    middle->setSizes({430, 150});     // 初始高度，像素
    middle->setStretchFactor(0, 1);   // 之后窗口变高时，多出来的高度只给波形区

    auto *controls = new ControlPanel(this);
    controls->setMinimumWidth(260);

    auto *status = new StatusPanel(this);
    status->setMinimumWidth(220);

    auto *splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setHandleWidth(12);
    splitter->setContentsMargins(12, 12, 12, 12);
    splitter->addWidget(controls);
    splitter->addWidget(middle);
    splitter->addWidget(status);
    splitter->setStretchFactor(1, 1);  // 窗口变宽时，多出来的宽度只给中间
    splitter->setChildrenCollapsible(false);

    setCentralWidget(splitter);
}

void MainWindow::setupStatusBar()
{
    m_stateLabel = new QLabel(this);
    m_stateLabel->setObjectName(QStringLiteral("connectionState"));
    m_rateLabel = new QLabel(this);
    statusBar()->addWidget(m_stateLabel);
    statusBar()->addPermanentWidget(m_rateLabel);  // 靠右，不会被临时消息盖住
}

void MainWindow::refreshPorts()
{
    const QString previous = m_portBox->currentData().toString();
    m_portBox->clear();

    const QList<QSerialPortInfo> ports = QSerialPortInfo::availablePorts();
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

    // 刷新前选中的串口还在的话，保持选中它
    const int index = m_portBox->findData(previous);
    if (index >= 0)
        m_portBox->setCurrentIndex(index);
}

void MainWindow::toggleConnection()
{
    if (m_link->isOpen()) {
        m_link->close();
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

    m_link->open(port, baud);
}

void MainWindow::updateConnectionState()
{
    const bool open = m_link->isOpen();

    m_connectButton->setText(open ? tr("断开") : tr("连接"));

    // 连接中不能换串口和波特率
    m_portBox->setEnabled(!open);
    m_baudBox->setEnabled(!open);
    m_refreshButton->setEnabled(!open);

    m_stateLabel->setText(open ? tr("● 已连接 %1").arg(m_link->portName()) : tr("● 未连接"));

    // 样式表里按 connected 属性给按钮和状态文字换颜色，改完属性要刷新样式
    m_connectButton->setProperty("connected", open);
    m_stateLabel->setProperty("connected", open);
    Theme::repolish(m_connectButton);
    Theme::repolish(m_stateLabel);
    m_rateLabel->clear();
    m_rxBytes = 0;
}

void MainWindow::updateRxRate()
{
    if (!m_link->isOpen())
        return;

    m_rateLabel->setText(tr("接收 %1 KB/s").arg(m_rxBytes / 1024.0, 0, 'f', 1));
    m_rxBytes = 0;
}
