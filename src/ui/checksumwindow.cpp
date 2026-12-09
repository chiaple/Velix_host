#include "ui/checksumwindow.h"

#include "data/checksumbatch.h"
#include "data/filestore.h"
#include "ui/theme.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDirIterator>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpressionValidator>
#include <QSettings>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

constexpr char kSettingsKey[] = "checksum/settings";
constexpr char kDataModeKey[] = "checksum/dataMode";
constexpr int kMaxFolderFiles = 10000;  // 一次加文件夹最多加这么多，免得误选了整个磁盘

enum Column { NameColumn, SizeColumn, BigColumn, LittleColumn, BinColumn, ExpectedColumn, StatusColumn, ColumnCount };

QString hexText(quint64 value)
{
    return QString::number(value, 16).toUpper();
}

bool parseHexField(const QString &text, quint64 *out)
{
    QString t = text.trimmed();
    if (t.startsWith(QLatin1String("0x"), Qt::CaseInsensitive))
        t = t.mid(2);
    bool ok = false;
    *out = t.isEmpty() ? 0 : t.toULongLong(&ok, 16);
    return t.isEmpty() || ok;
}

// 空的算 fallback；读不成非负整数返回 false
bool parseOffset(const QString &text, qint64 fallback, qint64 *out)
{
    const QString t = text.trimmed();
    if (t.isEmpty()) {
        *out = fallback;
        return true;
    }
    bool ok = false;
    *out = t.startsWith(QLatin1String("0x"), Qt::CaseInsensitive) ? t.mid(2).toLongLong(&ok, 16) : t.toLongLong(&ok);
    return ok && *out >= 0;
}

QString sizeText(qint64 bytes)
{
    return QLocale().formattedDataSize(bytes, 1);
}

}  // namespace

ChecksumWindow::ChecksumWindow(FileStore *files, QWidget *parent)
    : QWidget(parent, Qt::Window), m_files(files), m_batch(new ChecksumBatch(this))
{
    setObjectName(QStringLiteral("checksumWindow"));
    setWindowTitle(tr("校验计算器"));
    setAcceptDrops(true);
    resize(900, 600);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(10);
    layout->addWidget(buildParameters());

    m_tabs = new QTabWidget(this);
    m_tabs->addTab(buildFileTab(), tr("文件"));
    m_tabs->addTab(buildDataTab(), tr("数据 (Hex / 文本)"));
    layout->addWidget(m_tabs, 1);

    connect(m_batch, &ChecksumBatch::itemsChanged, this, &ChecksumWindow::rebuildTable);
    connect(m_batch, &ChecksumBatch::itemChanged, this, [this](int row) {
        updateRow(row);
        updateProgress();
    });
    connect(m_batch, &ChecksumBatch::runningChanged, this, &ChecksumWindow::updateProgress);
    connect(Theme::notifier(), &Theme::Notifier::changed, this, [this] {
        for (int row = 0; row < m_table->rowCount(); ++row)
            updateRow(row);
        computeData();
    });

    loadSettings();
    rebuildTable();
}

ChecksumWindow::~ChecksumWindow() = default;

QWidget *ChecksumWindow::buildParameters()
{
    auto *box = new QWidget(this);
    auto *grid = new QGridLayout(box);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(8);
    grid->setVerticalSpacing(8);

    // 第一行：算法 + 6 个参数。选预设就填上参数；改了参数就变成「自定义」(参数正好等于某个预设时自动认回来)
    m_model = new QComboBox(box);
    m_model->setObjectName(QStringLiteral("checksumModel"));
    for (const Checksum::CrcPreset &preset : Checksum::presets())
        m_model->addItem(preset.name);
    m_model->addItem(tr("自定义"));
    m_model->setMaxVisibleItems(24);
    connect(m_model, &QComboBox::currentIndexChanged, this, &ChecksumWindow::applyPreset);

    m_width = new QSpinBox(box);
    m_width->setRange(1, 64);
    m_width->setSuffix(tr(" 位"));
    const auto hexEdit = [box](const QString &tip) {
        auto *edit = new QLineEdit(box);
        edit->setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral("(0[xX])?[0-9A-Fa-f]{0,16}")), edit));
        edit->setToolTip(tip);
        edit->setMaximumWidth(150);
        return edit;
    };
    m_poly = hexEdit(tr("多项式(十六进制，正序，不含最高位)"));
    m_init = hexEdit(tr("初值(十六进制)"));
    m_xorOut = hexEdit(tr("结果异或值(十六进制)"));
    m_refIn = new QCheckBox(tr("输入反转"), box);
    m_refOut = new QCheckBox(tr("输出反转"), box);
    connect(m_width, &QSpinBox::valueChanged, this, &ChecksumWindow::parametersEdited);
    for (QLineEdit *edit : {m_poly, m_init, m_xorOut})
        connect(edit, &QLineEdit::textEdited, this, &ChecksumWindow::parametersEdited);
    for (QCheckBox *check : {m_refIn, m_refOut})
        connect(check, &QCheckBox::toggled, this, &ChecksumWindow::parametersEdited);

    auto *params = new QHBoxLayout;
    params->setSpacing(6);
    const auto caption = [box](const QString &text) { return new QLabel(text, box); };
    params->addWidget(m_model);
    params->addSpacing(8);
    params->addWidget(caption(tr("位宽")));
    params->addWidget(m_width);
    params->addWidget(caption(tr("多项式")));
    params->addWidget(m_poly);
    params->addWidget(caption(tr("初值")));
    params->addWidget(m_init);
    params->addWidget(caption(tr("结果异或")));
    params->addWidget(m_xorOut);
    params->addWidget(m_refIn);
    params->addWidget(m_refOut);
    params->addStretch(1);
    grid->addWidget(new QLabel(tr("算法"), box), 0, 0);
    grid->addLayout(params, 0, 1);

    m_summary = new QLabel(box);
    m_summary->setProperty("role", "note");
    m_summary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    grid->addWidget(m_summary, 1, 1);

    // 第二行：字节区间
    const auto offsetEdit = [box](const QString &placeholder, const QString &tip) {
        auto *edit = new QLineEdit(box);
        edit->setPlaceholderText(placeholder);
        edit->setToolTip(tip);
        edit->setMaximumWidth(110);
        edit->setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral("(0[xX][0-9A-Fa-f]{0,15}|[0-9]{0,18})")), edit));
        return edit;
    };
    m_start = offsetEdit(QStringLiteral("0"), tr("从第几个字节开始(0 起；可写 0x 十六进制)"));
    m_end = offsetEdit(tr("末尾"), tr("到第几个字节之前结束(不含该字节)；留空表示到末尾"));
    m_excludeTail = offsetEdit(QStringLiteral("0"), tr("再去掉末尾多少字节：固件包末尾自带校验码时填其字节数"));
    for (QLineEdit *edit : {m_start, m_end, m_excludeTail})
        connect(edit, &QLineEdit::textEdited, this, &ChecksumWindow::parametersEdited);
    m_rangeError = new QLabel(box);
    m_rangeError->setProperty("role", "note");
    m_rangeError->setProperty("error", true);
    auto *range = new QHBoxLayout;
    range->setSpacing(6);
    range->addWidget(caption(tr("起始偏移")));
    range->addWidget(m_start);
    range->addWidget(caption(tr("结束偏移")));
    range->addWidget(m_end);
    range->addWidget(caption(tr("排除末尾")));
    range->addWidget(m_excludeTail);
    range->addWidget(caption(tr("字节")));
    range->addWidget(m_rangeError);
    range->addStretch(1);
    grid->addWidget(new QLabel(tr("字节区间"), box), 2, 0);
    grid->addLayout(range, 2, 1);

    // 第三行：输出写法(期望值按它读，写入标签、复制、校验清单按它写)
    m_base = new QComboBox(box);
    m_base->addItem(tr("十六进制"));
    m_base->addItem(tr("十进制"));
    m_base->addItem(tr("二进制"));
    m_order = new QComboBox(box);
    m_order->addItem(tr("高字节在前"));
    m_order->addItem(tr("低字节在前"));
    m_order->setToolTip(tr("多字节校验值的字节顺序；Modbus RTU 等协议为低字节在前"));
    m_prefix = new QCheckBox(tr("带 0x 前缀"), box);
    m_uppercase = new QCheckBox(tr("大写"), box);
    connect(m_base, &QComboBox::currentIndexChanged, this, &ChecksumWindow::outputEdited);
    connect(m_order, &QComboBox::currentIndexChanged, this, &ChecksumWindow::outputEdited);
    connect(m_prefix, &QCheckBox::toggled, this, &ChecksumWindow::outputEdited);
    connect(m_uppercase, &QCheckBox::toggled, this, &ChecksumWindow::outputEdited);
    auto *output = new QHBoxLayout;
    output->setSpacing(6);
    output->addWidget(m_base);
    output->addWidget(m_order);
    output->addWidget(m_prefix);
    output->addWidget(m_uppercase);
    auto *outputNote = new QLabel(tr("期望值按此格式读取；写入标签、复制、导出校验清单按此格式输出"), box);
    outputNote->setProperty("role", "note");
    output->addSpacing(8);
    output->addWidget(outputNote);
    output->addStretch(1);
    grid->addWidget(new QLabel(tr("输出格式"), box), 3, 0);
    grid->addLayout(output, 3, 1);
    grid->setColumnStretch(1, 1);
    return box;
}

QWidget *ChecksumWindow::buildFileTab()
{
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 10, 0, 0);
    layout->setSpacing(8);

    auto *bar = new QHBoxLayout;
    bar->setSpacing(6);
    auto *addFiles = new QPushButton(tr("添加文件…"), page);
    auto *addFolder = new QPushButton(tr("添加文件夹…"), page);
    auto *remove = new QPushButton(tr("移除"), page);
    auto *clear = new QPushButton(tr("清空"), page);
    connect(addFiles, &QPushButton::clicked, this, &ChecksumWindow::chooseFiles);
    connect(addFolder, &QPushButton::clicked, this, &ChecksumWindow::chooseFolder);
    connect(remove, &QPushButton::clicked, this, &ChecksumWindow::removeSelected);
    connect(clear, &QPushButton::clicked, m_batch, &ChecksumBatch::clear);
    auto *expected = new QPushButton(tr("导入期望值…"), page);
    expected->setToolTip(tr("粘贴或从文件读取期望值清单，按文件名对应填入"));
    connect(expected, &QPushButton::clicked, this, &ChecksumWindow::importExpected);
    m_writeTags = new QPushButton(tr("写入标签…"), page);
    m_writeTags->setToolTip(tr("把校验值作为标签写到文件区里对应的文件上"));
    connect(m_writeTags, &QPushButton::clicked, this, &ChecksumWindow::writeTags);
    auto *exportButton = new QPushButton(tr("导出"), page);
    auto *exportMenu = new QMenu(exportButton);
    exportMenu->addAction(tr("导出 CSV 表格…"), this, &ChecksumWindow::exportCsv);
    exportMenu->addAction(tr("导出校验清单…"), this, &ChecksumWindow::exportList);
    exportMenu->addSeparator();
    exportMenu->addAction(tr("复制结果"), this, &ChecksumWindow::copyResults);
    exportButton->setMenu(exportMenu);
    bar->addWidget(addFiles);
    bar->addWidget(addFolder);
    bar->addWidget(remove);
    bar->addWidget(clear);
    bar->addStretch(1);
    bar->addWidget(expected);
    bar->addWidget(m_writeTags);
    bar->addWidget(exportButton);
    layout->addLayout(bar);

    m_table = new QTableWidget(0, ColumnCount, page);
    m_table->setObjectName(QStringLiteral("checksumTable"));
    m_table->setHorizontalHeaderLabels({tr("名称"), tr("大小"), tr("高字节在前"), tr("低字节在前"), tr("二进制"),
                                        tr("期望值"), tr("比对结果")});
    m_table->verticalHeader()->hide();
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setEditTriggers(QAbstractItemView::DoubleClicked | QAbstractItemView::EditKeyPressed
                             | QAbstractItemView::AnyKeyPressed);
    m_table->setShowGrid(false);
    m_table->setWordWrap(false);
    QHeaderView *header = m_table->horizontalHeader();
    header->setSectionResizeMode(QHeaderView::Interactive);
    header->setSectionResizeMode(NameColumn, QHeaderView::Stretch);
    header->resizeSection(SizeColumn, 80);
    header->resizeSection(BigColumn, 130);
    header->resizeSection(LittleColumn, 130);
    header->resizeSection(BinColumn, 150);
    header->resizeSection(ExpectedColumn, 130);
    header->resizeSection(StatusColumn, 110);
    connect(m_table, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *item) {
        if (!m_updating && item->column() == ExpectedColumn)
            m_batch->setExpected(item->row(), item->text().trimmed());
    });
    layout->addWidget(m_table, 1);

    auto *hint = new QLabel(tr("可将电脑上的文件或文件夹拖入此窗口；双击「期望值」一列填写后自动比对"), page);
    hint->setProperty("role", "note");
    layout->addWidget(hint);

    auto *status = new QHBoxLayout;
    m_progressText = new QLabel(page);
    m_progressText->setProperty("role", "note");
    m_progress = new QProgressBar(page);
    m_progress->setTextVisible(false);
    m_stop = new QPushButton(tr("停止"), page);
    connect(m_stop, &QPushButton::clicked, this, [this] {
        if (m_batch->isRunning())
            m_batch->stop();
        else
            m_batch->start();
    });
    status->addWidget(m_progressText, 1);
    status->addWidget(m_progress);
    status->addWidget(m_stop);
    layout->addLayout(status);
    return page;
}

QWidget *ChecksumWindow::buildDataTab()
{
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 10, 0, 0);
    layout->setSpacing(8);

    auto *mode = new QHBoxLayout;
    m_hexInput = new QRadioButton(tr("十六进制字节"), page);
    m_textInput = new QRadioButton(tr("文本 (UTF-8)"), page);
    m_hexInput->setChecked(true);
    mode->addWidget(m_hexInput);
    mode->addWidget(m_textInput);
    mode->addStretch(1);
    layout->addLayout(mode);

    m_input = new QPlainTextEdit(page);
    m_input->setObjectName(QStringLiteral("checksumInput"));
    m_input->setPlaceholderText(tr("输入或粘贴数据，例如 AA 55 01 02 03"));
    layout->addWidget(m_input, 1);
    m_dataInfo = new QLabel(page);
    m_dataInfo->setProperty("role", "note");
    layout->addWidget(m_dataInfo);

    m_dataTimer = new QTimer(this);
    m_dataTimer->setSingleShot(true);
    m_dataTimer->setInterval(120);
    connect(m_dataTimer, &QTimer::timeout, this, &ChecksumWindow::computeData);
    connect(m_input, &QPlainTextEdit::textChanged, m_dataTimer, qOverload<>(&QTimer::start));
    connect(m_hexInput, &QRadioButton::toggled, this, [this] {
        QSettings().setValue(QLatin1String(kDataModeKey), m_hexInput->isChecked() ? QStringLiteral("hex") : QStringLiteral("text"));
        computeData();
    });

    auto *form = new QFormLayout;
    form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    form->setHorizontalSpacing(10);
    form->setVerticalSpacing(6);
    const auto resultRow = [this, page, form](const QString &label) {
        auto *row = new QHBoxLayout;
        auto *edit = new QLineEdit(page);
        edit->setReadOnly(true);
        auto *copy = new QToolButton(page);
        copy->setText(tr("复制"));
        copy->setToolTip(tr("复制到剪贴板"));
        connect(copy, &QToolButton::clicked, this, [edit] { QGuiApplication::clipboard()->setText(edit->text()); });
        row->addWidget(edit, 1);
        row->addWidget(copy);
        form->addRow(label, row);
        return edit;
    };
    m_dataBig = resultRow(tr("十六进制(高字节在前)"));
    m_dataLittle = resultRow(tr("十六进制(低字节在前)"));
    m_dataDec = resultRow(tr("十进制"));
    m_dataBin = resultRow(tr("二进制"));
    auto *expected = new QHBoxLayout;
    m_dataExpected = new QLineEdit(page);
    m_dataExpected->setPlaceholderText(tr("按「输出格式」填写，留空不比对"));
    connect(m_dataExpected, &QLineEdit::textChanged, this, &ChecksumWindow::computeData);
    m_dataMatch = new QLabel(page);
    m_dataMatch->setProperty("role", "checksumMatch");
    expected->addWidget(m_dataExpected, 1);
    expected->addWidget(m_dataMatch);
    form->addRow(tr("期望值"), expected);
    layout->addLayout(form);
    return page;
}

void ChecksumWindow::loadSettings()
{
    const QByteArray json = QSettings().value(QLatin1String(kSettingsKey)).toByteArray();
    m_settings = json.isEmpty() ? Checksum::Settings{} : Checksum::Settings::fromJson(QJsonDocument::fromJson(json).object());
    m_hexInput->setChecked(QSettings().value(QLatin1String(kDataModeKey)).toString() != QLatin1String("text"));
    m_textInput->setChecked(!m_hexInput->isChecked());
    updateParameterFields();
    m_batch->setSettings(m_settings);
    computeData();
}

void ChecksumWindow::saveSettings()
{
    QSettings().setValue(QLatin1String(kSettingsKey), QJsonDocument(m_settings.toJson()).toJson(QJsonDocument::Compact));
}

// 界面跟着 m_settings 填一遍(不触发「改了参数」)
void ChecksumWindow::updateParameterFields()
{
    m_updating = true;
    const Checksum::CrcSpec spec = m_settings.effectiveSpec();
    int index = m_model->count() - 1;
    for (int i = 0; i < Checksum::presets().size(); ++i) {
        if (Checksum::presets().at(i).name == m_settings.preset)
            index = i;
    }
    m_model->setCurrentIndex(index);
    m_width->setValue(spec.width);
    m_poly->setText(hexText(spec.poly));
    m_init->setText(hexText(spec.init));
    m_xorOut->setText(hexText(spec.xorOut));
    m_refIn->setChecked(spec.refIn);
    m_refOut->setChecked(spec.refOut);
    m_start->setText(m_settings.range.start > 0 ? QString::number(m_settings.range.start) : QString());
    m_end->setText(m_settings.range.end >= 0 ? QString::number(m_settings.range.end) : QString());
    m_excludeTail->setText(m_settings.range.excludeTail > 0 ? QString::number(m_settings.range.excludeTail) : QString());
    m_base->setCurrentIndex(int(m_settings.output.base));
    m_order->setCurrentIndex(m_settings.output.bigEndian ? 0 : 1);
    m_prefix->setChecked(m_settings.output.prefix);
    m_uppercase->setChecked(m_settings.output.uppercase);
    m_updating = false;
    updateSpecSummary();
}

void ChecksumWindow::updateSpecSummary()
{
    const Checksum::CrcSpec spec = m_settings.effectiveSpec();
    const int digits = (spec.width + 3) / 4;
    const auto hex = [digits](quint64 v) { return QStringLiteral("0x") + QString::number(v, 16).toUpper().rightJustified(digits, QLatin1Char('0')); };
    m_summary->setText(tr("%1 位 · 多项式 %2 · 初值 %3 · 结果异或 %4 · %5 · %6")
                           .arg(spec.width)
                           .arg(hex(spec.poly), hex(spec.init), hex(spec.xorOut),
                                spec.refIn ? tr("输入反转") : tr("输入不反转"), spec.refOut ? tr("输出反转") : tr("输出不反转")));
}

void ChecksumWindow::applyPreset(int index)
{
    if (m_updating)
        return;
    if (index >= 0 && index < Checksum::presets().size()) {
        m_settings.preset = Checksum::presets().at(index).name;
        m_settings.spec = Checksum::presets().at(index).spec;
    } else {
        // 选「自定义」：以当前参数为起点
        m_settings.spec = m_settings.effectiveSpec();
        m_settings.preset.clear();
    }
    updateParameterFields();
    settingsChanged();
}

void ChecksumWindow::parametersEdited()
{
    if (m_updating)
        return;
    Checksum::CrcSpec spec;
    spec.width = m_width->value();
    spec.refIn = m_refIn->isChecked();
    spec.refOut = m_refOut->isChecked();
    const bool hexOk = parseHexField(m_poly->text(), &spec.poly) && parseHexField(m_init->text(), &spec.init)
                       && parseHexField(m_xorOut->text(), &spec.xorOut);
    const quint64 mask = spec.mask();
    const bool fits = !((spec.poly | spec.init | spec.xorOut) & ~mask);
    for (QLineEdit *edit : {m_poly, m_init, m_xorOut}) {
        quint64 v = 0;
        const bool bad = !parseHexField(edit->text(), &v) || (v & ~mask);
        edit->setProperty("error", bad);
        edit->style()->unpolish(edit);
        edit->style()->polish(edit);
    }
    if (hexOk && fits) {
        m_settings.spec = spec;
        m_settings.preset = Checksum::presetName(spec);  // 正好等于某个预设就认回来
        m_updating = true;
        int index = m_model->count() - 1;
        for (int i = 0; i < Checksum::presets().size(); ++i) {
            if (Checksum::presets().at(i).name == m_settings.preset)
                index = i;
        }
        m_model->setCurrentIndex(index);
        m_updating = false;
    }

    Checksum::ByteRange range;
    const bool rangeOk = parseOffset(m_start->text(), 0, &range.start) && parseOffset(m_end->text(), -1, &range.end)
                         && parseOffset(m_excludeTail->text(), 0, &range.excludeTail);
    m_rangeError->setText(rangeOk ? QString() : tr("偏移须为非负整数"));
    if (rangeOk)
        m_settings.range = range;
    updateSpecSummary();
    settingsChanged();
}

void ChecksumWindow::outputEdited()
{
    if (m_updating)
        return;
    m_settings.output.base = Checksum::OutputFormat::Base(m_base->currentIndex());
    m_settings.output.bigEndian = m_order->currentIndex() == 0;
    m_settings.output.prefix = m_prefix->isChecked();
    m_settings.output.uppercase = m_uppercase->isChecked();
    settingsChanged();
}

void ChecksumWindow::settingsChanged()
{
    saveSettings();
    m_batch->setSettings(m_settings);
    for (int row = 0; row < m_table->rowCount(); ++row)
        updateRow(row);
    computeData();
}

// ---------------------------------------------------------------- 文件模式

void ChecksumWindow::addFileEntries(const QStringList &ids)
{
    for (const QString &id : ids) {
        const int index = m_files ? m_files->indexOf(id) : -1;
        if (index < 0)
            continue;
        const FileEntry &entry = m_files->at(index);
        QString error;
        if (!QFileInfo(entry.path).isFile())
            error = entry.remote.isEmpty() ? tr("文件不存在：%1").arg(entry.path) : tr("在线文件尚未保存到本机");
        m_batch->add(entry.name, error.isEmpty() ? entry.path : QString(), entry.id, error);
    }
    m_tabs->setCurrentIndex(0);
}

void ChecksumWindow::addFolderEntries(const QString &folder)
{
    if (!m_files)
        return;
    QStringList ids;
    const QString prefix = folder + QLatin1Char('/');
    for (int i = 0; i < m_files->count(); ++i) {
        const FileEntry &entry = m_files->at(i);
        if (folder.isEmpty() || entry.folder == folder || entry.folder.startsWith(prefix))
            ids << entry.id;
    }
    addFileEntries(ids);
}

void ChecksumWindow::addPaths(const QStringList &paths)
{
    int added = 0;
    bool truncated = false;
    for (const QString &path : paths) {
        const QFileInfo info(path);
        if (info.isFile()) {
            m_batch->add(QString(), info.absoluteFilePath());
            ++added;
            continue;
        }
        if (!info.isDir())
            continue;
        QStringList files;
        QDirIterator it(info.absoluteFilePath(), QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString file = it.next();
            if (it.fileInfo().isHidden())
                continue;
            if (files.size() >= kMaxFolderFiles) {
                truncated = true;
                break;
            }
            files << file;
        }
        files.sort(Qt::CaseInsensitive);
        const QDir base(info.absoluteFilePath());
        for (const QString &file : std::as_const(files)) {
            // 名字带上相对路径，子文件夹里同名的文件分得清
            m_batch->add(info.fileName() + QLatin1Char('/') + base.relativeFilePath(file), file);
            ++added;
        }
    }
    m_tabs->setCurrentIndex(0);
    if (truncated)
        QMessageBox::information(this, tr("文件过多"), tr("文件夹中的文件超过 %1 个，仅添加了前 %1 个。").arg(kMaxFolderFiles));
}

void ChecksumWindow::chooseFiles()
{
    const QStringList files = QFileDialog::getOpenFileNames(this, tr("选择要校验的文件"));
    if (!files.isEmpty())
        addPaths(files);
}

void ChecksumWindow::chooseFolder()
{
    const QString dir = QFileDialog::getExistingDirectory(this, tr("选择要校验的文件夹(包括子文件夹)"));
    if (!dir.isEmpty())
        addPaths({dir});
}

void ChecksumWindow::removeSelected()
{
    QList<int> rows;
    for (const QModelIndex &index : m_table->selectionModel()->selectedRows())
        rows << index.row();
    std::sort(rows.begin(), rows.end(), std::greater<int>());
    for (int row : std::as_const(rows))
        m_batch->remove(row);
}

void ChecksumWindow::rebuildTable()
{
    m_updating = true;
    m_table->setRowCount(m_batch->count());
    for (int row = 0; row < m_batch->count(); ++row) {
        for (int column = 0; column < ColumnCount; ++column) {
            if (!m_table->item(row, column)) {
                auto *item = new QTableWidgetItem;
                if (column != ExpectedColumn)
                    item->setFlags(item->flags() & ~Qt::ItemIsEditable);
                m_table->setItem(row, column, item);
            }
        }
    }
    m_updating = false;
    for (int row = 0; row < m_batch->count(); ++row)
        updateRow(row);
    updateProgress();
}

void ChecksumWindow::updateRow(int row)
{
    if (row < 0 || row >= m_table->rowCount() || row >= m_batch->count())
        return;
    m_updating = true;
    const ChecksumBatch::Item &item = m_batch->at(row);
    const ChecksumBatch::Status status = m_batch->status(row);
    const Checksum::CrcSpec spec = m_settings.effectiveSpec();
    Checksum::OutputFormat big = m_settings.output;
    big.base = Checksum::OutputFormat::Base::Hex;
    big.bigEndian = true;
    Checksum::OutputFormat little = big;
    little.bigEndian = false;
    Checksum::OutputFormat bin;
    bin.base = Checksum::OutputFormat::Base::Bin;

    m_table->item(row, NameColumn)->setText(item.name);
    m_table->item(row, NameColumn)->setToolTip(item.path.isEmpty() ? item.error : item.path);
    const qint64 size = item.computed ? item.result.bytes : (item.path.isEmpty() ? -1 : QFileInfo(item.path).size());
    m_table->item(row, SizeColumn)->setText(size >= 0 && item.error.isEmpty() ? sizeText(size) : QString());
    m_table->item(row, SizeColumn)->setToolTip(size >= 0 ? tr("%n 字节", nullptr, int(qMin<qint64>(size, INT_MAX))) : QString());
    m_table->item(row, BigColumn)->setText(item.computed ? Checksum::format(item.result.value, spec, big) : QString());
    m_table->item(row, LittleColumn)->setText(item.computed ? Checksum::format(item.result.value, spec, little) : QString());
    m_table->item(row, BinColumn)->setText(item.computed ? Checksum::format(item.result.value, spec, bin) : QString());
    m_table->item(row, BinColumn)->setToolTip(m_table->item(row, BinColumn)->text());
    if (m_table->item(row, ExpectedColumn)->text() != item.expected)
        m_table->item(row, ExpectedColumn)->setText(item.expected);

    QString text = ChecksumBatch::statusText(status);
    QString color = QStringLiteral("mutedText");
    switch (status) {
    case ChecksumBatch::Status::Running:
        if (item.total > 0)
            text = tr("正在计算 %1%").arg(int(item.done * 100 / item.total));
        color = QStringLiteral("accent");
        break;
    case ChecksumBatch::Status::Done:
        color = QStringLiteral("text");
        break;
    case ChecksumBatch::Status::Match:
        text = QStringLiteral("✓ ") + text;
        color = QStringLiteral("success");
        break;
    case ChecksumBatch::Status::Mismatch:
        text = QStringLiteral("✗ ") + text;
        color = QStringLiteral("danger");
        break;
    case ChecksumBatch::Status::Invalid:
        color = QStringLiteral("warning");
        break;
    case ChecksumBatch::Status::Error:
        color = QStringLiteral("danger");
        break;
    case ChecksumBatch::Status::Pending:
        break;
    }
    QTableWidgetItem *statusItem = m_table->item(row, StatusColumn);
    statusItem->setText(text);
    statusItem->setForeground(Theme::color(color));
    statusItem->setToolTip(status == ChecksumBatch::Status::Error ? item.error : QString());
    m_updating = false;
}

void ChecksumWindow::updateProgress()
{
    const int total = m_batch->count();
    const int finished = m_batch->finishedCount();
    int matched = 0;
    int mismatched = 0;
    int failed = 0;
    for (int i = 0; i < total; ++i) {
        switch (m_batch->status(i)) {
        case ChecksumBatch::Status::Match:
            ++matched;
            break;
        case ChecksumBatch::Status::Mismatch:
            ++mismatched;
            break;
        case ChecksumBatch::Status::Error:
            ++failed;
            break;
        default:
            break;
        }
    }
    QString text = total == 0 ? tr("尚未添加文件") : tr("已完成 %1 / %2").arg(finished).arg(total);
    if (matched + mismatched > 0)
        text += tr("，一致 %1，不一致 %2").arg(matched).arg(mismatched);
    if (failed > 0)
        text += tr("，出错 %1").arg(failed);
    m_progressText->setText(text);
    m_progress->setRange(0, qMax(total, 1));
    m_progress->setValue(finished);
    m_progress->setVisible(m_batch->isRunning());
    const bool canResume = !m_batch->isRunning() && finished < total;
    m_stop->setText(m_batch->isRunning() ? tr("停止") : tr("继续"));
    m_stop->setVisible(m_batch->isRunning() || canResume);
    bool anyTaggable = false;
    for (int i = 0; i < total; ++i)
        anyTaggable = anyTaggable || (!m_batch->at(i).key.isEmpty() && m_batch->at(i).computed);
    m_writeTags->setEnabled(anyTaggable && m_files);
}

void ChecksumWindow::importExpected()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("导入期望值"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *note = new QLabel(tr("每行一个文件，写法如「app.bin 0x1A2B」「1A2B  app.bin」或「app.bin,1A2B」；\n"
                               "按文件名对应填入。若只有校验值且行数与文件数相同，则按顺序填入。"),
                            &dialog);
    note->setProperty("role", "note");
    layout->addWidget(note);
    auto *edit = new QPlainTextEdit(&dialog);
    edit->setMinimumSize(480, 240);
    layout->addWidget(edit, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("填入"));
    buttons->button(QDialogButtonBox::Ok)->setProperty("role", "primary");
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    auto *fromFile = buttons->addButton(tr("从文件读取…"), QDialogButtonBox::ActionRole);
    connect(fromFile, &QPushButton::clicked, &dialog, [&dialog, edit] {
        const QString path = QFileDialog::getOpenFileName(&dialog, tr("选择期望值清单"), QString(),
                                                          tr("文本文件 (*.txt *.csv *.md5 *.sha256 *.crc);;所有文件 (*)"));
        QFile file(path);
        if (!path.isEmpty() && file.open(QIODevice::ReadOnly))
            edit->setPlainText(QString::fromUtf8(file.readAll()));
    });
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return;
    const int filled = m_batch->applyExpectedList(edit->toPlainText());
    if (filled == 0)
        QMessageBox::information(this, tr("导入期望值"), tr("没有与列表中文件名对应的期望值。"));
}

void ChecksumWindow::writeTags()
{
    if (!m_files)
        return;
    QDialog dialog(this);
    dialog.setWindowTitle(tr("写入标签"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QFormLayout;
    auto *prefix = new QLineEdit(QSettings().value(QStringLiteral("checksum/tagPrefix"), QStringLiteral("CRC:")).toString(), &dialog);
    prefix->setPlaceholderText(tr("可留空"));
    form->addRow(tr("标签前缀"), prefix);
    auto *replace = new QCheckBox(tr("替换文件上同一前缀的旧标签"), &dialog);
    replace->setChecked(true);
    replace->setToolTip(tr("例如重新计算后，用新的「CRC:…」标签替换旧的；前缀为空时不替换"));
    form->addRow(QString(), replace);
    layout->addLayout(form);
    auto *preview = new QLabel(&dialog);
    preview->setProperty("role", "note");
    layout->addWidget(preview);
    const Checksum::CrcSpec spec = m_settings.effectiveSpec();
    int sample = -1;
    for (int i = 0; i < m_batch->count() && sample < 0; ++i) {
        if (!m_batch->at(i).key.isEmpty() && m_batch->at(i).computed)
            sample = i;
    }
    const auto updatePreview = [&] {
        if (sample >= 0)
            preview->setText(tr("示例：%1").arg(prefix->text() + Checksum::format(m_batch->at(sample).result.value, spec, m_settings.output)));
    };
    connect(prefix, &QLineEdit::textChanged, &dialog, updatePreview);
    updatePreview();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("写入"));
    buttons->button(QDialogButtonBox::Ok)->setProperty("role", "primary");
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return;
    QSettings().setValue(QStringLiteral("checksum/tagPrefix"), prefix->text());

    struct Plan
    {
        int index;          // 文件区里的位置
        QString tag;
        int owner = -1;     // 这个标签已经在文件区哪个文件上(-1 没有)
        int sibling = -1;   // 这一批里前面哪个文件算出了同一个值(plans 里的位置，-1 没有)
        bool skip = false;  // 冲突时选了跳过：不写这个标签
        bool lost = false;  // 标签转给了后面同值的文件：自己不写
    };
    QList<Plan> plans;
    QStringList conflicts;
    QHash<QString, int> planned;  // 标签 → plans 里第一个要写它的
    for (int i = 0; i < m_batch->count(); ++i) {
        const ChecksumBatch::Item &item = m_batch->at(i);
        const int index = m_files->indexOf(item.key);
        if (item.key.isEmpty() || !item.computed || index < 0)
            continue;
        Plan plan;
        plan.index = index;
        plan.tag = prefix->text() + Checksum::format(item.result.value, spec, m_settings.output);
        plan.owner = m_files->tagOwner(plan.tag, item.key);
        plan.sibling = planned.value(plan.tag, -1);
        // 这一批里写着同一个标签的文件不算「已在别的文件上」
        if (plan.owner >= 0 && planned.contains(plan.tag))
            plan.owner = -1;
        if (plan.owner >= 0)
            conflicts << tr("「%1」已在「%2」上").arg(plan.tag, m_files->at(plan.owner).name);
        else if (plan.sibling >= 0)
            conflicts << tr("「%1」与「%2」的校验值相同").arg(m_files->at(index).name, m_files->at(plans.at(plan.sibling).index).name);
        if (!planned.contains(plan.tag))
            planned.insert(plan.tag, int(plans.size()));
        plans.append(plan);
    }
    // 同一个标签只能打在一个文件上(流程按标签找文件)：冲突的问一下
    bool transfer = false;
    if (!conflicts.isEmpty()) {
        QMessageBox box(QMessageBox::Question, tr("标签冲突"),
                        tr("以下 %n 个标签会重复，同一标签只能对应一个文件：", nullptr, int(conflicts.size())),
                        QMessageBox::NoButton, this);
        box.setInformativeText(conflicts.mid(0, 10).join(QLatin1Char('\n'))
                               + (conflicts.size() > 10 ? tr("\n…等 %1 个").arg(conflicts.size()) : QString()));
        QPushButton *move = box.addButton(tr("转移到当前文件"), QMessageBox::AcceptRole);
        move->setToolTip(tr("从原来的文件上移除该标签，写到列表中靠后的文件上"));
        QPushButton *skip = box.addButton(tr("跳过这些文件"), QMessageBox::ActionRole);
        box.addButton(tr("取消"), QMessageBox::RejectRole);
        box.exec();
        if (box.clickedButton() == move)
            transfer = true;
        else if (box.clickedButton() != skip)
            return;
    }
    // 定下谁最后拿到标签：转移时后面的拿走(前面同值的让出)，跳过时冲突的那个不写
    for (int i = 0; i < plans.size(); ++i) {
        Plan &plan = plans[i];
        const bool conflicted = plan.owner >= 0 || plan.sibling >= 0;
        if (!conflicted)
            continue;
        if (!transfer) {
            plan.skip = true;
            continue;
        }
        for (int j = 0; j < i; ++j) {
            if (plans.at(j).tag == plan.tag)
                plans[j].lost = true;
        }
    }
    int written = 0;
    for (const Plan &plan : std::as_const(plans)) {
        if (plan.skip)
            continue;
        if (plan.owner >= 0 && !plan.lost) {
            FileEntry owner = m_files->at(plan.owner);
            owner.tags.removeAll(plan.tag);
            m_files->update(plan.owner, owner);
        }
        FileEntry entry = m_files->at(plan.index);
        if (replace->isChecked() && !prefix->text().isEmpty()) {
            entry.tags.erase(std::remove_if(entry.tags.begin(), entry.tags.end(),
                                            [&](const QString &tag) { return tag.startsWith(prefix->text()); }),
                             entry.tags.end());
        }
        if (!plan.lost && !entry.tags.contains(plan.tag))
            entry.tags.append(plan.tag);
        m_files->update(plan.index, entry);
        if (!plan.lost)
            ++written;
    }
    QMessageBox::information(this, tr("写入标签"), tr("已为 %n 个文件写入标签。", nullptr, written));
}

void ChecksumWindow::exportCsv()
{
    const QString path = QFileDialog::getSaveFileName(this, tr("导出 CSV 表格"), tr("校验结果.csv"), tr("CSV 表格 (*.csv)"));
    if (path.isEmpty())
        return;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QMessageBox::warning(this, tr("导出失败"), tr("无法写入文件：%1").arg(file.errorString()));
        return;
    }
    file.write("\xEF\xBB\xBF");  // 带 BOM，Excel 打开中文不乱码
    file.write(m_batch->toCsv().toUtf8());
}

void ChecksumWindow::exportList()
{
    const QString path = QFileDialog::getSaveFileName(this, tr("导出校验清单"), tr("校验清单.txt"), tr("文本文件 (*.txt)"));
    if (path.isEmpty())
        return;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        QMessageBox::warning(this, tr("导出失败"), tr("无法写入文件：%1").arg(file.errorString()));
        return;
    }
    file.write(m_batch->toList().toUtf8());
}

void ChecksumWindow::copyResults()
{
    QGuiApplication::clipboard()->setText(m_batch->toList());
}

void ChecksumWindow::dragEnterEvent(QDragEnterEvent *event)
{
    if (event->mimeData()->hasUrls())
        event->acceptProposedAction();
}

void ChecksumWindow::dropEvent(QDropEvent *event)
{
    QStringList paths;
    for (const QUrl &url : event->mimeData()->urls()) {
        if (url.isLocalFile())
            paths << url.toLocalFile();
    }
    if (paths.isEmpty())
        return;
    event->acceptProposedAction();
    // 拖放还没结束时弹窗(文件过多)会卡住拖放：放到下一轮
    QTimer::singleShot(0, this, [this, paths] { addPaths(paths); });
}

// ---------------------------------------------------------------- 数据模式

void ChecksumWindow::setData(const QString &text)
{
    QByteArray bytes;
    const bool hex = !text.trimmed().isEmpty() && Checksum::parseHexBytes(text, &bytes);
    m_hexInput->setChecked(hex);
    m_textInput->setChecked(!hex);
    m_input->setPlainText(text);
    m_tabs->setCurrentIndex(1);
    computeData();
}

void ChecksumWindow::computeData()
{
    if (!m_input)
        return;
    const QString text = m_input->toPlainText();
    QByteArray bytes;
    QString error;
    bool ok = true;
    if (m_hexInput->isChecked())
        ok = Checksum::parseHexBytes(text, &bytes, &error);
    else
        bytes = text.toUtf8();
    const Checksum::CrcSpec spec = m_settings.effectiveSpec();
    if (ok)
        ok = Checksum::computeData(bytes, spec, m_settings.range, &m_dataResult, &error);
    m_dataValid = ok && !text.isEmpty();
    m_dataInfo->setProperty("error", !ok);
    m_dataInfo->style()->unpolish(m_dataInfo);
    m_dataInfo->style()->polish(m_dataInfo);
    if (!ok)
        m_dataInfo->setText(error);
    else if (text.isEmpty())
        m_dataInfo->setText(QString());
    else
        m_dataInfo->setText(tr("共 %1 字节，参与计算 %2 字节").arg(bytes.size()).arg(m_dataResult.bytes));

    Checksum::OutputFormat big = m_settings.output;
    big.base = Checksum::OutputFormat::Base::Hex;
    big.bigEndian = true;
    Checksum::OutputFormat little = big;
    little.bigEndian = false;
    Checksum::OutputFormat dec;
    dec.base = Checksum::OutputFormat::Base::Dec;
    Checksum::OutputFormat bin;
    bin.base = Checksum::OutputFormat::Base::Bin;
    const quint64 value = m_dataResult.value;
    m_dataBig->setText(m_dataValid ? Checksum::format(value, spec, big) : QString());
    m_dataLittle->setText(m_dataValid ? Checksum::format(value, spec, little) : QString());
    m_dataDec->setText(m_dataValid ? Checksum::format(value, spec, dec) : QString());
    m_dataBin->setText(m_dataValid ? Checksum::format(value, spec, bin) : QString());

    const QString expectedText = m_dataExpected->text().trimmed();
    quint64 expected = 0;
    QString state;
    if (expectedText.isEmpty() || !m_dataValid) {
        m_dataMatch->clear();
    } else if (!Checksum::parseValue(expectedText, spec, m_settings.output, &expected)) {
        m_dataMatch->setText(tr("期望值格式错误"));
        state = QStringLiteral("invalid");
    } else {
        const bool match = expected == value;
        m_dataMatch->setText(match ? tr("✓ 一致") : tr("✗ 不一致"));
        state = match ? QStringLiteral("match") : QStringLiteral("mismatch");
    }
    m_dataMatch->setProperty("state", state);
    m_dataMatch->style()->unpolish(m_dataMatch);
    m_dataMatch->style()->polish(m_dataMatch);
}

void ChecksumWindow::showWindow()
{
    show();
    if (isMinimized())
        showNormal();
    raise();
    activateWindow();
}
