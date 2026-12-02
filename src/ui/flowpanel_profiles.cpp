// 自动化面板的「方案」部分：方案下拉框、切换、新建、改名、删除、导入、导出
#include "ui/flowpanel.h"
#include "ui/jsontext.h"

#include "automation/variables.h"
#include "ui/elidedlabel.h"

#include <QClipboard>
#include <QComboBox>
#include <QCompleter>
#include <QAbstractItemView>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QRegularExpression>
#include <QCheckBox>
#include <QFormLayout>
#include <QFontDatabase>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QScrollArea>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QTextBrowser>
#include <QTextCursor>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <functional>
#include <memory>

#include "automation/automationstore.h"
#include "automation/describe.h"
#include "automation/profilestore.h"
#include "data/filestore.h"
#include "ui/flowdialog.h"
#include "ui/glowfader.h"
#include "ui/ruledialog.h"
#include "ui/switchview.h"
#include "ui/logviewerdialog.h"
#include "ui/theme.h"
#include "ui/variablebutton.h"
#include "ui/helptext.h"

using Automation::AutomationStore;
using Automation::Flow;
using Automation::ProfileStore;
using Automation::Rule;

void FlowPanel::rebuildProfiles()
{
    const QSignalBlocker blocker(m_profileBox);
    m_profileBox->clear();
    for (int i = 0; i < m_profiles->count(); ++i)
        m_profileBox->addItem(m_profiles->at(i).name);
    m_profileBox->setCurrentIndex(m_profiles->currentIndex());
}

bool FlowPanel::confirmStop(const QString &action)
{
    if (!m_running)
        return true;
    return QMessageBox::question(this, tr("流程正在运行"), tr("%1会停止正在运行的流程，继续吗？").arg(action))
           == QMessageBox::Yes;
}

void FlowPanel::switchProfile(int index)
{
    if (index == m_profiles->currentIndex())
        return;
    if (!confirmStop(tr("切换方案"))) {
        rebuildProfiles();  // 下拉框退回原来的方案
        return;
    }
    const QStringList errors = m_profiles->switchTo(index);
    if (!errors.isEmpty()) {
        QMessageBox::warning(this, tr("流程配置加载失败"),
                             tr("方案「%1」的流程配置有误，已保留原内容，单击「编辑 JSON」修正后方可使用：\n\n%2")
                                 .arg(m_profiles->currentName(), errors.join('\n')));
    }
}

void FlowPanel::newProfile()
{
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("新建方案"),
                                               tr("方案名称(例如：产线烧录、老化测试)："),
                                               QLineEdit::Normal, QString(), &ok);
    if (!ok)
        return;
    QString error;
    const int index = m_profiles->create(name, &error);
    if (index < 0) {
        QMessageBox::warning(this, tr("未新建"), error);
        return;
    }
    switchProfile(index);  // 新建是为了马上往里加流程，直接换过去
}

void FlowPanel::renameProfile()
{
    const int index = m_profiles->currentIndex();
    bool ok = false;
    const QString name = QInputDialog::getText(this, tr("重命名方案"), tr("新名称："), QLineEdit::Normal,
                                               m_profiles->currentName(), &ok);
    if (!ok)
        return;
    QString error;
    if (!m_profiles->rename(index, name, &error))
        QMessageBox::warning(this, tr("未重命名"), error);
}

void FlowPanel::removeProfile()
{
    if (m_profiles->count() == 1) {
        QMessageBox::information(this, tr("未删除"), tr("至少要留一个方案"));
        return;
    }
    const QString name = m_profiles->currentName();
    if (QMessageBox::question(this, tr("删除方案"),
                              tr("删除方案「%1」？\n\n该方案中的变量、流程和触发规则均会被删除"
                                 "（文件区属于本机共用，不受影响）。如需备份，请先「导出」。").arg(name))
        != QMessageBox::Yes)
        return;
    if (!confirmStop(tr("删除正在用的方案")))
        return;
    QString error;
    if (!m_profiles->remove(m_profiles->currentIndex(), &error))
        QMessageBox::warning(this, tr("未删除"), error);
}

// 导入成一个新方案，再换过去。文件可以是导出的方案，也可以是只有流程和规则的配置
void FlowPanel::importProfile()
{
    const QString path = QFileDialog::getOpenFileName(this, tr("导入方案"), QString(),
                                                      tr("方案或流程配置 (*.json);;所有文件 (*)"));
    if (path.isEmpty())
        return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        QMessageBox::warning(this, tr("导入失败"), tr("无法打开文件：%1").arg(file.errorString()));
        return;
    }
    const QString text = stripCommentLines(QString::fromUtf8(file.readAll()));  // AI 生成的文件可能带 // 注释行
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        QMessageBox::warning(this, tr("导入失败"),
                             parseError.error != QJsonParseError::NoError ? jsonErrorText(text, parseError)
                                                                          : tr("最外面要是一个 { } 对象"));
        return;
    }

    // 方案里有「运行程序」步骤：等于让写方案的人在这台电脑上执行命令，先让用户看一眼要运行什么
    QStringList programs;
    std::function<void(const QJsonValue &)> findPrograms = [&](const QJsonValue &value) {
        if (value.isArray()) {
            for (const QJsonValue &item : value.toArray()) findPrograms(item);
        } else if (value.isObject()) {
            const QJsonObject object = value.toObject();
            if (object.value("type").toString() == QLatin1String("run")) {
                QStringList command{object.value("program").toString()};
                for (const QJsonValue &argument : object.value("arguments").toArray()) command.append(argument.toString());
                if (!programs.contains(command.join(' '))) programs.append(command.join(' '));
            }
            for (auto it = object.begin(); it != object.end(); ++it) findPrograms(it.value());
        }
    };
    findPrograms(document.object());
    if (!programs.isEmpty()
        && QMessageBox::warning(this, tr("导入方案"),
                                tr("这个方案里的流程会在你的电脑上运行这些程序：\n\n%1\n\n"
                                   "只导入来源可信的方案。确定导入吗？").arg(programs.join('\n')),
                                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel)
               != QMessageBox::Yes)
        return;

    QStringList errors;
    // completeBaseName：文件名去掉最后的扩展名，boot5.json → boot5。文件里没写方案名字时用它
    const int index = m_profiles->importProfile(document.object(), QFileInfo(path).completeBaseName(), &errors);
    if (index < 0) {
        QMessageBox::warning(this, tr("导入失败"), errors.join('\n'));
        return;
    }
    if (!confirmStop(tr("切换到导入的方案"))) {
        QMessageBox::information(this, tr("已导入"),
                                 tr("已导入为方案「%1」，在上面的下拉框里可以换过去").arg(m_profiles->at(index).name));
        return;
    }
    switchProfile(index);
}

void FlowPanel::exportProfile()
{
    const QString name = m_profiles->currentName();
    const QString path = QFileDialog::getSaveFileName(this, tr("导出方案"), name + QStringLiteral(".json"),
                                                      tr("方案 (*.json)"));
    if (path.isEmpty())
        return;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        QMessageBox::warning(this, tr("导出失败"), tr("无法写入文件：%1").arg(file.errorString()));
        return;
    }
    file.write(prettyJson(m_profiles->exportProfile(m_profiles->currentIndex())).toUtf8());
}
