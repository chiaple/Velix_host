#include "ui/transferoptionseditor.h"

#include <QComboBox>
#include <QFormLayout>
#include <QSpinBox>

TransferOptionsEditor::TransferOptionsEditor(QWidget *parent)
    : QWidget(parent)
    , m_form(new QFormLayout(this))
    , m_protocol(new QComboBox(this))
    , m_handshake(new QSpinBox(this))
    , m_chunk(new QSpinBox(this))
    , m_interval(new QSpinBox(this))
{
    m_protocol->addItem(tr("YMODEM"), int(TransferOptions::Protocol::Ymodem));
    m_protocol->addItem(tr("XMODEM-1K"), int(TransferOptions::Protocol::Xmodem1K));
    m_protocol->addItem(tr("XMODEM"), int(TransferOptions::Protocol::Xmodem));
    m_protocol->addItem(tr("原样发送"), int(TransferOptions::Protocol::Raw));
    m_protocol->setToolTip(tr("设备进入接收状态后一直发 'C'：用 XMODEM 或 YMODEM\n"
                              "设备直接收原始字节：用原样发送"));

    m_handshake->setRange(1, 600);
    m_handshake->setSuffix(tr(" 秒"));
    m_handshake->setToolTip(tr("开始传之前最多等多久接收方发 'C'"));
    m_chunk->setRange(1, 65536);
    m_chunk->setSuffix(tr(" 字节"));
    m_interval->setRange(0, 10000);
    m_interval->setSuffix(QStringLiteral(" ms"));
    m_interval->setToolTip(tr("设备处理不过来(比如要写 Flash)时调大"));

    m_form->setContentsMargins(0, 0, 0, 0);
    m_form->addRow(tr("传输方式"), m_protocol);
    m_form->addRow(tr("等接收方"), m_handshake);
    m_form->addRow(tr("每块"), m_chunk);
    m_form->addRow(tr("块间隔"), m_interval);

    connect(m_protocol, &QComboBox::currentIndexChanged, this, &TransferOptionsEditor::refresh);
    for (QSpinBox *spin : {m_handshake, m_chunk, m_interval})
        connect(spin, &QSpinBox::valueChanged, this, &TransferOptionsEditor::changed);

    setValue(TransferOptions());
}

void TransferOptionsEditor::setValue(const TransferOptions &options)
{
    m_protocol->setCurrentIndex(qMax(0, m_protocol->findData(int(options.protocol))));
    m_handshake->setValue(qMax(1, options.handshakeTimeoutMs / 1000));
    m_chunk->setValue(options.chunkSize);
    m_interval->setValue(options.intervalMs);
    refresh();
}

TransferOptions TransferOptionsEditor::value() const
{
    TransferOptions options;
    options.protocol = TransferOptions::Protocol(m_protocol->currentData().toInt());
    options.handshakeTimeoutMs = m_handshake->value() * 1000;
    options.chunkSize = m_chunk->value();
    options.intervalMs = m_interval->value();
    return options;
}

void TransferOptionsEditor::refresh()
{
    const bool raw = TransferOptions::Protocol(m_protocol->currentData().toInt()) == TransferOptions::Protocol::Raw;
    m_form->setRowVisible(m_handshake, !raw);
    m_form->setRowVisible(m_chunk, raw);
    m_form->setRowVisible(m_interval, raw);
    emit changed();
}
