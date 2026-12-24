#include "ui/connection/modbuspanel.h"

#include <QComboBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QVBoxLayout>

#include "ui/connection/serialpanel.h"
#include "ui/helptext.h"

namespace {

QSpinBox *spin(QWidget *parent, int min, int max, int value, const QString &suffix = {})
{
    auto *box = new QSpinBox(parent);
    box->setRange(min, max);
    box->setValue(value);
    box->setSuffix(suffix);
    return box;
}

}  // namespace

ModbusPanel::ModbusPanel(QWidget *parent)
    : ConnectionPanel(parent)
    , m_source(new ModbusSource(this))
    , m_mode(new QComboBox(this))
    , m_transport(new QStackedWidget(this))
    , m_port(new QComboBox(this))
    , m_refresh(new QPushButton(tr("刷新"), this))
    , m_baud(new QComboBox(this))
    , m_parity(new QComboBox(this))
    , m_stopBits(new QComboBox(this))
    , m_host(new QLineEdit(QStringLiteral("192.168.1.10"), this))
    , m_tcpPort(spin(this, 1, 65535, 502))
    , m_slave(spin(this, 0, 255, 1))
    , m_base(new QComboBox(this))
    , m_interval(spin(this, 10, 3600000, 100, QStringLiteral(" ms")))
    , m_timeout(spin(this, 20, 60000, 500, QStringLiteral(" ms")))
    , m_pointsButton(new QPushButton(tr("编辑点表…"), this))
    , m_pointsLabel(new QLabel(this))
{
    m_mode->addItem(tr("RTU(串口)"), int(ModbusConfig::Mode::Rtu));
    m_mode->addItem(tr("TCP(网络)"), int(ModbusConfig::Mode::Tcp));

    m_port->setEditable(true);
    m_port->setInsertPolicy(QComboBox::NoInsert);
    m_port->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_baud->setEditable(true);
    m_baud->addItems({"115200", "57600", "38400", "19200", "9600", "4800", "2400"});
    m_baud->setCurrentText(QStringLiteral("9600"));
    m_parity->addItem(tr("无校验"), int(QSerialPort::NoParity));
    m_parity->addItem(tr("偶校验"), int(QSerialPort::EvenParity));
    m_parity->addItem(tr("奇校验"), int(QSerialPort::OddParity));
    m_parity->setToolTip(tr("Modbus 标准是偶校验(8E1)，很多设备出厂是无校验(8N1)，按设备手册选"));
    m_stopBits->addItem(tr("1 停止位"), int(QSerialPort::OneStop));
    m_stopBits->addItem(tr("2 停止位"), int(QSerialPort::TwoStop));
    SerialPanel::fillPorts(m_port, {});
    connect(m_refresh, &QPushButton::clicked, this, [this] { SerialPanel::fillPorts(m_port, SerialPanel::portOf(m_port)); });

    auto *rtu = new QWidget(m_transport);
    auto *rtuLayout = new QHBoxLayout(rtu);
    rtuLayout->setContentsMargins(0, 0, 0, 0);
    rtuLayout->addWidget(m_port);
    rtuLayout->addWidget(m_refresh);
    rtuLayout->addWidget(m_baud);
    rtuLayout->addWidget(m_parity);
    rtuLayout->addWidget(m_stopBits);
    rtuLayout->addStretch(1);
    auto *tcp = new QWidget(m_transport);
    auto *tcpLayout = new QHBoxLayout(tcp);
    tcpLayout->setContentsMargins(0, 0, 0, 0);
    tcpLayout->addWidget(new QLabel(tr("地址"), tcp));
    m_host->setMinimumWidth(160);
    tcpLayout->addWidget(m_host);
    tcpLayout->addWidget(new QLabel(tr("端口"), tcp));
    tcpLayout->addWidget(m_tcpPort);
    tcpLayout->addStretch(1);
    m_transport->addWidget(rtu);
    m_transport->addWidget(tcp);

    m_slave->setToolTip(tr("设备的站号(从站地址)。TCP 里叫单元号，直连设备一般填 1，有的填 255"));
    m_interval->setToolTip(tr("每隔多久读一轮所有的点。同时也是示波器横轴每一点的间隔"));
    m_timeout->setToolTip(tr("一条请求等多久没应答算超时"));
    m_pointsButton->setToolTip(tr("要读哪些寄存器、线圈，每个点就是一个通道"));
    m_pointsLabel->setProperty("role", "note");
    connect(m_pointsButton, &QPushButton::clicked, this, &ModbusPanel::editPoints);
    connect(m_mode, &QComboBox::currentIndexChanged, this, &ModbusPanel::updateMode);

    auto *grid = new QGridLayout(this);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(8);
    auto *first = new QHBoxLayout;
    first->addWidget(m_mode);
    first->addWidget(m_transport, 1);
    grid->addLayout(first, 0, 0);
    auto *second = new QHBoxLayout;
    second->addWidget(new QLabel(tr("站号"), this));
    second->addWidget(m_slave);
    second->addSpacing(8);
    second->addWidget(new QLabel(tr("轮询间隔"), this));
    second->addWidget(m_interval);
    second->addSpacing(8);
    second->addWidget(new QLabel(tr("超时"), this));
    second->addWidget(m_timeout);
    second->addStretch(1);
    grid->addLayout(second, 1, 0);
    m_base->setObjectName("modbusAddressBase");
    m_base->addItem(tr("零基寻址（0-based）"));
    m_base->addItem(tr("一基寻址（1-based）"));
    m_base->setToolTip(tr("零基寻址从 0 开始，与 Modbus 报文地址一致。\n一基寻址从 1 开始，显示地址等于报文地址加 1。\n仅影响普通十进制读写地址。测点名、完整区号地址、0x 协议地址和 RAW 不变。"));
    connect(m_base, &QComboBox::currentIndexChanged, this, [this](int base) {
        // 寻址方式不影响 brief()，无需刷新所有连接面板和工作台。
        updatePointsLabel();
        emit addressBaseChanged(1 - base, base);
    });
    m_presetBox = new QComboBox(this);
    m_presetBox->setObjectName(QStringLiteral("modbusPointPreset"));
    m_presetBox->setToolTip(tr("切换或管理点表"));
    connect(m_presetBox, &QComboBox::activated, this, [this](int index) {
        const int action = m_presetBox->itemData(index).toInt();
        if (action >= 0) {
            selectPreset(action);
            return;
        }
        syncPresetBox();
        runPresetAction(action);
    });

    auto *third = new QHBoxLayout;
    third->addWidget(new QLabel(tr("寻址方式"), this));
    third->addWidget(m_base);
    third->addSpacing(8);
    third->addWidget(m_presetBox);
    third->addWidget(m_pointsButton);
    third->addStretch(1);
    grid->addLayout(third, 2, 0);
    m_pointsLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    grid->addWidget(m_pointsLabel, 3, 0);
    auto *baseNote = new QLabel(tr("切换时自动换算测点和 Modbus 预设指令中的固定地址。流程和文本命令中的十进制地址按当前基准执行，请核对后再运行。"), this);
    baseNote->setWordWrap(true);
    baseNote->setProperty("role", "note");
    grid->addWidget(baseNote, 4, 0);

    // 默认给一个点，打开就能看到怎么填
    Modbus::Point example;
    example.generatedName = true;
    example.name = example.displayName(0);
    m_points = {example};
    m_presets = {{tr("默认点表"), m_points}};
    m_activePreset = 0;
    syncPresetBox();
    updateMode();
    updatePointsLabel();
}

DataSource *ModbusPanel::source() const
{
    return m_source;
}

void ModbusPanel::setAddressBase(int base)
{
    m_base->setCurrentIndex(base == 1 ? 1 : 0);
}

int ModbusPanel::addressBase() const
{
    return m_base->currentIndex();
}

ModbusConfig ModbusPanel::config() const
{
    ModbusConfig config;
    config.mode = ModbusConfig::Mode(m_mode->currentData().toInt());
    config.addressBase = addressBase();
    config.port = SerialPanel::portOf(m_port);
    config.baudRate = m_baud->currentText().toInt();
    config.serial.parity = QSerialPort::Parity(m_parity->currentData().toInt());
    config.serial.stopBits = QSerialPort::StopBits(m_stopBits->currentData().toInt());
    config.host = m_host->text().trimmed();
    config.tcpPort = quint16(m_tcpPort->value());
    config.slave = quint8(m_slave->value());
    config.intervalMs = m_interval->value();
    config.timeoutMs = m_timeout->value();
    config.points = m_points;
    return config;
}

bool ModbusPanel::open(QString *error)
{
    const ModbusConfig current = config();
    if (current.mode == ModbusConfig::Mode::Rtu && current.baudRate <= 0) {
        *error = tr("波特率无效");
        return false;
    }
    if (current.mode == ModbusConfig::Mode::Tcp && current.host.isEmpty()) {
        *error = tr("请填设备地址");
        return false;
    }
    return m_source->open(current, error);
}

void ModbusPanel::setConnected(bool)
{
    // 已连接时允许在卡片内调整参数，点击「重新连接」后再应用
}

void ModbusPanel::syncPresetBox()
{
    if (!m_presetBox)
        return;
    const QSignalBlocker blocker(m_presetBox);
    m_presetBox->clear();
    for (int i = 0; i < m_presets.size(); ++i)
        m_presetBox->addItem(m_presets.at(i).name, i);
    m_presetBox->insertSeparator(m_presetBox->count());
    m_presetBox->addItem(tr("＋ 新建点表…"), -1);
    m_presetBox->addItem(tr("复制当前点表…"), -2);
    m_presetBox->addItem(tr("重命名…"), -3);
    const int deleteIdx = m_presetBox->count();
    m_presetBox->addItem(tr("删除当前点表"), -4);
    if (auto *model = qobject_cast<QStandardItemModel *>(m_presetBox->model())) {
        if (auto *item = model->item(deleteIdx))
            item->setEnabled(m_presets.size() > 1);
    }
    if (m_activePreset >= 0 && m_activePreset < m_presets.size())
        m_presetBox->setCurrentIndex(m_activePreset);
    emit presetsChanged();
}

void ModbusPanel::runPresetAction(int action)
{
    if (action == -1) {
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("新建点表"), tr("点表名称："), QLineEdit::Normal,
                                                   tr("点表 %1").arg(m_presets.size() + 1), &ok).trimmed();
        if (!ok || name.isEmpty())
            return;
        Modbus::Point example;
        example.generatedName = true;
        example.name = example.displayName(addressBase());
        addPreset(name, {example});
    } else if (action == -2) {
        const QString currentName = (m_activePreset >= 0 && m_activePreset < m_presets.size())
            ? m_presets.at(m_activePreset).name : tr("默认点表");
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("复制点表"), tr("新点表名称："), QLineEdit::Normal,
                                                   tr("%1 副本").arg(currentName), &ok).trimmed();
        if (!ok || name.isEmpty())
            return;
        addPreset(name, m_points);
    } else if (action == -3) {
        if (m_activePreset < 0 || m_activePreset >= m_presets.size())
            return;
        bool ok = false;
        const QString name = QInputDialog::getText(this, tr("重命名点表"), tr("点表名称："), QLineEdit::Normal,
                                                   m_presets.at(m_activePreset).name, &ok).trimmed();
        if (ok && !name.isEmpty())
            renamePreset(m_activePreset, name);
    } else if (action == -4) {
        removePreset(m_activePreset);
    }
}

QStringList ModbusPanel::presetNames() const
{
    QStringList names;
    for (const PointPreset &preset : m_presets)
        names.append(preset.name);
    return names;
}

void ModbusPanel::selectPreset(int index)
{
    if (index < 0 || index >= m_presets.size())
        return;
    if (m_activePreset == index && m_points.size() == m_presets.at(index).points.size())
        return;
    m_activePreset = index;
    syncPresetBox();
    setPoints(m_presets.at(index).points);
}

void ModbusPanel::addPreset(const QString &name, const QList<Modbus::Point> &points)
{
    const QString trimmed = name.trimmed();
    if (trimmed.isEmpty())
        return;
    m_presets.append(PointPreset{trimmed, points});
    m_activePreset = m_presets.size() - 1;
    syncPresetBox();
    setPoints(points);
}

void ModbusPanel::renamePreset(int index, const QString &name)
{
    const QString trimmed = name.trimmed();
    if (index < 0 || index >= m_presets.size() || trimmed.isEmpty())
        return;
    m_presets[index].name = trimmed;
    syncPresetBox();
}

void ModbusPanel::removePreset(int index)
{
    if (m_presets.size() <= 1 || index < 0 || index >= m_presets.size())
        return;
    m_presets.removeAt(index);
    m_activePreset = qBound(0, index, m_presets.size() - 1);
    syncPresetBox();
    setPoints(m_presets.at(m_activePreset).points);
}

QJsonObject ModbusPanel::saveSettings() const
{
    QJsonObject json = config().toJson();
    QJsonArray presets;
    for (int i = 0; i < m_presets.size(); ++i) {
        const QList<Modbus::Point> &pts = (i == m_activePreset) ? m_points : m_presets.at(i).points;
        presets.append(QJsonObject{
            {"name", m_presets.at(i).name},
            {"points", Modbus::pointsToJson(pts)},
        });
    }
    json.insert(QStringLiteral("pointPresets"), presets);
    json.insert(QStringLiteral("activePointPreset"), m_activePreset);
    return json;
}

void ModbusPanel::loadSettings(const QJsonObject &settings)
{
    const ModbusConfig loaded = ModbusConfig::fromJson(settings);
    {
        const QSignalBlocker blocker(m_base); // 加载布局时指令已使用保存时的基准
        m_base->setCurrentIndex(loaded.addressBase);
    }
    m_mode->setCurrentIndex(loaded.mode == ModbusConfig::Mode::Tcp ? 1 : 0);
    const int port = m_port->findData(loaded.port);
    if (port >= 0)
        m_port->setCurrentIndex(port);
    else if (!loaded.port.isEmpty())
        m_port->setEditText(loaded.port);
    m_baud->setCurrentText(QString::number(loaded.baudRate));
    m_parity->setCurrentIndex(qMax(0, m_parity->findData(int(loaded.serial.parity))));
    m_stopBits->setCurrentIndex(qMax(0, m_stopBits->findData(int(loaded.serial.stopBits))));
    m_host->setText(loaded.host);
    m_tcpPort->setValue(loaded.tcpPort);
    m_slave->setValue(loaded.slave);
    m_interval->setValue(loaded.intervalMs);
    m_timeout->setValue(loaded.timeoutMs);

    m_presets.clear();
    const QJsonArray presets = settings.value(QStringLiteral("pointPresets")).toArray();
    for (const QJsonValue &entry : presets) {
        const QJsonObject obj = entry.toObject();
        const QString name = obj.value(QStringLiteral("name")).toString().trimmed();
        const QList<Modbus::Point> pts = Modbus::pointsFromJson(obj.value(QStringLiteral("points")).toArray());
        if (!name.isEmpty() && !pts.isEmpty())
            m_presets.append(PointPreset{name, pts});
    }
    if (m_presets.isEmpty()) {
        QList<Modbus::Point> fallback = loaded.points;
        if (fallback.isEmpty())
            fallback = m_points;
        m_presets.append(PointPreset{tr("默认点表"), fallback});
        m_activePreset = 0;
    } else {
        m_activePreset = qBound(0, settings.value(QStringLiteral("activePointPreset")).toInt(0), m_presets.size() - 1);
    }
    m_points = m_presets.at(m_activePreset).points;
    syncPresetBox();
    updatePointsLabel();
}

QString ModbusPanel::brief() const
{
    const ModbusConfig current = config();
    const QString where = current.mode == ModbusConfig::Mode::Tcp
                              ? QStringLiteral("TCP %1:%2").arg(current.host).arg(current.tcpPort)
                              : QStringLiteral("RTU %1 · %2").arg(current.port.isEmpty() ? tr("没选端口") : current.port)
                                    .arg(current.baudRate);
    return tr("%1 · 站 %2").arg(where).arg(current.slave);
}

void ModbusPanel::updateMode()
{
    const bool tcp = ModbusConfig::Mode(m_mode->currentData().toInt()) == ModbusConfig::Mode::Tcp;
    m_transport->setCurrentIndex(tcp ? 1 : 0);
    // 两页宽度不同：只按当前这页算大小
    for (int i = 0; i < m_transport->count(); ++i) {
        const QSizePolicy::Policy policy = i == m_transport->currentIndex() ? QSizePolicy::Preferred : QSizePolicy::Ignored;
        m_transport->widget(i)->setSizePolicy(policy, policy);
    }
    m_transport->adjustSize();
    adjustSize();
    emit summaryChanged();
}

void ModbusPanel::updatePointsLabel()
{
    QStringList names;
    for (const Modbus::Point &point : std::as_const(m_points))
        names << point.displayName(addressBase());
    const QString list = names.size() > 4 ? names.mid(0, 4).join(tr("、")) + tr("……") : names.join(tr("、"));
    m_pointsLabel->setText(tr("%1 个点：%2").arg(m_points.size()).arg(list));
    m_pointsLabel->setToolTip(names.join(QLatin1Char('\n')));
}

QString ModbusPanel::channelLayout() const
{
    return QString::fromUtf8(QJsonDocument(Modbus::pointsToJson(m_points)).toJson(QJsonDocument::Compact));
}

QStringList ModbusPanel::generatedNames() const
{
    QStringList names;
    for (const auto &point : m_points)
        names << (point.generatedName || point.name.isEmpty() ? point.displayName(addressBase()) : QString());
    return names;
}

QHash<QString, QString> ModbusPanel::addressLabels() const
{
    QHash<QString, QString> labels;
    for (const auto &point : m_points)
        labels.insert(Modbus::modscanName(point.function, point.address), QString::number(point.address + addressBase()));
    return labels;
}

QStringList ModbusPanel::channelAddresses() const
{
    QStringList addresses;
    for (const Modbus::Point &point : m_points)
        addresses.append(Modbus::modscanName(point.function, point.address));
    return addresses;
}
