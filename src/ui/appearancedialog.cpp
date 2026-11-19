#include "ui/appearancedialog.h"
#include "ui/imagecropdialog.h"
#include "ui/helptext.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QColorDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QGridLayout>
#include <QComboBox>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QSignalBlocker>
#include <QTabBar>
#include <QToolButton>
#include <QTimer>
#include <QVBoxLayout>

namespace {

// 色块图标：圆角方块填上颜色。半透明的颜色底下垫灰白格子，看得出是透明的(跟画图软件一样)
QIcon swatchIcon(const QColor &color, qreal devicePixelRatio)
{
    const QSize size(28, 16);
    QPixmap pixmap(size * devicePixelRatio);
    pixmap.setDevicePixelRatio(devicePixelRatio);
    pixmap.fill(Qt::transparent);

    QPainter painter(&pixmap);
    painter.setRenderHint(QPainter::Antialiasing);
    QPainterPath shape;
    shape.addRoundedRect(QRectF(0.5, 0.5, size.width() - 1, size.height() - 1), 3, 3);
    painter.setClipPath(shape);
    if (color.alpha() < 255) {
        for (int y = 0; y < size.height(); y += 4) {
            for (int x = 0; x < size.width(); x += 4)
                painter.fillRect(x, y, 4, 4, ((x + y) / 4) % 2 ? QColor(0xcc, 0xcc, 0xcc) : Qt::white);
        }
    }
    painter.fillRect(QRectF(0, 0, size.width(), size.height()), color);
    painter.setClipping(false);
    painter.setPen(QPen(QColor(128, 128, 128, 160), 1));
    painter.drawPath(shape);
    return QIcon(pixmap);
}

QString colorText(const QColor &color)
{
    return color.alpha() == 255 ? color.name(QColor::HexRgb).toUpper()
                                : QStringLiteral("%1 · %2%").arg(color.name(QColor::HexRgb).toUpper())
                                                             .arg(qRound(color.alphaF() * 100));
}

} // namespace

AppearanceDialog::AppearanceDialog(QWidget *parent, bool embedded)
    : QDialog(parent)
    , m_embedded(embedded)
    , m_original(Theme::settings())
    , m_edited(m_original)
    , m_modeGroup(new QButtonGroup(this))
    , m_paletteTabs(new QTabBar(this))
    , m_imageName(new QLabel(this))
    , m_clearImage(new QPushButton(tr("不用背景图"), this))
    , m_cropImage(new QPushButton(tr("裁剪…"), this))
    , m_dim(new QSlider(Qt::Horizontal, this))
    , m_blur(new QSlider(Qt::Horizontal, this))
    , m_tileOpacity(new QSlider(Qt::Horizontal, this))
    , m_panelOpacity(new QSlider(Qt::Horizontal, this))
    , m_dimValue(new QLabel(this))
    , m_blurValue(new QLabel(this))
    , m_tileOpacityValue(new QLabel(this))
    , m_panelOpacityValue(new QLabel(this))
    , m_glass(new QCheckBox(tr("窗口毛玻璃：透出后面模糊的桌面，字照样清楚"), this))
    , m_glassNote(new QLabel(this))
{
    if (m_embedded)
        setWindowFlags(Qt::Widget);
    else
        setWindowTitle(tr("外观"));
    resize(560, 820);
    m_previewTimer = new QTimer(this);
    m_previewTimer->setSingleShot(true);
    m_previewTimer->setInterval(100);
    connect(m_previewTimer, &QTimer::timeout, this, &AppearanceDialog::preview);

    // ---- 模式：三个按钮只能按下一个。QButtonGroup 管"互斥"，像单选框一样 ----
    auto *modeRow = new QHBoxLayout;
    modeRow->addWidget(new QLabel(tr("模式"), this));
    const QList<QPair<QString, Theme::Mode>> modes = {
        {tr("夜间"), Theme::Mode::Dark},
        {tr("白天"), Theme::Mode::Light},
        {tr("跟随系统"), Theme::Mode::System},
    };
    for (const auto &[text, mode] : modes) {
        auto *button = new QPushButton(text, this);
        button->setCheckable(true);
        button->setChecked(m_edited.mode == mode);
        m_modeGroup->addButton(button, int(mode));
        modeRow->addWidget(button);
    }
    modeRow->addStretch();

    // 控件、面板的不透明度：背景图和毛玻璃共用，越小越透出底下的图 / 毛玻璃。分开调：可以控件不透明、侧边栏透明
    m_tileOpacity->setRange(0, 100);  // 0：完全透明，只剩文字和边框
    m_tileOpacity->setValue(m_edited.tileOpacity);
    m_tileOpacity->setToolTip(tr("工作台控件、波形图透出底下背景图或毛玻璃的程度：越小越透"));
    m_panelOpacity->setRange(0, 100);
    m_panelOpacity->setValue(m_edited.panelOpacity);
    m_panelOpacity->setToolTip(tr("顶部工具栏、侧边栏、状态栏、输入框透出底下背景图或毛玻璃的程度：越小越透"));

    m_glass->setChecked(m_edited.systemGlass);
    m_glassNote->setProperty("role", "note");
    m_glassNote->setWordWrap(true);
    HelpText::attach(m_glassNote);

    auto *windowGrid = new QGridLayout;
    windowGrid->addWidget(new QLabel(tr("控件不透明度"), this), 0, 0);
    windowGrid->addWidget(m_tileOpacity, 0, 1);
    windowGrid->addWidget(m_tileOpacityValue, 0, 2);
    windowGrid->addWidget(new QLabel(tr("面板不透明度"), this), 1, 0);
    windowGrid->addWidget(m_panelOpacity, 1, 1);
    windowGrid->addWidget(m_panelOpacityValue, 1, 2);
    windowGrid->addWidget(m_glass, 2, 0, 1, 3);
    windowGrid->addWidget(m_glassNote, 3, 0, 1, 3);
    windowGrid->setColumnStretch(1, 1);

    connect(m_glass, &QCheckBox::toggled, this, [this](bool on) {
        m_edited.systemGlass = on;
        refreshBackground();
        preview();
    });

    // ---- 背景日志：窗口最底下一层淡淡滚动的收发记录 ----
    auto *logBox = new QGroupBox(tr("背景日志"), this);
    auto *logOn = new QCheckBox(tr("在整个窗口背景上实时显示日志"), logBox);
    logOn->setChecked(m_edited.backgroundLog);
    logOn->setToolTip(tr("画在所有控件和面板下面，从缝隙和半透明的地方透出来，不挡东西"));
    auto *logSource = new QComboBox(logBox);
    logSource->setObjectName(QStringLiteral("backgroundLogSource"));
    for (const auto &source : Theme::logSources()) logSource->addItem(source.second, source.first);
    logSource->setCurrentIndex(logSource->findData(m_edited.logSource()));
    auto *logDetail = new QComboBox(logBox);
    logDetail->addItem(tr("简化：只显示内容"), false);
    logDetail->addItem(tr("详细：带时间和来源标记"), true);
    logDetail->setCurrentIndex(m_edited.backgroundLogDetailed ? 1 : 0);
    auto *logStyle = new QComboBox(logBox);
    logStyle->addItem(tr("普通：颜色跟命令行一样"), false);
    logStyle->addItem(tr("黑客：磷光绿、打字机效果、闪烁光标、十六进制"), true);
    logStyle->setCurrentIndex(m_edited.backgroundLogHacker ? 1 : 0);
    // 下拉框默认按最长的选项定最小宽度，「黑客：磷光绿……」这类长选项会把整页撑得比窗口宽，多出横向滚动条。
    // 改成按十来个字定最小宽度，长的选项在下拉列表里照样能看全
    for (QComboBox *box : {logSource, logDetail, logStyle}) {
        box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        box->setMinimumContentsLength(12);
    }
    auto *logOpacity = new QSlider(Qt::Horizontal, logBox);
    logOpacity->setRange(5, 80);
    logOpacity->setValue(m_edited.backgroundLogOpacity);
    auto *logOpacityValue = new QLabel(QStringLiteral("%1%").arg(m_edited.backgroundLogOpacity), logBox);
    auto *logGrid = new QGridLayout(logBox);
    logGrid->addWidget(logOn, 0, 0, 1, 3);
    logGrid->addWidget(new QLabel(tr("来源"), logBox), 1, 0);
    logGrid->addWidget(logSource, 1, 1, 1, 2);
    logGrid->addWidget(new QLabel(tr("内容"), logBox), 2, 0);
    logGrid->addWidget(logDetail, 2, 1, 1, 2);
    logGrid->addWidget(new QLabel(tr("风格"), logBox), 3, 0);
    logGrid->addWidget(logStyle, 3, 1, 1, 2);
    logGrid->addWidget(new QLabel(tr("不透明度"), logBox), 4, 0);
    logGrid->addWidget(logOpacity, 4, 1);
    logGrid->addWidget(logOpacityValue, 4, 2);
    logGrid->setColumnStretch(1, 1);
    auto syncLog = [=] {
        logSource->setEnabled(logOn->isChecked());
        logDetail->setEnabled(logOn->isChecked());
        logStyle->setEnabled(logOn->isChecked());
        logOpacity->setEnabled(logOn->isChecked());
    };
    syncLog();
    connect(logOn, &QCheckBox::toggled, this, [this, syncLog](bool on) {
        m_edited.backgroundLog = on;
        syncLog();
        preview();
    });
    connect(logSource, &QComboBox::currentIndexChanged, this, [this, logSource] {
        m_edited.backgroundLogSource = logSource->currentData().toString();
        m_edited.backgroundLogAll = m_edited.backgroundLogSource == QLatin1String("all");
        preview();
    });
    connect(logDetail, &QComboBox::currentIndexChanged, this, [this, logDetail] {
        m_edited.backgroundLogDetailed = logDetail->currentData().toBool();
        preview();
    });
    connect(logStyle, &QComboBox::currentIndexChanged, this, [this, logStyle] {
        m_edited.backgroundLogHacker = logStyle->currentData().toBool();
        preview();
    });
    connect(logOpacity, &QSlider::valueChanged, this, [this, logOpacityValue](int value) {
        m_edited.backgroundLogOpacity = value;
        logOpacityValue->setText(QStringLiteral("%1%").arg(value));
        schedulePreview();
    });

    auto *ambientBox = new QGroupBox(tr("流光渐变"), this);
    m_ambient = new QCheckBox(tr("启用彩色流光背景"), ambientBox);
    m_ambient->setObjectName(QStringLiteral("ambientBackground"));
    m_ambientMotion = new QCheckBox(tr("颜色缓慢流动"), ambientBox);
    m_ambientSpeed = new QSlider(Qt::Horizontal, ambientBox);
    m_ambientSpeed->setRange(10, 100);
    m_ambientSpeedValue = new QLabel(ambientBox);
    m_ambientStrength = new QSlider(Qt::Horizontal, ambientBox);
    m_ambientStrength->setRange(0, 100);
    m_ambientValue = new QLabel(ambientBox);
    auto *ambientGrid = new QGridLayout(ambientBox);
    ambientGrid->addWidget(m_ambient, 0, 0, 1, 3);
    ambientGrid->addWidget(m_ambientMotion, 1, 0, 1, 3);
    ambientGrid->addWidget(new QLabel(tr("色彩浓度"), ambientBox), 2, 0);
    ambientGrid->addWidget(m_ambientStrength, 2, 1);
    ambientGrid->addWidget(m_ambientValue, 2, 2);
    auto *ambientNote = new QLabel(tr("蓝紫、粉色与青色柔和交融。启用时替代背景图；调低上方不透明度可让面板透出流光。"), ambientBox);
    ambientNote->setWordWrap(true);
    ambientNote->setProperty("role", "note");
    ambientGrid->addWidget(new QLabel(tr("流动速度"), ambientBox), 3, 0);
    ambientGrid->addWidget(m_ambientSpeed, 3, 1);
    ambientGrid->addWidget(m_ambientSpeedValue, 3, 2);
    ambientGrid->addWidget(ambientNote, 4, 0, 1, 3);
    connect(m_ambient, &QCheckBox::toggled, this, [this](bool on) {
        m_edited.ambientBackground = on; refreshBackground(); preview();
    });
    connect(m_ambientMotion, &QCheckBox::toggled, this, [this](bool on) {
        m_edited.ambientMotion = on; refreshBackground(); preview();
    });
    connect(m_ambientSpeed, &QSlider::valueChanged, this, [this](int value) {
        m_edited.ambientSpeed = value;
        m_ambientSpeedValue->setText(QString::number(value));
        schedulePreview();
    });
    connect(m_ambientStrength, &QSlider::valueChanged, this, [this](int value) {
        m_edited.ambientStrength = value;
        m_ambientValue->setText(QStringLiteral("%1%").arg(value));
        schedulePreview();
    });

    // ---- 背景图：白天、夜间共用一张 ----
    auto *backgroundBox = new QGroupBox(tr("背景图"), this);
    auto *chooseImage = new QPushButton(tr("选择图片…"), backgroundBox);
    m_imageName->setProperty("role", "note");
    // QSlider：滑条，拖动时发 valueChanged，像单片机里读一个电位器
    m_dim->setRange(0, 90);
    m_dim->setValue(m_edited.imageDim);
    m_blur->setRange(0, 30);
    m_blur->setValue(m_edited.imageBlur);
    m_blur->setToolTip(tr("把背景图模糊，透过半透明的卡片看像毛玻璃；0 不模糊"));
    auto *imageRow = new QHBoxLayout;
    imageRow->addWidget(chooseImage);
    imageRow->addWidget(m_cropImage);
    imageRow->addWidget(m_clearImage);
    imageRow->addWidget(m_imageName, 1);
    auto *backgroundGrid = new QGridLayout(backgroundBox);
    backgroundGrid->addLayout(imageRow, 0, 0, 1, 3);
    backgroundGrid->addWidget(new QLabel(tr("图片暗化"), backgroundBox), 1, 0);
    backgroundGrid->addWidget(m_dim, 1, 1);
    backgroundGrid->addWidget(m_dimValue, 1, 2);
    backgroundGrid->addWidget(new QLabel(tr("图片模糊"), backgroundBox), 2, 0);
    backgroundGrid->addWidget(m_blur, 2, 1);
    backgroundGrid->addWidget(m_blurValue, 2, 2);
    backgroundGrid->setColumnStretch(1, 1);

    connect(chooseImage, &QPushButton::clicked, this, &AppearanceDialog::chooseImage);
    connect(m_cropImage, &QPushButton::clicked, this, &AppearanceDialog::cropImage);
    connect(m_clearImage, &QPushButton::clicked, this, [this] {
        m_edited.backgroundImage.clear();
        refreshBackground();
        preview();
    });
    connect(m_dim, &QSlider::valueChanged, this, [this](int value) {
        m_edited.imageDim = value;
        m_dimValue->setText(QStringLiteral("%1%").arg(value));
        schedulePreview();
    });
    connect(m_blur, &QSlider::valueChanged, this, [this](int value) {
        m_edited.imageBlur = value;
        m_blurValue->setText(QString::number(value));
        schedulePreview();
    });
    connect(m_tileOpacity, &QSlider::valueChanged, this, [this](int value) {
        m_edited.tileOpacity = value;
        m_tileOpacityValue->setText(QStringLiteral("%1%").arg(value));
        schedulePreview();
    });
    connect(m_panelOpacity, &QSlider::valueChanged, this, [this](int value) {
        m_edited.panelOpacity = value;
        m_panelOpacityValue->setText(QStringLiteral("%1%").arg(value));
        schedulePreview();
    });

    // ---- 编辑哪一套配色 ----
    m_paletteTabs->addTab(tr("夜间配色"));
    m_paletteTabs->addTab(tr("白天配色"));
    m_paletteTabs->setCurrentIndex(Theme::isDark() ? 0 : 1);

    auto *note = new QLabel(tr("点色块改颜色，改的时候当场预览；改过的颜色右边有 ↺，点一下恢复默认"), this);
    note->setProperty("role", "note");
    note->setWordWrap(true);
    HelpText::attach(note);

    // ---- 颜色列表：按 colors.json 里的分组，一组一张卡片 ----
    auto *list = new QWidget;
    auto *listLayout = new QVBoxLayout(list);
    listLayout->setContentsMargins(0, 0, 8, 0);
    QGroupBox *box = nullptr;
    QGridLayout *grid = nullptr;
    for (const Theme::ColorInfo &info : Theme::colorInfos()) {
        if (!box || box->title() != info.group) {
            box = new QGroupBox(info.group, list);
            grid = new QGridLayout(box);
            grid->setColumnStretch(0, 1);
            listLayout->addWidget(box);
        }
        auto *swatch = new QToolButton(box);
        swatch->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        swatch->setIconSize(QSize(28, 16));
        swatch->setMinimumWidth(150);  // 各组的色块列对齐
        swatch->setToolTip(tr("点一下选颜色"));
        auto *reset = new QToolButton(box);
        reset->setText(QStringLiteral("↺"));
        reset->setToolTip(tr("恢复默认颜色"));
        // 藏起来也占着位置，不然有的行有 ↺ 有的行没有，色块对不齐
        QSizePolicy keep = reset->sizePolicy();
        keep.setRetainSizeWhenHidden(true);
        reset->setSizePolicy(keep);

        const QString key = info.key;
        connect(swatch, &QToolButton::clicked, this, [this, key] { pickColor(key); });
        connect(reset, &QToolButton::clicked, this, [this, key] { resetColor(key); });

        // 提示放在颜色下面单独一行，平时藏着(藏起来的那一行不占高度)
        auto *hint = new QLabel(box);
        hint->setProperty("role", "note");
        hint->setWordWrap(true);
        hint->hide();

        const int row = grid->rowCount();
        // 颜色名可以换行：有几个名字很长(比如命令行里提示那一行)，不换行会把整页撑得比窗口宽，多出横向滚动条
        auto *label = new QLabel(info.label, box);
        label->setWordWrap(true);
        grid->addWidget(label, row, 0);
        grid->addWidget(swatch, row, 1);
        grid->addWidget(reset, row, 2);
        grid->addWidget(hint, row + 1, 0, 1, 3);
        m_rows.insert(key, {swatch, reset, hint});
    }
    listLayout->addStretch();

    // ---- 底部按钮 ----
    auto *resetAllButton = new QPushButton(tr("这套全部恢复默认"), this);
    QDialogButtonBox *buttons = nullptr;
    if (!m_embedded) {
        buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
        buttons->button(QDialogButtonBox::Ok)->setText(tr("确定"));
        buttons->button(QDialogButtonBox::Ok)->setProperty("role", "primary");
        Theme::repolish(buttons->button(QDialogButtonBox::Ok));
        buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    }
    auto *bottom = new QHBoxLayout;
    bottom->addWidget(resetAllButton);
    bottom->addStretch();
    if (buttons)
        bottom->addWidget(buttons);

    // 整页滚动：上面的设置也不能把窗口最小高度撑到屏幕之外。
    auto *content = new QWidget(this);
    auto *contentLayout = new QVBoxLayout(content);
    contentLayout->setContentsMargins(0, 0, 0, 0);
    contentLayout->addLayout(modeRow);
    contentLayout->addLayout(windowGrid);
    contentLayout->addSpacing(8);
    contentLayout->addWidget(backgroundBox);
    contentLayout->addSpacing(4);
    contentLayout->addWidget(m_paletteTabs);
    contentLayout->addWidget(note);
    contentLayout->addWidget(list);
    // 流光渐变、背景日志是展示性质的效果，放在最后的「实验功能」下面，不跟常用设置混在一起
    auto *experimentalTitle = new QLabel(tr("实验功能"), content);
    experimentalTitle->setProperty("role", "sectionTitle");
    contentLayout->addSpacing(8);
    contentLayout->addWidget(experimentalTitle);
    contentLayout->addWidget(ambientBox);
    contentLayout->addWidget(logBox);
    auto *scroll = new QScrollArea(this);
    scroll->setObjectName(QStringLiteral("appearanceScroll"));
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidget(content);
    auto *layout = new QVBoxLayout(this);
    layout->addWidget(scroll, 1);
    layout->addLayout(bottom);

    // 选了模式：编辑的那一套也跟过去(跟随系统就看系统现在是哪个)
    connect(m_modeGroup, &QButtonGroup::idClicked, this, [this](int id) {
        m_edited.mode = Theme::Mode(id);
        if (m_edited.mode != Theme::Mode::System)
            m_paletteTabs->setCurrentIndex(m_edited.mode == Theme::Mode::Dark ? 0 : 1);
        preview();
    });
    connect(m_paletteTabs, &QTabBar::currentChanged, this, [this] {
        refreshRows();
        preview();
    });
    connect(resetAllButton, &QPushButton::clicked, this, &AppearanceDialog::resetAll);
    if (buttons) {
        connect(buttons, &QDialogButtonBox::accepted, this, &AppearanceDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, this, &AppearanceDialog::reject);
    }

    for (auto *slider : {m_tileOpacity, m_panelOpacity, m_ambientSpeed, m_ambientStrength, m_dim, m_blur, logOpacity}) {
        connect(slider, &QSlider::sliderReleased, this, [this] {
            if (m_previewTimer->isActive()) preview();
        });
    }
    m_tileOpacity->setObjectName(QStringLiteral("tileOpacity"));
    m_ambientSpeed->setObjectName(QStringLiteral("ambientSpeed"));
    refreshRows();
    refreshBackground();
}

void AppearanceDialog::chooseImage()
{
    const QString path = QFileDialog::getOpenFileName(this, tr("选择背景图"), QString(),
                                                      tr("图片 (*.png *.jpg *.jpeg *.bmp *.webp)"));
    if (path.isEmpty())
        return;
    const QString imported = Theme::importBackgroundImage(path);
    if (imported.isEmpty()) {
        m_imageName->setText(tr("这张图读不出来，换一张试试"));
        return;
    }
    m_edited.backgroundImage = imported;
    m_edited.imageCrop = {};
    m_edited.imageRotation = 0;
    refreshBackground();
    preview();
    cropImage();  // 新选的图先裁一下：选用哪一块
}

void AppearanceDialog::cropImage()
{
    const QPixmap image = Theme::loadImage(m_edited.backgroundImage);  // 没转过的原图，旋转在裁剪窗口里做
    if (image.isNull())
        return;
    // 框的长宽比跟主窗口一样(这个对话框是从主窗口打开的，parentWidget 就是主窗口)
    QWidget *main = parentWidget() ? parentWidget()->window() : nullptr;
    const double aspect = main && main->height() > 0 ? double(main->width()) / main->height() : 16.0 / 10.0;
    ImageCropDialog dialog(image, m_edited.imageRotation, aspect, m_edited.imageCrop, this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    m_edited.imageRotation = dialog.rotation();
    m_edited.imageCrop = dialog.crop();
    preview();
}

void AppearanceDialog::refreshBackground()
{
    const QSignalBlocker a(m_ambient), b(m_ambientMotion), c(m_ambientStrength), d(m_ambientSpeed);
    m_ambient->setChecked(m_edited.ambientBackground);
    m_ambientMotion->setChecked(m_edited.ambientMotion);
    m_ambientSpeed->setValue(m_edited.ambientSpeed);
    m_ambientSpeed->setEnabled(m_edited.ambientBackground && m_edited.ambientMotion);
    m_ambientSpeedValue->setText(QString::number(m_edited.ambientSpeed));
    m_ambientStrength->setValue(m_edited.ambientStrength);
    m_ambientMotion->setEnabled(m_edited.ambientBackground);
    m_ambientStrength->setEnabled(m_edited.ambientBackground);
    m_ambientValue->setText(QStringLiteral("%1%").arg(m_edited.ambientStrength));
    const bool hasImage = !m_edited.backgroundImage.isEmpty();
    m_imageName->setText(hasImage ? tr("已设置背景图") : tr("没有背景图"));
    m_clearImage->setEnabled(hasImage);
    m_cropImage->setEnabled(hasImage);
    // 没有背景图时这两个滑条不起作用，灰掉
    m_dim->setEnabled(hasImage && !m_edited.ambientBackground);
    m_blur->setEnabled(hasImage && !m_edited.ambientBackground);
    // 控件、面板的不透明度：有背景图或开了毛玻璃才起作用
    m_tileOpacity->setEnabled(seeThrough());
    m_panelOpacity->setEnabled(seeThrough());

    // 毛玻璃的提示：只说现在要注意的那一件事
    m_glass->setEnabled(Theme::glassSupported());
    if (!Theme::glassSupported())
        m_glassNote->setText(tr("要 macOS 或 Windows 11(22H2 以上)，这台电脑的系统不支持"));
    else if (m_edited.systemGlass && m_edited.ambientBackground)
        m_glassNote->setText(tr("流光渐变正在替代窗口毛玻璃，关闭流光后恢复"));
    else if (m_edited.systemGlass && hasImage)
        m_glassNote->setText(tr("设了背景图时，图会把毛玻璃整个盖住；想用毛玻璃先点「不用背景图」"));
    else if (m_edited.systemGlass && !Theme::glassReady())
        m_glassNote->setText(tr("重启程序后生效(窗口要在打开时就设成可以透明)"));
    else
        m_glassNote->setText(tr("控件、面板透出多少用上面两个「不透明度」各自调"));
    m_dimValue->setText(QStringLiteral("%1%").arg(m_edited.imageDim));
    m_blurValue->setText(QString::number(m_edited.imageBlur));
    m_tileOpacityValue->setText(QStringLiteral("%1%").arg(m_edited.tileOpacity));
    m_panelOpacityValue->setText(QStringLiteral("%1%").arg(m_edited.panelOpacity));
    refreshRows();  // 颜色下面的提示跟着不透明度、毛玻璃开关变
}

bool AppearanceDialog::seeThrough() const
{
    return m_edited.ambientBackground || !m_edited.backgroundImage.isEmpty() || (Theme::glassSupported() && m_edited.systemGlass);
}

void AppearanceDialog::save()
{
    m_previewTimer->stop();
    Theme::setSettings(m_edited);  // 保存，并按选的模式套上
}

void AppearanceDialog::restore()
{
    m_previewTimer->stop();
    Theme::setSettings(m_original, false);  // 预览过的都不算，退回打开前的样子
}

void AppearanceDialog::accept()
{
    save();
    QDialog::accept();
}

void AppearanceDialog::reject()
{
    restore();
    QDialog::reject();
}

bool AppearanceDialog::editingDark() const
{
    return m_paletteTabs->currentIndex() == 0;
}

QHash<QString, QColor> &AppearanceDialog::editedColors()
{
    return editingDark() ? m_edited.dark : m_edited.light;
}

QColor AppearanceDialog::effectiveColor(const QString &key) const
{
    return Theme::resolvedColor(key, editingDark() ? m_edited.dark : m_edited.light, editingDark());
}

void AppearanceDialog::pickColor(const QString &key)
{
    // QColorDialog::getColor：弹出系统的取色窗口，选完返回颜色；点取消返回无效颜色。
    // ShowAlphaChannel：可以调不透明度(浮在图上的标签底色这类本来就是半透明的)
    const QColor chosen = QColorDialog::getColor(effectiveColor(key), this, tr("选颜色"),
                                                 QColorDialog::ShowAlphaChannel);
    if (!chosen.isValid())
        return;
    editedColors().insert(key, chosen);
    refreshRows();
    preview();
}

void AppearanceDialog::resetColor(const QString &key)
{
    editedColors().remove(key);
    refreshRows();
    preview();
}

void AppearanceDialog::resetAll()
{
    editedColors().clear();
    refreshRows();
    preview();
}

void AppearanceDialog::refreshRows()
{
    const QHash<QString, QColor> &colors = editedColors();
    for (auto it = m_rows.begin(); it != m_rows.end(); ++it) {
        const QColor color = effectiveColor(it.key());
        const QString text = colorText(color);
        if (it->swatch->text() != text) {
            it->swatch->setIcon(swatchIcon(color, devicePixelRatioF()));
            it->swatch->setText(text);
        }
        it->reset->setVisible(colors.contains(it.key()));

        // 提示：改了颜色却看不见的两种原因，和半透明时实际显示得比选的淡
        QString hint;
        const Theme::OpacityGroup group = Theme::opacityGroup(it.key());
        const bool tile = group == Theme::OpacityGroup::Tile;
        const int opacity = tile ? m_edited.tileOpacity : m_edited.panelOpacity;
        const QString slider = tile ? tr("控件不透明度") : tr("面板不透明度");
        if (color.alpha() == 0)
            hint = tr("这个颜色本身是全透明的(0%)，看不见：点色块选颜色时把不透明度(Alpha)调上去");
        else if (group != Theme::OpacityGroup::None && seeThrough() && opacity == 0)
            hint = tr("「%1」是 0%，这个颜色现在看不见：把上面的「%1」往右拉").arg(slider);
        else if (group != Theme::OpacityGroup::None && seeThrough() && opacity < 100)
            hint = tr("开着毛玻璃 / 背景图：显示时还要乘上「%1」%2%").arg(slider).arg(opacity);
        it->hint->setText(hint);
        it->hint->setVisible(!hint.isEmpty());
    }
}

void AppearanceDialog::schedulePreview()
{
    m_previewTimer->start();
}

void AppearanceDialog::preview()
{
    m_previewTimer->stop();
    refreshRows();
    // 编辑哪一套就先显示哪一套，不然在夜间模式下改白天配色看不到效果
    Theme::Settings shown = m_edited;
    shown.mode = editingDark() ? Theme::Mode::Dark : Theme::Mode::Light;
    Theme::setSettings(shown, false);
}
