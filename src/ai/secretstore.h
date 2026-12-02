#pragma once

#include <QString>

namespace Ai {

// API Key 这类密钥存进系统的凭据库：Windows 凭据管理器、macOS 钥匙串。
// 其他系统(Linux)没有统一可用的凭据库，available() 返回 false，调用方退回存在本机设置里。
namespace SecretStore {

bool available();
// 写入(已有就覆盖)；失败返回 false，error 写原因
bool write(const QString &name, const QString &secret, QString *error = nullptr);
// 读出；没有或读不出返回 false
bool read(const QString &name, QString *secret);
// 删除；本来就没有也算成功
bool remove(const QString &name);

} // namespace SecretStore
} // namespace Ai
