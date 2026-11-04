#pragma once

#include "comm/datasource.h"
#include "data/csvimport.h"

// CSV 文件是只读数据源；载入后保持打开状态，直到用户断开或切换连接方式。
class CsvSource : public DataSource
{
    Q_OBJECT
public:
    using DataSource::DataSource;
    bool load(const QString &path, QString *error);
    void start(double intervalUs);
    void close() override;
    bool isOpen() const override { return m_open; }
    qint64 write(const QByteArray &) override;
    QString description() const override;
    const CsvImport::Result &data() const { return m_data; }

signals:
    void dataReady(const CsvImport::Result &data);

private:
    CsvImport::Result m_data;
    QString m_path;
    bool m_open = false;
};
