#pragma once

#include <QString>

namespace Ai {

// 系统凭据库：Windows 凭据管理器、macOS 钥匙串。Linux 没有统一可用的，available() 返回 false。
//
// 只在 Windows 上用来存 API Key(preferred())：macOS 钥匙串按程序签名认人，我们的程序是本地签名，
// 每次编译 / 升级签名都会变，读的时候系统都要弹窗让用户输入登录密码。macOS 上只用它读出、删除旧版本存过的 Key
namespace SecretStore {

bool available();
bool preferred();  // 新的 Key 存不存进凭据库
// 有没有这条记录：只查有没有，不读内容(macOS 上不会弹窗)
bool exists(const QString &name);
// 写入(已有就覆盖)；失败返回 false，error 写原因
bool write(const QString &name, const QString &secret, QString *error = nullptr);
// 读出；没有或读不出返回 false
bool read(const QString &name, QString *secret);
// 删除；本来就没有也算成功
bool remove(const QString &name);

} // namespace SecretStore
} // namespace Ai
