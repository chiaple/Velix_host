#include "ui/filescopeeditor.h"

#include <QCheckBox>
#include <QDir>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QVBoxLayout>

#include "automation/flow.h"
#include "data/filestore.h"
#include "ui/theme.h"

FolderCombo::FolderCombo(const FileStore *files, const QStringList &variableNames, QWidget *parent)
    : QComboBox(parent)
{
    setEditable(true);  // 也可以手写路径或 ${变量}
    for (const QString &folder : files ? files->folders() : QStringList()) {
        if (folder.isEmpty())
            continue;
        if (files->isLinkedFolder(folder)) {
            addItem(Theme::icon(QStringLiteral("link"), QStringLiteral("iconText"), 14), folder);
            setItemData(count() - 1, tr("关联本机目录：%1").arg(QDir::toNativeSeparators(files->folderLocalPath(folder))),
                        Qt::ToolTipRole);
        } else if (files->isOnlineFolder(folder)) {
            addItem(Theme::icon(QStringLiteral("cloud"), QStringLiteral("iconText"), 14), folder);
            setItemData(count() - 1, tr("在线文件夹"), Qt::ToolTipRole);
        } else {
            addItem(folder);
        }
    }
    for (const QString &name : variableNames)
        addItem(QStringLiteral("${%1}").arg(name));
    lineEdit()->setPlaceholderText(tr("留空表示「未分类」"));
}

QString FolderCombo::folder() const
{
    QString text = currentText().trimmed();
    while (text.endsWith(QLatin1Char('/')))
        text.chop(1);
    return text;
}

void FolderCombo::setFolder(const QString &folder)
{
    setCurrentText(folder);
}

FileScopeEditor::FileScopeEditor(const FileStore *files, const QStringList &variableNames, QWidget *parent)
    : QWidget(parent)
    , m_scoped(new QCheckBox(tr("仅在指定文件夹中查找"), this))
    , m_folder(new FolderCombo(files, variableNames, this))
    , m_subfolders(new QCheckBox(tr("包含子文件夹"), this))
    , m_newest(new QCheckBox(tr("匹配到多个文件时取修改时间最新的"), this))
    , m_refresh(new QCheckBox(tr("使用前刷新文件夹(在线文件夹、关联本机目录)"), this))
    , m_download(new QCheckBox(tr("在线文件没有本机副本时自动下载"), this))
{
    m_scoped->setObjectName(QStringLiteral("fileScoped"));
    m_folder->setObjectName(QStringLiteral("fileFolder"));
    m_subfolders->setObjectName(QStringLiteral("fileSubfolders"));
    m_newest->setObjectName(QStringLiteral("fileNewest"));
    m_refresh->setObjectName(QStringLiteral("fileRefresh"));
    m_download->setObjectName(QStringLiteral("fileDownload"));
    m_scoped->setToolTip(tr("限定文件夹后，匹配值可写通配符，例如 *.bin"));
    m_download->setChecked(true);

    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);
    auto *row = new QHBoxLayout;
    row->setSpacing(6);
    row->addWidget(m_scoped);
    row->addWidget(m_folder, 1);
    layout->addLayout(row);
    auto *options = new QHBoxLayout;
    options->setSpacing(12);
    options->addWidget(m_subfolders);
    options->addWidget(m_newest);
    options->addStretch(1);
    layout->addLayout(options);
    layout->addWidget(m_refresh);
    layout->addWidget(m_download);

    for (QCheckBox *box : {m_scoped, m_subfolders, m_newest, m_refresh, m_download})
        connect(box, &QCheckBox::toggled, this, [this] {
            updateEnabled();
            emit changed();
        });
    connect(m_folder, &QComboBox::currentTextChanged, this, &FileScopeEditor::changed);
    updateEnabled();
}

void FileScopeEditor::setStep(const Automation::Step &step)
{
    m_scoped->setChecked(step.fileScoped);
    m_folder->setFolder(step.fileFolder);
    m_subfolders->setChecked(step.fileSubfolders);
    m_newest->setChecked(step.fileNewest);
    m_refresh->setChecked(step.fileRefresh);
    m_download->setChecked(step.fileDownload);
    updateEnabled();
}

bool FileScopeEditor::scoped() const
{
    return m_scoped->isChecked();
}

void FileScopeEditor::writeJson(QJsonObject &json) const
{
    for (const char *key : {"folder", "subfolders", "pick", "refresh", "download"})
        json.remove(QLatin1String(key));
    if (m_scoped->isChecked()) {
        json.insert("folder", m_folder->folder());
        if (m_subfolders->isChecked())
            json.insert("subfolders", true);
        if (m_refresh->isChecked())
            json.insert("refresh", true);
    }
    if (m_newest->isChecked())
        json.insert("pick", "newest");
    if (!m_download->isChecked())
        json.insert("download", false);
}

void FileScopeEditor::updateEnabled()
{
    const bool on = m_scoped->isChecked();
    m_folder->setEnabled(on);
    m_subfolders->setEnabled(on);
    m_refresh->setEnabled(on);
}
