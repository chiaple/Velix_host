#pragma once

#include <QMessageAuthenticationCode>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QString>

namespace RemoteAccess {
inline QString generate()
{
    QByteArray bytes(32, Qt::Uninitialized);
    for (char &byte : bytes)
        byte = char(QRandomGenerator::system()->bounded(256));
    return QString::fromLatin1(bytes.toHex());
}

inline bool valid(const QString &key)
{
    static const QRegularExpression pattern("^[0-9a-f]{64}$");
    return key.size() == 64 && pattern.match(key).hasMatch();
}

// 直连和 MCP 只使用派生凭据。抓取局域网 Bearer 不能取得中转使用的主密钥。
inline QString directToken(const QString &key)
{
    if (!valid(key)) return key; // 旧版直连令牌及已经派生的凭据
    const auto mac = QMessageAuthenticationCode::hash("Velix direct v1/bearer",
                        QByteArray::fromHex(key.toLatin1()), QCryptographicHash::Sha256);
    return "vx1_" + QString::fromLatin1(mac.toHex());
}
} // namespace RemoteAccess
