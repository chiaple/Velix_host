#include "ui/filepanel.h"

#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QToolButton>
#include <QVBoxLayout>

#include "data/filestore.h"
#include "ui/theme.h"
#include "ui/transferoptionseditor.h"

namespace {

// 列表里文件那一行的说明：在的话写名字、大小、CRC32(修改时间放在鼠标提示里，侧边栏窄)；不在了写出来(红字)
QString fileInfoText(const FileEntry &entry, bool *missing)
{
    const QFileInfo info(entry.path);
    QByteArray data;
    if (!info.exists() || !entry.read(&data, nullptr)) {
        *missing = true;
        return QObject::tr("文件不在了：%1").arg(entry.path);
    }
    *missing = false;
    // formattedDataSize：按 1024 换算成 KB、MB，跟系统里看到的一样
    return QStringLiteral("%1 · %2 · CRC32 %3")
        .arg(info.fileName(), QLocale().formattedDataSize(info.size()),
             QStringLiteral("%1").arg(FileEntry::crc32(data), 8, 16, QLatin1Char('0')).toUpper());
}

} // namespace

FilePanel::FilePanel(FileStore *store, QWidget *parent)
    : QWidget(parent)
    , m_store(store)
    , m_rows(new QVBoxLayout)
    , m_scroll(new QScrollArea(this))
    , m_hint(new QLabel(this))
{
    auto *addButton = new QPushButton(tr("＋ 添加文件"), this);
    addButton->setToolTip(tr("固件、配置文件……添加后命令行和流程都能选"));
    connect(addButton, &QPushButton::clicked, this, &FilePanel::addFile);

    m_hint->setProperty("role", "hint");
    m_hint->setAlignment(Qt::AlignCenter);
    m_hint->setWordWrap(true);
    m_hint->setText(tr("还没有文件\n\n点「＋ 添加文件」选一个要发给设备的文件(比如固件)，"
                       "设好用 YMODEM、XMODEM 还是原样发送。\n\n"
                       "这里只记文件的位置，重新编译覆盖以后发的就是新的"));

    auto *list = new QWidget;
    m_rows->setContentsMargins(0, 0, 0, 0);
    m_rows->setSpacing(8);
    m_rows->addStretch();
    list->setLayout(m_rows);
    m_scroll->setWidget(list);
    m_scroll->setWidgetResizable(true);
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    layout->addWidget(addButton);
    layout->addWidget(m_hint, 1);
    layout->addWidget(m_scroll, 1);

    connect(m_store, &FileStore::changed, this, &FilePanel::rebuild);
    rebuild();
}

void FilePanel::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    rebuild();  // 文件可能在外面改过了
}

void FilePanel::rebuild()
{
    while (m_rows->count() > 1) {  // 最后一个是弹簧
        QLayoutItem *item = m_rows->takeAt(0);
        if (QWidget *row = item->widget()) {
            row->hide();
            row->deleteLater();
        }
        delete item;
    }
    for (int i = 0; i < m_store->count(); ++i)
        m_rows->insertWidget(i, createRow(i));

    const bool empty = m_store->count() == 0;
    m_hint->setVisible(empty);
    m_scroll->setVisible(!empty);
}

QWidget *FilePanel::createRow(int index)
{
    const FileEntry &entry = m_store->at(index);
    const QString id = entry.id;

    auto *row = new QFrame;
    row->setProperty("role", "commandRow");  // 跟指令列表同一种小卡片

    auto *name = new QLabel(entry.name, row);
    name->setProperty("role", "commandName");
    auto *tag = new QLabel(TransferOptions::protocolName(entry.options.protocol).toUpper(), row);
    tag->setProperty("role", "commandTag");
    tag->setToolTip(entry.options.describe());
    tag->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    bool missing = false;
    auto *info = new QLabel(fileInfoText(entry, &missing), row);
    info->setProperty("role", missing ? "hintError" : "commandContent");
    info->setToolTip(tr("%1\n修改时间 %2").arg(entry.path, QFileInfo(entry.path).lastModified().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"))));
    info->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);

    auto *send = new QPushButton(tr("发送"), row);
    send->setProperty("size", "small");
    send->setEnabled(!missing);
    connect(send, &QPushButton::clicked, this, [this, id] { emit sendRequested(id); });

    auto *editButton = new QToolButton(row);
    editButton->setText(QStringLiteral("⚙"));
    editButton->setToolTip(tr("修改"));
    connect(editButton, &QToolButton::clicked, this, [this, id] { edit(id); });

    auto *removeButton = new QToolButton(row);
    removeButton->setObjectName(QStringLiteral("closeButton"));
    removeButton->setText(QStringLiteral("✕"));
    removeButton->setToolTip(tr("从文件区移除(电脑上的文件不会删)"));
    connect(removeButton, &QToolButton::clicked, this, [this, id] { remove(id); });

    auto *grid = new QGridLayout(row);
    grid->setContentsMargins(10, 8, 6, 8);
    grid->setHorizontalSpacing(4);
    grid->setVerticalSpacing(2);
    grid->addWidget(name, 0, 0);
    grid->addWidget(tag, 0, 1, Qt::AlignVCenter);
    grid->setColumnStretch(2, 1);
    grid->addWidget(send, 0, 3);
    grid->addWidget(editButton, 0, 4);
    grid->addWidget(removeButton, 0, 5);
    grid->addWidget(info, 1, 0, 1, 6);

    // 标签一个个排成小方块，跟上面的协议标签同一种样子
    if (!entry.tags.isEmpty()) {
        auto *tags = new QHBoxLayout;
        tags->setSpacing(4);
        for (const QString &text : entry.tags) {
            auto *chip = new QLabel(text, row);
            chip->setProperty("role", "commandTag");
            chip->setToolTip(tr("流程的「传输文件」可以用标签找到这个文件"));
            tags->addWidget(chip);
        }
        tags->addStretch();
        grid->addLayout(tags, 2, 0, 1, 6);
    }
    return row;
}

void FilePanel::addFile()
{
    // 记住上次从哪个文件夹选的，下次直接打开那里
    QSettings settings;
    const QString path = QFileDialog::getOpenFileName(this, tr("选择要发送的文件"),
                                                      settings.value("files/lastDir").toString());
    if (path.isEmpty())
        return;
    settings.setValue("files/lastDir", QFileInfo(path).absolutePath());
    edit(QString(), path);
}

void FilePanel::edit(const QString &id, const QString &newPath)
{
    const int index = m_store->indexOf(id);
    FileEntry entry = index >= 0 ? m_store->at(index) : FileEntry();
    if (!newPath.isEmpty()) {
        entry.path = newPath;
        entry.name = QFileInfo(newPath).completeBaseName();  // 默认用文件名(不带扩展名)当名字
    }

    QDialog dialog(this);
    dialog.setWindowTitle(index >= 0 ? tr("修改文件") : tr("添加文件"));

    auto *name = new QLineEdit(entry.name, &dialog);
    name->setPlaceholderText(tr("比如 固件"));
    auto *tags = new QLineEdit(entry.tags.join(QStringLiteral(", ")), &dialog);
    tags->setPlaceholderText(tr("可以不填；比如 0x1234, Flash(逗号或空格分开)"));
    tags->setToolTip(tr("流程的「传输文件」可以写标签，按标签找文件。\n"
                        "比如固件按 CRC 打标签，流程里用变量写目标 CRC，改一下变量就换了要传的固件"));
    auto *path = new QLineEdit(entry.path, &dialog);
    path->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    path->setMinimumWidth(360);
    auto *browse = new QPushButton(tr("浏览…"), &dialog);
    connect(browse, &QPushButton::clicked, &dialog, [&] {
        const QString chosen = QFileDialog::getOpenFileName(&dialog, tr("选择文件"), QFileInfo(path->text()).absolutePath());
        if (!chosen.isEmpty())
            path->setText(chosen);
    });
    auto *pathRow = new QHBoxLayout;
    pathRow->addWidget(path, 1);
    pathRow->addWidget(browse);

    auto *options = new TransferOptionsEditor(&dialog);
    options->setValue(entry.options);

    auto *info = new QLabel(&dialog);
    info->setWordWrap(true);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(tr("确定"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    // 路径一改就重新看文件在不在，不在就不让确定
    auto refresh = [&] {
        FileEntry probe;
        probe.path = path->text().trimmed();
        bool missing = false;
        info->setText(probe.path.isEmpty() ? tr("选一个文件") : fileInfoText(probe, &missing));
        missing = missing || probe.path.isEmpty();
        info->setProperty("role", missing ? "hintError" : "commandContent");
        Theme::repolish(info);
        buttons->button(QDialogButtonBox::Ok)->setEnabled(!missing);
    };
    connect(path, &QLineEdit::textChanged, &dialog, refresh);
    refresh();

    auto *form = new QFormLayout(&dialog);
    form->addRow(tr("名称"), name);
    form->addRow(tr("标签"), tags);
    form->addRow(tr("文件"), pathRow);
    form->addRow(QString(), info);
    form->addRow(options);
    form->addRow(buttons);
    form->setSizeConstraint(QLayout::SetFixedSize);

    if (dialog.exec() != QDialog::Accepted)
        return;
    entry.path = path->text().trimmed();
    entry.name = name->text().trimmed().isEmpty() ? QFileInfo(entry.path).fileName() : name->text().trimmed();
    entry.tags = FileStore::parseTags(tags->text());
    entry.options = options->value();
    if (index >= 0)
        m_store->update(index, entry);
    else
        m_store->add(entry);
}

void FilePanel::remove(const QString &id)
{
    const int index = m_store->indexOf(id);
    if (index < 0)
        return;
    const auto answer = QMessageBox::question(this, tr("移除文件"),
                                              tr("从文件区移除「%1」？电脑上的文件不会删").arg(m_store->at(index).name));
    if (answer == QMessageBox::Yes)
        m_store->remove(index);
}
