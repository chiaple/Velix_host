#include "ai/secretstore.h"

#include <QObject>

#if defined(Q_OS_WIN)
#include <windows.h>
#include <wincred.h>
#elif defined(Q_OS_MACOS)
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#endif

namespace Ai::SecretStore {

namespace {

// macOS 钥匙串条目的「服务」；「账户」是调用方给的名字。Windows 凭据的「目标」直接用名字
[[maybe_unused]] const QString kService = QStringLiteral("Velix");

} // namespace

#if defined(Q_OS_WIN)

namespace {

std::wstring targetName(const QString &name)
{
    return name.toStdWString();  // 调用方给的名字已经带了程序名(见 Config::apiKeySecretName)
}

} // namespace

bool available()
{
    return true;
}

bool preferred()
{
    return true;  // 凭据管理器按 Windows 用户账户认人，不看程序签名，读的时候不弹窗
}

bool exists(const QString &name)
{
    return read(name, nullptr);
}

bool write(const QString &name, const QString &secret, QString *error)
{
    const std::wstring target = targetName(name);
    const QByteArray blob = secret.toUtf8();
    CREDENTIALW credential{};
    credential.Type = CRED_TYPE_GENERIC;
    credential.TargetName = const_cast<LPWSTR>(target.c_str());
    credential.CredentialBlobSize = DWORD(blob.size());
    credential.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char *>(blob.constData()));
    credential.Persist = CRED_PERSIST_LOCAL_MACHINE;  // 只存在这台电脑上，不随账户漫游
    if (CredWriteW(&credential, 0))
        return true;
    if (error)
        *error = QObject::tr("写入 Windows 凭据管理器失败(错误码 %1)").arg(GetLastError());
    return false;
}

bool read(const QString &name, QString *secret)
{
    const std::wstring target = targetName(name);
    PCREDENTIALW credential = nullptr;
    if (!CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &credential))
        return false;
    if (secret)
        *secret = QString::fromUtf8(reinterpret_cast<const char *>(credential->CredentialBlob),
                                    int(credential->CredentialBlobSize));
    CredFree(credential);
    return true;
}

bool remove(const QString &name)
{
    const std::wstring target = targetName(name);
    return CredDeleteW(target.c_str(), CRED_TYPE_GENERIC, 0) || GetLastError() == ERROR_NOT_FOUND;
}

#elif defined(Q_OS_MACOS)

namespace {

// 查询 / 删除钥匙串条目用的条件：通用密码、服务 Velix、账户 name。CFRelease 由调用方负责
CFMutableDictionaryRef makeQuery(const QString &name)
{
    CFMutableDictionaryRef query = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
                                                             &kCFTypeDictionaryValueCallBacks);
    CFStringRef service = kService.toCFString();
    CFStringRef account = name.toCFString();
    CFDictionarySetValue(query, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(query, kSecAttrService, service);
    CFDictionarySetValue(query, kSecAttrAccount, account);
    CFRelease(service);
    CFRelease(account);
    return query;
}

} // namespace

bool available()
{
    return true;
}

bool preferred()
{
    return false;  // 本地签名的程序每次升级都会被当成新程序，读钥匙串要弹窗输密码
}

bool exists(const QString &name)
{
    // 不要 kSecReturnData：只查条目在不在，不读密码内容，不触发授权弹窗
    CFMutableDictionaryRef query = makeQuery(name);
    CFDictionarySetValue(query, kSecMatchLimit, kSecMatchLimitOne);
    const OSStatus status = SecItemCopyMatching(query, nullptr);
    CFRelease(query);
    return status == errSecSuccess;
}

bool write(const QString &name, const QString &secret, QString *error)
{
    CFMutableDictionaryRef query = makeQuery(name);
    CFDataRef data = secret.toUtf8().toCFData();
    // 已有就更新，没有就新建
    CFMutableDictionaryRef update = CFDictionaryCreateMutable(kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks,
                                                              &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(update, kSecValueData, data);
    OSStatus status = SecItemUpdate(query, update);
    if (status == errSecItemNotFound) {
        CFDictionarySetValue(query, kSecValueData, data);
        status = SecItemAdd(query, nullptr);
    }
    CFRelease(update);
    CFRelease(data);
    CFRelease(query);
    if (status == errSecSuccess)
        return true;
    if (error)
        *error = QObject::tr("写入 macOS 钥匙串失败(错误码 %1)").arg(int(status));
    return false;
}

bool read(const QString &name, QString *secret)
{
    CFMutableDictionaryRef query = makeQuery(name);
    CFDictionarySetValue(query, kSecReturnData, kCFBooleanTrue);
    CFDictionarySetValue(query, kSecMatchLimit, kSecMatchLimitOne);
    CFTypeRef result = nullptr;
    const OSStatus status = SecItemCopyMatching(query, &result);
    CFRelease(query);
    if (status != errSecSuccess || !result)
        return false;
    if (secret)
        *secret = QString::fromUtf8(QByteArray::fromCFData(static_cast<CFDataRef>(result)));
    CFRelease(result);
    return true;
}

bool remove(const QString &name)
{
    CFMutableDictionaryRef query = makeQuery(name);
    const OSStatus status = SecItemDelete(query);
    CFRelease(query);
    return status == errSecSuccess || status == errSecItemNotFound;
}

#else

bool available()
{
    return false;
}

bool preferred()
{
    return false;
}

bool exists(const QString &)
{
    return false;
}

bool write(const QString &, const QString &, QString *error)
{
    if (error)
        *error = QObject::tr("当前系统不支持系统凭据库");
    return false;
}

bool read(const QString &, QString *)
{
    return false;
}

bool remove(const QString &)
{
    return true;
}

#endif

} // namespace Ai::SecretStore
