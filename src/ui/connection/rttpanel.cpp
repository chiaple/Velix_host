#include "ui/connection/rttpanel.h"

#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>

RttPanel::RttPanel(QWidget *parent)
    : ConnectionPanel(parent)
    , m_source(new RttSource(this))
    , m_device(new QLineEdit(this))
    , m_interface(new QComboBox(this))
    , m_speed(new QSpinBox(this))
    , m_upBuffer(new QSpinBox(this))
    , m_controlBlock(new QLineEdit(this))
    , m_serial(new QLineEdit(this))
    , m_library(new QLabel(this))
    , m_chooseLibrary(new QPushButton(tr("选择…"), this))
    , m_autoLibrary(new QPushButton(tr("自动查找"), this))
{
    m_device->setPlaceholderText(tr("例如 STM32F407VG"));
    m_device->setToolTip(tr("芯片型号，写法与 J-Link 芯片列表一致(即 J-Flash、Ozone 中选择的型号)。\n"
                            "不确定具体型号时可填写内核：Cortex-M0 / Cortex-M3 / Cortex-M4 / Cortex-M7"));
    m_device->setMinimumWidth(170);
    m_interface->addItem(QStringLiteral("SWD"), true);
    m_interface->addItem(QStringLiteral("JTAG"), false);
    m_speed->setRange(5, 100000);
    m_speed->setValue(4000);
    m_speed->setSuffix(QStringLiteral(" kHz"));
    m_speed->setToolTip(tr("调试口速度。线长、连不稳时调低(1000 kHz)"));
    m_upBuffer->setRange(0, 31);
    m_upBuffer->setToolTip(tr("读芯片的第几个 RTT 上行缓冲区。SEGGER_RTT_printf / Write(0, …) 写的是 0"));
    m_controlBlock->setPlaceholderText(tr("自动搜索"));
    m_controlBlock->setToolTip(tr("RTT 控制块地址：map 文件中 _SEGGER_RTT 所在行，例如 0x20000400。\n"
                                  "留空则由 J-Link 在内存中自动搜索；内存较大或搜索不到时再填写"));
    m_controlBlock->setMaximumWidth(130);
    m_serial->setPlaceholderText(tr("默认"));
    m_serial->setToolTip(tr("电脑连接多个 J-Link 时，填写要使用的序列号(可在 J-Link 背面或 J-Link Commander 中查看)"));
    m_serial->setMaximumWidth(110);
    m_library->setProperty("role", "note");
    m_library->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_chooseLibrary->setToolTip(tr("手动指定 J-Link 库：Windows 是 JLink_x64.dll，macOS 是 libjlinkarm.dylib，"
                                   "在 SEGGER 的安装文件夹里"));
    m_autoLibrary->setToolTip(tr("无需手动选择，将在常见安装位置自动查找最新版本"));

    connect(m_chooseLibrary, &QPushButton::clicked, this, [this] {
#if defined(Q_OS_WIN)
        const QString filter = tr("J-Link 库 (JLink_x64.dll JLinkARM.dll);;所有文件 (*)");
        const QString start = QStringLiteral("C:/Program Files/SEGGER");
#elif defined(Q_OS_MACOS)
        const QString filter = tr("J-Link 库 (libjlinkarm*.dylib);;所有文件 (*)");
        const QString start = QStringLiteral("/Applications/SEGGER");
#else
        const QString filter = tr("J-Link 库 (libjlinkarm*.so*);;所有文件 (*)");
        const QString start = QStringLiteral("/opt/SEGGER");
#endif
        const QString path = QFileDialog::getOpenFileName(this, tr("选择 J-Link 库"),
                                                          m_libraryPath.isEmpty() ? start : m_libraryPath, filter);
        if (!path.isEmpty()) {
            m_libraryPath = path;
            updateLibraryLabel();
        }
    });
    connect(m_autoLibrary, &QPushButton::clicked, this, [this] {
        m_libraryPath.clear();
        updateLibraryLabel();
    });

    m_library->setWordWrap(true);
    auto *first = new QHBoxLayout;
    first->setSpacing(8);
    first->addWidget(new QLabel(tr("芯片"), this));
    first->addWidget(m_device, 1);
    first->addWidget(m_interface);
    first->addWidget(m_speed);
    auto *second = new QHBoxLayout;
    second->setSpacing(8);
    second->addWidget(new QLabel(tr("缓冲区"), this));
    second->addWidget(m_upBuffer);
    second->addSpacing(8);
    second->addWidget(new QLabel(tr("控制块"), this));
    second->addWidget(m_controlBlock);
    second->addSpacing(8);
    second->addWidget(new QLabel(tr("J-Link 序列号"), this));
    second->addWidget(m_serial);
    second->addStretch(1);
    auto *third = new QHBoxLayout;
    third->setSpacing(8);
    third->addWidget(m_library, 1);
    third->addWidget(m_autoLibrary);
    third->addWidget(m_chooseLibrary);
    auto *grid = new QGridLayout(this);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setVerticalSpacing(8);
    grid->addLayout(first, 0, 0);
    grid->addLayout(second, 1, 0);
    grid->addLayout(third, 2, 0);

    updateLibraryLabel();
}

DataSource *RttPanel::source() const
{
    return m_source;
}

RttConfig RttPanel::config() const
{
    RttConfig config;
    config.libraryPath = m_libraryPath;
    config.device = m_device->text().trimmed();
    config.swd = m_interface->currentData().toBool();
    config.speedKHz = m_speed->value();
    config.serialNumber = m_serial->text().trimmed();
    config.controlBlock = m_controlBlock->text().trimmed();
    config.upBuffer = m_upBuffer->value();
    config.downBuffer = m_upBuffer->value();  // 一般上下行用同一个编号
    return config;
}

bool RttPanel::open(QString *error)
{
    const RttConfig current = config();
    if (current.device.isEmpty()) {
        *error = tr("请先填写芯片型号(不确定时可填写内核，例如 Cortex-M4)");
        return false;
    }
    m_source->open(current);
    return true;
}

void RttPanel::setConnected(bool connected)
{
    for (QWidget *widget : std::initializer_list<QWidget *>{m_device, m_interface, m_speed, m_upBuffer, m_controlBlock,
                                                            m_serial, m_chooseLibrary, m_autoLibrary})
        widget->setEnabled(!connected);
}

QJsonObject RttPanel::saveSettings() const
{
    return config().toJson();
}

void RttPanel::loadSettings(const QJsonObject &settings)
{
    const RttConfig loaded = RttConfig::fromJson(settings);
    m_libraryPath = loaded.libraryPath;
    m_device->setText(loaded.device);
    m_interface->setCurrentIndex(loaded.swd ? 0 : 1);
    m_speed->setValue(loaded.speedKHz);
    m_serial->setText(loaded.serialNumber);
    m_controlBlock->setText(loaded.controlBlock);
    m_upBuffer->setValue(loaded.upBuffer);
    updateLibraryLabel();
}

QString RttPanel::brief() const
{
    const QString device = m_device->text().trimmed();
    return tr("%1 · %2 %3 kHz")
        .arg(device.isEmpty() ? tr("没填芯片") : device, m_interface->currentText())
        .arg(m_speed->value());
}

void RttPanel::updateLibraryLabel()
{
    if (!m_libraryPath.isEmpty()) {
        const bool exists = QFileInfo::exists(m_libraryPath);
        m_library->setText(exists ? tr("J-Link 库：%1(手动选的)").arg(QDir::toNativeSeparators(m_libraryPath))
                                  : tr("J-Link 库：%1 不存在了，重新选或者点「自动找」").arg(QDir::toNativeSeparators(m_libraryPath)));
        m_autoLibrary->setVisible(true);
        return;
    }
    const QString found = JLinkRttBackend::findLibrary();
    m_library->setText(found.isEmpty()
                           ? tr("没找到 J-Link 库：先装 SEGGER「J-Link Software and Documentation Pack」，或者点「选择…」")
                           : tr("J-Link 库：%1(自动找到的)").arg(QDir::toNativeSeparators(found)));
    m_autoLibrary->setVisible(false);
}
