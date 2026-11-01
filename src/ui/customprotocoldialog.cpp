#include "ui/customprotocoldialog.h"

#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QJsonDocument>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QVBoxLayout>

#include "comm/customprotocolstore.h"

namespace {

// 第一次打开、还没有任何协议时给一个能直接改的例子
const char kExample[] = R"([
  {
    "version": 1,
    "name": "示例协议",
    "header": "AA 55",
    "length": { "mode": "fixed", "frame": 4 },
    "fields": [
      { "name": "电压", "unit": "V", "type": "u16", "offset": 2, "endian": "little", "scale": 0.001 }
    ],
    "checksum": { "type": "none" }
  }
]
)";

} // namespace

CustomProtocolDialog::CustomProtocolDialog(const QJsonArray &protocols, QWidget *parent)
    : QDialog(parent)
    , m_editor(new QPlainTextEdit(this))
    , m_error(new QLabel(this))
    , m_protocols(protocols)
{
    setWindowTitle(tr("自定义协议"));

    auto *hint = new QLabel(tr("用 JSON 数组描述一个或多个协议；保存前会检查格式。\n"
                               "格式说明见 docs/custom-protocol.md；协议暂时存在本机设置里，"
                               "跟 .velix 一起导出的功能下一步做。"),
                            this);
    hint->setProperty("role", "hint");
    hint->setWordWrap(true);

    m_editor->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    m_editor->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_editor->setTabStopDistance(32);
    if (protocols.isEmpty())
        m_editor->setPlainText(QString::fromUtf8(kExample));
    else
        m_editor->setPlainText(QString::fromUtf8(QJsonDocument(protocols).toJson(QJsonDocument::Indented)));

    m_error->setProperty("role", "hint");
    m_error->setProperty("error", true);
    m_error->setWordWrap(true);
    m_error->hide();

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
    buttons->button(QDialogButtonBox::Save)->setText(tr("保存"));
    buttons->button(QDialogButtonBox::Cancel)->setText(tr("取消"));
    connect(buttons, &QDialogButtonBox::accepted, this, &CustomProtocolDialog::save);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

    auto *layout = new QVBoxLayout(this);
    layout->addWidget(hint);
    layout->addWidget(m_editor, 1);
    layout->addWidget(m_error);
    layout->addWidget(buttons);
    resize(760, 560);
}

void CustomProtocolDialog::save()
{
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(m_editor->toPlainText().toUtf8(), &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        showError(tr("JSON 有错：%1（第 %2 个字符）")
                      .arg(parseError.errorString())
                      .arg(parseError.offset));
        return;
    }
    if (!document.isArray()) {
        showError(tr("最外层要是一个 JSON 数组：[ { ... }, { ... } ]"));
        return;
    }

    // 用真正的存储类检查一遍：名字不能重复、字段/校验不能越界……
    CustomProtocolStore store;
    QString error;
    if (!store.fromJson(document.array(), &error)) {
        showError(error);
        return;
    }

    // 存规范化的版本（名字去掉首尾空格、字段补全默认值），下次打开格式一致
    m_protocols = store.toJson();
    m_error->hide();
    accept();
}

void CustomProtocolDialog::showError(const QString &message)
{
    m_error->setText(message);
    m_error->show();
    m_editor->setFocus();
}
