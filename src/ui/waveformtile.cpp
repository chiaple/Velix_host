#include "ui/waveformtile.h"
#include "ui/plotexport.h"
#include <QSaveFile>
#include <QFileInfo>

#include <QAction>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QEnterEvent>
#include <QEvent>
#include <QFormLayout>
#include <QMessageBox>
#include <QFileInfo>
#include <QFileDialog>
#include <QFile>
#include <QJsonArray>
#include <QLabel>
#include <QCursor>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QSignalBlocker>
#include <QSplitter>
#include <QPushButton>
#include <QToolButton>
#include <QHBoxLayout>

#include "data/channelstore.h"
#include "comm/recordingframes.h"
#include "data/csvimport.h"
#include "data/frameratemeter.h"
#include "data/timewindow.h"
#include "ui/plotstyle.h"
#include "ui/spectrumview.h"
#include "ui/harmonicpanel.h"
#include "ui/triggerdialog.h"
#include "ui/waveformview.h"
#include "ui/helptext.h"

namespace {

// 菜单里通道名前面的勾选框，用通道颜色画：勾上是实心色块加白色对勾，没勾是空心方框。
// Qt 的菜单项有图标时不画对勾，所以把勾选状态直接画进图标里
QIcon checkIcon(const QColor &color, bool checked, qreal devicePixelRatio)
{
    constexpr int kSize = 14;
    QPixmap pixmap(QSize(kSize, kSize) * devicePixelRatio);  // Retina 屏按 2 倍像素画，不会糊
    pixmap.setDevicePixelRatio(devicePixelRatio);
    pixmap.fill(Qt::transparent);

    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    const QRectF box(1.5, 1.5, kSize - 3, kSize - 3);
    if (checked) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(color);
        painter.drawRoundedRect(box, 3, 3);
        painter.setPen(QPen(Qt::white, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawPolyline(QPolygonF({{4.0, 7.2}, {6.2, 9.4}, {10.2, 4.8}}));
    } else {
        painter.setPen(QPen(color, 1.4));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(box, 3, 3);
    }
    return QIcon(pixmap);
}

} // namespace

WaveformTile::WaveformTile(const QString &title, ChannelStore *store, TimeWindow *window, FrameRateMeter *meter,
                           QWidget *parent)
    : Tile(title, parent)
    , m_store(store)
    , m_meter(meter)
    , m_view(new WaveformView(store, window, this))
    , m_spectrum(new SpectrumView(store, window, meter, this))
    , m_splitter(new QSplitter(Qt::Vertical, this))
    , m_spectrumAction(new QAction(tr("频域(FFT)"), this))
    , m_harmonicsAction(new QAction(tr("谐波表(THD)"), this))
    , m_cursorAction(new QAction(tr("时间游标 A / B"), this))
    , m_measureAction(new QAction(tr("自动测量"), this))
    , m_triggerAction(new QAction(tr("触发"), this))
    , m_window(window)
    , m_pointsAction(new QAction(tr("只画点(不连线)"), this))
    , m_channelMenu(new QMenu(this))
{
    m_bindButton = new QPushButton(tr("选择通道"), this);
    m_bindButton->setObjectName(QStringLiteral("bindChannels"));
    connect(m_bindButton, &QPushButton::clicked, this, &WaveformTile::titleDoubleClicked);
    connect(m_view, &WaveformView::shownChannelsChanged, this, &WaveformTile::updateBindingButton);
    connect(store, &ChannelStore::channelsChanged, this, &WaveformTile::updateBindingButton);
    // 菜单每次打开前现做：通道数量和名称随时会变
    connect(m_channelMenu, &QMenu::aboutToShow, this, &WaveformTile::rebuildChannelMenu);

    // 菜单默认点一下就关，选多个通道要反复打开很烦。装一个事件过滤器，
    // 在菜单处理鼠标松开之前截住它，自己切换勾选状态，菜单就不关了
    m_channelMenu->installEventFilter(this);

    // 鼠标没按键移动时，波形图默认收不到 mouseMoveEvent；打开 mouseTracking 才收得到。
    // 用事件过滤器在这里看一眼鼠标位置，决定名字要不要露出来(见 eventFilter)
    m_view->setMouseTracking(true);
    m_view->installEventFilter(this);

    m_channelMenu->setTitle(tr("通道"));

    m_decomposition = new HarmonicPanel(store, window, [this] { return m_view->visibleChannels(); },
                                      [this] { return m_spectrum->sampleRate(); }, this);
    m_decompositionAction = new QAction(tr("谐波分解与重构"), this);
    m_decompositionAction->setObjectName(QStringLiteral("harmonicDecompositionAction"));
    m_decompositionAction->setCheckable(true);
    m_decompositionAction->setToolTip(tr("沿用当前通道和时间窗口，勾选谐波查看分量及重构；采样率沿用频谱设置。"));
    connect(m_decompositionAction, &QAction::toggled, this, [this](bool on) {
        m_decomposition->setVisible(on);
        if (on) m_decomposition->refresh(true);
        updateAnalysisSizes();
    });

    // 频谱画哪些通道跟波形图一样：把"去问波形图"这件事写成 lambda 交给频谱图，
    // 频谱图不用知道波形图是谁，也不用另外记一份通道选择
    m_spectrum->setChannelFilter([this](int index) { return m_view->isChannelShown(index); });

    // QAction：菜单里的"一项"。设成可勾选，点一下勾上、再点一下取消，跟原来按下 / 弹起的开关按钮一样
    m_spectrumAction->setCheckable(true);
    connect(m_spectrumAction, &QAction::toggled, this, &WaveformTile::setSpectrumShown);

    // 「谐波表」：画在频谱图上，所以勾上时顺带打开频谱；关掉频谱时表也跟着没了(勾留着，再开频谱表还在)
    m_harmonicsAction->setCheckable(true);
    m_harmonicsAction->setToolTip(tr("频谱图右上角列出基波和 2 ~ 10 次谐波的幅值、占基波的百分比，以及总谐波失真 THD。\n"
                                     "基波默认取频谱里最高的峰，「设置…」里可以手动填"));
    connect(m_harmonicsAction, &QAction::toggled, this, [this](bool on) {
        m_spectrum->setHarmonicsShown(on);
        if (on)
            m_spectrumAction->setChecked(true);
    });

    // 预留实际关闭按钮的位置，触发标记不与悬浮按钮争抢点击。
    revealCloseInCorner();
    m_view->setCloseControl(findChild<QWidget *>(QStringLiteral("closeButton"), Qt::FindDirectChildrenOnly));
    m_view->setInfoVisible(false);

    // 「只画点」：每个采样点画一个圆点，不画连线。看数据是不是断续的、采样点落在哪
    m_pointsAction->setCheckable(true);
    m_pointsAction->setToolTip(tr("每个采样点画一个圆点，不画两点之间的连线"));
    connect(m_pointsAction, &QAction::toggled, m_view, &WaveformView::setPointsOnly);

    // 「测量游标」：游标记在共用的 TimeWindow 里，所有波形图共用一对。
    // 在哪个图上打开 / 关掉，别的图的勾选也跟着变：TimeWindow 一变就把勾同步过来。
    // QSignalBlocker 在同步时暂时不让 toggled 发出去，免得"同步勾选 → toggled → 又去设 TimeWindow"绕圈
    m_cursorAction->setCheckable(true);
    m_cursorAction->setToolTip(tr("两条竖线测量两处的值及差值。拖动竖线可移动，单击示波器后可用 ← / → 逐帧移动"));
    connect(m_cursorAction, &QAction::toggled, window, &TimeWindow::setCursorsShown);
    connect(window, &TimeWindow::changed, this, [this, window] {
        const QSignalBlocker blocker(m_cursorAction);
        m_cursorAction->setChecked(window->cursorsShown());
    });
    m_cursorAction->setChecked(window->cursorsShown());

    // 「自动测量」：右下角列出每个通道的峰峰值、最大、最小、平均、有效值、频率、占空比。每个图各开各的
    m_measureAction->setCheckable(true);
    m_measureAction->setToolTip(tr("右下角列出每个通道的峰峰值、最大、最小、平均、有效值、频率、占空比。\n"
                                   "只统计当前横轴和纵轴范围内的采样；开游标时再限制到 A、B 之间"));
    connect(m_measureAction, &QAction::toggled, m_view, &WaveformView::setMeasureShown);

    // 「触发」：跟测量游标一样记在共用的 TimeWindow 里，在哪个图上开关，别的图的勾选都跟着变。
    // 第一次打开时还没选过触发通道：用这个图画的第一个通道，电平设在它的中间，多半直接就能定住
    m_triggerAction->setCheckable(true);
    m_triggerAction->setToolTip(tr("周期信号定住不滚动：信号穿过触发电平的那一刻固定画在同一个位置。\n"
                                   "打开后上下拖示波器右边的 T 改触发电平"));
    connect(m_triggerAction, &QAction::toggled, this, [this](bool on) {
        TimeWindow::Trigger trigger = m_window->trigger();
        if (on && (trigger.channel < 0 || trigger.channel >= m_store->count())) {
            const QList<int> shown = m_view->visibleChannels();
            trigger.channel = shown.isEmpty() ? 0 : shown.first();
            trigger.level = TriggerDialog::middleLevel(m_store, m_window, trigger.channel);
        }
        trigger.enabled = on;
        m_window->setTrigger(trigger);
    });
    connect(window, &TimeWindow::changed, this, [this] {
        const QSignalBlocker blocker(m_triggerAction);
        m_triggerAction->setChecked(m_window->trigger().enabled);
    });
    {
        // 只是把勾对上现在的状态，不是用户点的：不让 toggled 发出去(不然会把布局里存的触发设置改掉)
        const QSignalBlocker blocker(m_triggerAction);
        m_triggerAction->setChecked(window->trigger().enabled);
    }

    // 左上角的标签显示正在画的通道：选的通道变了、通道名字或数量变了，都重新取一次
    connect(m_view, &WaveformView::shownChannelsChanged, this, [this] { refreshTitle(); });
    connect(m_store, &ChannelStore::channelsChanged, this, [this] { refreshTitle(); });
    setTitleToolTip(tr("这个图画的通道。按住拖动，双击选通道，右键看更多操作"));
    refreshTitle();

    // QSplitter：几块控件排在一起，中间夹着可以拖的分隔条，拖它改各块的大小
    m_splitter->addWidget(m_view);
    m_splitter->addWidget(m_spectrum);
    m_splitter->addWidget(m_decomposition);
    m_decomposition->hide();
    m_splitter->setChildrenCollapsible(false);  // 拖到头也不会把某一块完全压没
    m_spectrum->hide();
    connect(m_splitter, &QSplitter::splitterMoved, this, [this] {
        const QList<int> sizes = m_splitter->sizes();
        if (sizes.size() >= 2 && m_spectrumAction->isChecked() && sizes[0] + sizes[1] > 0)
            m_spectrumShare = double(sizes[1]) / (sizes[0] + sizes[1]);
        if (sizes.size() == 3 && m_decompositionAction->isChecked() && sizes[0] + sizes[1] + sizes[2] > 0)
            m_decompositionShare = double(sizes[2]) / (sizes[0] + sizes[1] + sizes[2]);
    });

    enableSettings();
    setContent(m_splitter);
    titleSizeChanged(titleSize());  // 基类构造时调不到这个子类版本，这里补一次
    updateBindingButton();
}

void WaveformTile::updateBindingButton()
{
    if (!m_bindButton)
        return;
    // 只在手动选通道、又一个都没选时出来。"显示全部通道"时还没数据也不出来：数据一来全部通道自动显示，
    // 不用选(不然会挡住中间「等待数据…」的提示)
    m_bindButton->setVisible(!m_view->showsAllChannels() && m_view->visibleChannels().isEmpty());
    m_bindButton->adjustSize();
    m_bindButton->move((width() - m_bindButton->width()) / 2, (height() - m_bindButton->height()) / 2);
    m_bindButton->raise();
}

void WaveformTile::resizeEvent(QResizeEvent *event)
{
    Tile::resizeEvent(event);
    updateBindingButton();
}

QSize WaveformTile::minimumGridSize() const
{
    if (m_decompositionAction->isChecked()) return QSize(120, m_spectrumAction->isChecked() ? 125 : 95);
    return m_spectrumAction->isChecked() ? QSize(60, 50) : QSize(60, 30);
}

void WaveformTile::setSpectrumShown(bool shown)
{
    m_spectrum->setVisible(shown);
    updateAnalysisSizes();
}
void WaveformTile::updateAnalysisSizes()
{
    if (m_decompositionAction->isChecked()) {
        const int harmonic = qRound(1000 * m_decompositionShare);
        const int spectrum = m_spectrumAction->isChecked() ? qRound((1000 - harmonic) * m_spectrumShare) : 0;
        m_splitter->setSizes({1000 - harmonic - spectrum, spectrum, harmonic});
    } else {
        const int share = m_spectrumAction->isChecked() ? qRound(1000 * m_spectrumShare) : 0;
        m_splitter->setSizes({1000 - share, share, 0});
    }
    emit minimumGridSizeChanged();
}

// 设置对话框：频谱的采样率和纵轴刻度
void WaveformTile::openSettings()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("示波器设置"));

    auto *rate = new QDoubleSpinBox(&dialog);
    rate->setRange(0.0, 100e6);
    rate->setDecimals(2);
    rate->setSuffix(tr(" Hz"));
    // specialValueText：数值等于最小值(这里是 0)时不显示数字，显示这段文字，正好用来表示"自动"
    rate->setSpecialValueText(tr("自动(优先使用 1/Δt，否则使用实测帧率)"));
    rate->setValue(m_spectrum->manualSampleRate());
    rate->setMinimumWidth(220);

    const double measured = m_meter->rate();
    auto *rateHint = new QLabel(tr("每秒发送的帧数。例如每 0.8 ms 发送一帧即为 1250 Hz\n%1")
                                    .arg(measured > 0.0 ? tr("现在实测 %L1 帧/秒").arg(measured, 0, 'f', 1)
                                                        : tr("暂无数据，无法测量帧率")),
                                &dialog);
    rateHint->setProperty("role", "hint");
    HelpText::attach(rateHint);

    auto *scale = new QComboBox(&dialog);
    scale->addItem(tr("线性"), false);
    scale->addItem(tr("对数 (dB)"), true);
    scale->setToolTip(tr("线性刻度与原数据同单位；对数刻度按分贝 (dB) 显示"));
    scale->setCurrentIndex(m_spectrum->isDecibel() ? 1 : 0);

    auto *fundamental = new QDoubleSpinBox(&dialog);
    fundamental->setRange(0.0, 50e6);
    fundamental->setDecimals(3);
    fundamental->setSuffix(tr(" Hz"));
    fundamental->setSpecialValueText(tr("自动(取频谱主峰)"));
    fundamental->setValue(m_spectrum->fundamentalHz());
    fundamental->setToolTip(tr("谐波表按哪个频率当基波。某次谐波比基波还大时自动会认错，在这里填基波大概的频率"));

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("频谱采样率"), rate);
    form->addRow(QString(), rateHint);
    form->addRow(tr("频谱纵轴"), scale);
    form->addRow(tr("谐波基频"), fundamental);
    form->addRow(buttons);

    if (dialog.exec() != QDialog::Accepted)
        return;

    m_spectrum->setManualSampleRate(rate->value());
    m_spectrum->setDecibel(scale->currentData().toBool());
    m_spectrum->setFundamentalHz(fundamental->value());
}

bool WaveformTile::loadReference(const QString &path, qint64 anchor, QString *error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error)
            *error = file.errorString();
        return false;
    }
    CsvImport::Result result;
    if (path.endsWith(QLatin1String(".vxrec"), Qt::CaseInsensitive)) {
        file.close();
        RecordingFrames::Result recording;
        if (!RecordingFrames::decode(path, &recording, error))
            return false;
        result.channels = std::move(recording.channels);
        result.frames = std::move(recording.frames);
        result.intervalUs = recording.intervalUs;
    } else if (!CsvImport::read(&file, &result, error)) {
        return false;
    }
    if (result.frames.isEmpty() || result.channels.isEmpty()) {
        if (error)
            *error = tr("文件里没有数据");
        return false;
    }
    WaveformView::Reference reference;
    reference.fileName = QFileInfo(path).fileName();
    reference.intervalUs = result.intervalUs;
    reference.anchor = anchor;
    reference.data.resize(size_t(result.channels.size()));
    for (const ChannelMeta &meta : result.channels) {
        reference.names.append(meta.name);
        reference.units.append(meta.unit);
    }
    for (auto &column : reference.data)
        column.reserve(size_t(result.frames.size()));
    for (const QList<float> &frame : std::as_const(result.frames)) {
        for (int c = 0; c < result.channels.size(); ++c)
            reference.data[size_t(c)].push_back(c < frame.size() ? frame.at(c) : std::numeric_limits<float>::quiet_NaN());
    }
    m_view->setReference(std::move(reference));
    m_referencePath = path;
    return true;
}

void WaveformTile::rebuildChannelMenu()
{
    m_channelMenu->clear();

    m_channelMenu->addAction(tr("显示全部"), this, [this] { m_view->setShowAllChannels(true); });
    m_channelMenu->addAction(tr("全部不显示"), this, [this] {
        m_view->setShowAllChannels(false);
    });

    if (m_store->count() == 0) {
        m_channelMenu->addSeparator();
        m_channelMenu->addAction(tr("暂无通道"))->setEnabled(false);
        return;
    }

    m_channelMenu->addSeparator();
    const qreal dpr = devicePixelRatioF();
    auto addChannel = [this, dpr](int i) {
        const ChannelStore::Channel &channel = m_store->channel(i);
        const bool shown = m_view->isChannelShown(i);
        QAction *action = m_channelMenu->addAction(checkIcon(channel.color, shown, dpr), channel.name);
        action->setCheckable(true);
        action->setChecked(shown);

        const QColor color = channel.color;
        connect(action, &QAction::toggled, this, [this, i, action, color, dpr](bool checked) {
            m_view->setChannelShown(i, checked);
            action->setIcon(checkIcon(color, checked, dpr));  // 菜单不关，图标要跟着变
        });
    };
    // 跟侧边栏通道列表一样：先实际通道，再分隔开列 function(虚拟通道)
    for (int k = 0; k < m_store->actualChannelCount(); ++k)
        addChannel(m_store->actualChannelIndex(k));
    bool sectionAdded = false;
    for (int i = 0; i < m_store->count(); ++i) {
        if (!m_store->channel(i).virtualChannel)
            continue;
        if (!sectionAdded) {
            m_channelMenu->addSection(tr("function"));
            sectionAdded = true;
        }
        addChannel(i);
    }
}

// 保存：{"showAll": false, "channels": [0, 1, 2], "yAuto": false, "yMin": -2.5, "yMax": 2.5, "pointsOnly": false,
//        "measure": false,
//        "spectrum": {"shown": true, "share": 0.45, "sampleRate": 0, "db": false, "harmonics": false, "fundamentalHz": 0}}
QJsonObject WaveformTile::saveSettings() const
{
    QJsonArray channels;
    for (int index : m_view->shownChannels())
        channels.append(index);

    QJsonObject settings{{"showAll", m_view->showsAllChannels()},
                         {"channels", channels},
                         {"yAuto", m_view->isAutoY()},
                         {"pointsOnly", m_pointsAction->isChecked()},
                         {"measure", m_measureAction->isChecked()},
                         {"measureFields", QJsonArray::fromStringList(m_view->measurementFields())},
                         {"measurementPanels", m_view->measurementPanelSettings()}};
    if (!m_referencePath.isEmpty())
        settings.insert("reference", m_referencePath);
    if (!m_view->isAutoY()) {
        settings.insert("yMin", m_view->yMin());
        settings.insert("yMax", m_view->yMax());
    }
    settings.insert("spectrum", QJsonObject{
                                    {"shown", m_spectrumAction->isChecked()},
                                    {"share", m_spectrumShare},
                                    {"sampleRate", m_spectrum->manualSampleRate()},
                                    {"db", m_spectrum->isDecibel()},
                                    {"harmonics", m_harmonicsAction->isChecked()},
                                    {"fundamentalHz", m_spectrum->fundamentalHz()},
                                });
    auto decomposition = m_decomposition->saveSettings();
    decomposition.insert("shown", m_decompositionAction->isChecked());
    decomposition.insert("share", m_decompositionShare);
    settings.insert("decomposition", decomposition);
    return settings;
}

void WaveformTile::loadSettings(const QJsonObject &settings)
{
    m_view->setShowAllChannels(settings.value("showAll").toBool());
    const QJsonArray channels = settings.value("channels").toArray();
    for (const QJsonValue &value : channels)
        m_view->setChannelShown(value.toInt(), true);

    // 老版本存的布局没有 yAuto，默认就是自适应
    if (!settings.value("yAuto").toBool(true))
        m_view->setManualYRange(settings.value("yMin").toDouble(), settings.value("yMax").toDouble());

    // 老布局里的 "ySmooth"(每个控件的纵轴平滑)不再读：纵轴平滑改成「设置」里的总开关
    m_pointsAction->setChecked(settings.value("pointsOnly").toBool(false));  // 老布局没有：照旧画连线
    QStringList measureFields = WaveformView::defaultMeasurementFields();
    if (settings.value("measureFields").isArray()) {
        measureFields.clear();
        for (const auto &field : settings.value("measureFields").toArray()) measureFields.append(field.toString());
    }
    m_view->setMeasurementFields(measureFields); // 老布局默认显示全部测量项目。
    {
        const QSignalBlocker blocker(m_measureAction);
        m_measureAction->setChecked(settings.value("measure").toBool(false));
    }
    m_view->setMeasureShown(m_measureAction->isChecked());
    m_view->setMeasurementPanelSettings(settings.value("measurementPanels").toObject());
    // 参考波形：文件还在就重新读，第 0 帧放在第 0 帧(重启后帧号从头数)；文件没了就算了
    const QString reference = settings.value("reference").toString();
    if (!reference.isEmpty() && !loadReference(reference, 0, nullptr))
        m_referencePath.clear();

    // 老版本存的布局没有 spectrum：不显示频谱，采样率自动
    const QJsonObject spectrum = settings.value("spectrum").toObject();
    m_spectrumShare = qBound(0.15, spectrum.value("share").toDouble(m_spectrumShare), 0.85);
    m_spectrum->setManualSampleRate(spectrum.value("sampleRate").toDouble());
    m_spectrum->setDecibel(spectrum.value("db").toBool());
    m_spectrum->setFundamentalHz(spectrum.value("fundamentalHz").toDouble());
    m_spectrumAction->setChecked(spectrum.value("shown").toBool());  // 会发 toggled，显示出来
    // 老布局没有：不显示谐波表。放在「频域」后面读：勾上谐波表会顺带打开频谱
    m_harmonicsAction->setChecked(spectrum.value("harmonics").toBool());
    const auto decomposition = settings.value("decomposition").toObject();
    m_decompositionShare = qBound(0.2, decomposition.value("share").toDouble(0.55), 0.85);
    m_decomposition->loadSettings(decomposition);
    m_decompositionAction->setChecked(decomposition.value("shown").toBool());
}

// 事件过滤器：被"过滤"的对象(这里是菜单)收到的每个事件，都先交给这个函数看一眼。
// 返回 true 表示"我处理了，不用再给菜单"，返回 false 表示照常交给菜单
// 右键菜单上半截：「通道」子菜单、「频域」「只画点」「测量游标」「自动测量」「触发」几个开关、「触发设置…」「纵轴自动缩放」。
// 下面的「设置… / 改名… / 关闭」由基类 Tile 接上
void WaveformTile::fillContextMenu(QMenu *menu)
{
    menu->addMenu(m_channelMenu);  // 通道菜单还是原来那个，勾选时不关菜单的事件过滤器照样起作用

    // 频域相关的都放进一个子菜单：频谱、谐波表、谐波分解。频率随时间怎么变、系统的频响
    // 是单独的控件，在最后用一行灰字指过去，免得到处找
    QMenu *frequency = menu->addMenu(tr("频域分析"));
    frequency->setToolTipsVisible(true);
    frequency->addAction(m_spectrumAction);
    frequency->addAction(m_harmonicsAction);
    frequency->addAction(m_decompositionAction);
    frequency->addSeparator();
    frequency->addAction(tr("看频率随时间变化：「频谱瀑布图」控件"))->setEnabled(false);
    frequency->addAction(tr("看系统频响：「传递函数 / 伯德图」控件"))->setEnabled(false);

    // 测量相关的放进一个子菜单：游标、自动测量和它的项目
    QMenu *measurement = menu->addMenu(tr("测量"));
    measurement->setToolTipsVisible(true);
    measurement->addAction(m_cursorAction);
    auto *yCursors = measurement->addAction(tr("纵轴游标 A / B"));
    yCursors->setCheckable(true);
    yCursors->setChecked(m_view->yCursorsShown());
    yCursors->setToolTip(tr("拖动水平线测量纵轴差值，↑ / ↓ 微调，按住 Shift 移动 10 像素"));
    connect(yCursors, &QAction::toggled, m_view, &WaveformView::setYCursorsShown);
    measurement->addAction(m_measureAction);
    auto *measureMenu = measurement->addMenu(tr("测量项目"));
    measureMenu->setObjectName(QStringLiteral("measurementMenu"));
    measureMenu->installEventFilter(this); // 可以连续勾选，不必每次重新打开右键菜单。
    for (const auto &key : WaveformView::measurementFieldKeys()) {
        auto *action = measureMenu->addAction(WaveformView::measurementFieldLabel(key));
        action->setData(key);
        if (key == QLatin1String("integral") || key == QLatin1String("absoluteIntegral"))
            action->setToolTip(tr("梯形积分，不跨越不可见采样的缺口。设置 Δt 后按秒积分，否则按帧积分。"));
        action->setCheckable(true);
        action->setChecked(m_view->measurementFields().contains(key));
        connect(action, &QAction::toggled, this, [this, key](bool checked) {
            auto fields = m_view->measurementFields();
            if (checked) fields.append(key); else fields.removeAll(key);
            m_view->setMeasurementFields(fields);
            m_measureAction->setChecked(!m_view->measurementFields().isEmpty());
        });
    }
    measurement->addAction(tr("重置测量框位置"), this, [this] { m_view->setMeasurementPanelSettings({}); });

    menu->addAction(m_triggerAction);
    menu->addAction(tr("触发设置…"), this, [this] {
        const QList<int> shown = m_view->visibleChannels();
        TriggerDialog::edit(this, m_store, m_window, shown.isEmpty() ? -1 : shown.first());
    });
    menu->addSeparator();
    menu->addAction(m_pointsAction);
    // 拖过纵轴(手动范围)时才能点；双击波形也一样恢复
    QAction *automatic = menu->addAction(tr("纵轴自动缩放"), m_view, &WaveformView::setAutoY);
    automatic->setToolTip(tr("恢复纵轴自动缩放，保留当前时间范围。双击波形也行"));
    automatic->setEnabled(!m_view->isAutoY());
    // 参考波形：以前存的 CSV 当虚线叠上来对比
    QMenu *reference = menu->addMenu(tr("参考波形"));
    reference->addAction(tr("加载 CSV…"), this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("加载参考波形"), QString(), tr("CSV 文件 (*.csv)"));
        if (path.isEmpty())
            return;
        QString error;
        if (!loadReference(path, m_view->timeWindow()->currentRange().firstFrameNumber, &error))
            QMessageBox::warning(this, tr("参考波形"), tr("读不了：%1").arg(error));
    })->setToolTip(tr("以前导出或录制时存的 CSV 当虚线叠在现在的波形上，第一帧放在画面最左边"));
    reference->addAction(tr("加载录制…"), this, [this] {
        const QString path = QFileDialog::getOpenFileName(this, tr("加载参考波形"), QString(), tr("Velix 录制 (*.vxrec)"));
        if (path.isEmpty())
            return;
        QString error;
        if (!loadReference(path, m_view->timeWindow()->currentRange().firstFrameNumber, &error))
            QMessageBox::warning(this, tr("参考波形"), tr("读不了：%1").arg(error));
    })->setToolTip(tr("录制文件(.vxrec)可直接用作参考：按录制时的协议重新解析，无需先回放并导出 CSV"));
    const bool hasReference = !m_view->reference().isEmpty();
    reference->addAction(tr("对齐到画面左边"), m_view, &WaveformView::alignReferenceToView)->setEnabled(hasReference);
    reference->addAction(tr("移除"), this, [this] {
        m_view->clearReference();
        m_referencePath.clear();
    })->setEnabled(hasReference);
    auto *exports = menu->addMenu(tr("导出"));
    exports->setObjectName(QStringLiteral("plotExportMenu"));
    for (const auto &format : {QStringLiteral("png"), QStringLiteral("svg")}) {
        exports->addAction(tr("示波器图片 %1…").arg(format.toUpper()), this, [this, format] {
            PlotExport::chooseImage(m_view, tr("导出示波器图片"), format);
        });
        exports->addAction(tr("频谱 %1…").arg(format.toUpper()), this, [this, format] {
            PlotExport::chooseImage(m_spectrum, tr("导出频谱"), format);
        })->setEnabled(m_spectrum->isVisible());
    }
    exports->addSeparator();
    const auto report = m_view->measurementReport();
    for (const auto &format : {QStringLiteral("csv"), QStringLiteral("pdf")}) {
        auto *action = exports->addAction(format == "csv" ? tr("测量结果 CSV…") : tr("测量报告 PDF…"), this, [this, report, format] {
            QString path = QFileDialog::getSaveFileName(this, tr("导出测量报告"), {}, format.toUpper() + " (*." + format + ")");
            if (path.isEmpty()) return;
            if (QFileInfo(path).suffix().isEmpty()) path += '.' + format;
            PlotExport::run(this, [report, format, path] {
                QString error;
                if (format == "pdf") PlotExport::savePdf(PlotExport::measurementHtml(report), path, &error);
                else {
                    QSaveFile file(path);
                    const auto bytes = PlotExport::measurementCsv(report);
                    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) error = file.errorString();
                }
                return error;
            });
        });
        action->setEnabled(!report.isEmpty());
        action->setToolTip(tr("先开启自动测量，导出最近一次完整结果及其帧范围、纵轴和单位"));
    }
}

QPoint WaveformTile::titlePosition(const QSize &) const
{
    // 内容区从 (8, 8) 开始，波形图在内容区最上面；绘图区再往右留出纵轴刻度数字空间
    return {8 + PlotStyle::kMarginLeft + 54, 8 + PlotStyle::kMarginTop + 6};
}

QString WaveformTile::titleText() const
{
    const QList<int> channels = m_view->visibleChannels();
    if (channels.isEmpty())
        return tr("待绑定");

    // 每个通道：通道颜色的小方块 + 名字。最多列 4 个，再多标签太长，压住波形
    constexpr int kMaxListed = 4;
    QStringList parts;
    for (int i = 0; i < channels.size() && i < kMaxListed; ++i) {
        const int index = channels[i];
        if (index >= m_store->count()) {  // 选了但还没收到这个通道的数据
            parts << QStringLiteral("CH%1").arg(index);
            continue;
        }
        const ChannelStore::Channel &channel = m_store->channel(index);
        parts << QStringLiteral("<span style=\"color:%1\">■</span>&nbsp;%2")
                     .arg(channel.color.name(), channel.name.toHtmlEscaped());  // 名字里有 < & 要转义，不然被当成 HTML
    }
    QString text = parts.join(QStringLiteral("&nbsp;&nbsp;&nbsp;"));
    if (channels.size() > kMaxListed)
        text += tr("&nbsp;&nbsp;…共 %1 个").arg(channels.size());
    return text;
}

QString WaveformTile::channelSummary() const
{
    if (m_view->showsAllChannels())
        return tr("显示全部通道");
    const QList<int> channels = m_view->shownChannels();
    if (channels.isEmpty())
        return tr("尚未选择通道");
    constexpr int kMaxListed = 3;  // 菜单项不要太长
    QStringList names;
    for (int i = 0; i < channels.size() && i < kMaxListed; ++i) {
        const int index = channels[i];
        names << (index < m_store->count() ? m_store->channel(index).name : QStringLiteral("CH%1").arg(index));
    }
    QString text = names.join(tr("、"));
    if (channels.size() > kMaxListed)
        text += tr(" …共 %1 个").arg(channels.size());
    return text;
}

void WaveformTile::titleDoubleClicked()
{
    m_channelMenu->exec(QCursor::pos());  // 在鼠标那里弹出「通道」菜单，勾选画哪些通道
}

void WaveformTile::titleSizeChanged(const QSize &size)
{
    m_view->setTitleReserve(54 + size.width());
}

void WaveformTile::updateInfoHover(const QPoint &tilePos)
{
    const QPoint viewPos = m_view->mapFrom(this, tilePos);
    m_view->setInfoVisible(rect().contains(tilePos) && m_view->infoHotZone().contains(viewPos));
}

// enterEvent / leaveEvent：鼠标进出这个控件时 Qt 自动调用的虚函数，有点像 EXTI 的上升沿 / 下降沿中断。
// 鼠标不在控件上：名字显示、右上角统计隐藏；
// 鼠标移上来：名字平时藏起来(移回左上角热区才露出来)，右上角统计移到右上角热区才露出来
void WaveformTile::enterEvent(QEnterEvent *event)
{
    updateInfoHover(event->position().toPoint());
    m_spectrum->setInfoVisible(false);
    Tile::enterEvent(event);
    setTitleSuppressed(!titleHotZone().contains(event->position().toPoint()));
}

void WaveformTile::leaveEvent(QEvent *event)
{
    m_view->setInfoVisible(false);
    m_spectrum->setInfoVisible(true);
    setTitleSuppressed(false);
    Tile::leaveEvent(event);
}

// 名字原来在的地方再往外扩一点：鼠标移到这里名字重新出来，才能按住它拖动
QRect WaveformTile::titleHotZone() const
{
    return QRect(titlePosition(titleSize()), titleSize()).adjusted(-6, -6, 6, 6);
}

bool WaveformTile::eventFilter(QObject *watched, QEvent *event)
{
    if (watched == this && event->type() == QEvent::HoverMove) {
        updateInfoHover(static_cast<QHoverEvent *>(event)->position().toPoint());
    }
    // 鼠标在波形图上移动(没按键也会收到，见构造函数里的 setMouseTracking)：靠近名字的位置就把名字放出来
    if (watched == m_view && event->type() == QEvent::MouseMove) {
        const QPoint pos = m_view->mapTo(this, static_cast<QMouseEvent *>(event)->position().toPoint());
        updateInfoHover(pos);
        setTitleSuppressed(!titleHotZone().contains(pos));
    }
    if ((watched == m_channelMenu || watched->objectName() == QLatin1String("measurementMenu"))
        && event->type() == QEvent::MouseButtonRelease) {
        auto *menu = qobject_cast<QMenu *>(watched);
        QAction *action = menu ? menu->activeAction() : nullptr;  // 鼠标下面的那一项
        if (action && action->isCheckable() && action->isEnabled()) {
            action->trigger();  // 切换勾选，会发 toggled 信号
            return true;        // 不交给菜单，菜单就不会关
        }
    }
    return Tile::eventFilter(watched, event);
}

// 删了 / 插了一个 function 通道：波形选的通道跟着挪，被删的那个去掉(shownChannelsChanged 会刷新标签)
void WaveformTile::channelRemoved(int index)
{
    m_view->channelRemoved(index);
    m_decomposition->channelRemoved(index);
}

void WaveformTile::channelInserted(int index)
{
    m_view->channelInserted(index);
    m_decomposition->channelInserted(index);
}
