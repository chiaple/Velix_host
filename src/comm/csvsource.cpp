#include "comm/csvsource.h"

#include <QFile>
#include <QFileInfo>

bool CsvSource::load(const QString &path, QString *error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = file.errorString();
        return false;
    }
    CsvImport::Result parsed;
    if (!CsvImport::read(&file, &parsed, error)) return false;
    m_data = std::move(parsed);
    m_path = path;
    return true;
}

void CsvSource::start(double intervalUs)
{
    m_data.intervalUs = intervalUs;
    m_open = true;
    emit opened();
    emit dataReady(m_data);
}

void CsvSource::close()
{
    if (!m_open) return;
    m_open = false;
    emit closed();
}

qint64 CsvSource::write(const QByteArray &)
{
    emit errorOccurred(tr("CSV 文件为只读数据，不能发送命令"));
    return -1;
}

QString CsvSource::description() const
{
    return tr("CSV 文件 %1").arg(QFileInfo(m_path).fileName());
}
