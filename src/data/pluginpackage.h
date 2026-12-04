#pragma once

#include <QByteArray>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

// 插件安装包 .vxplugin：一个 JSON 文件，里面是清单和各平台编好的库。
//
//   {
//     "velixPlugin": 1,
//     "manifest": {"id": "acme-led", "name": "LED 指示灯", "version": "1.0.0", "author": "Acme",
//                  "description": "…", "apiVersion": 2, "permissions": ["readChannels", "sendCommands"]},
//     "binaries": {"macos-arm64": {"file": "libled.dylib", "encoding": "hex", "data": "…"},
//                  "windows-x86_64": {"file": "led.dll", "encoding": "base64", "data": "…"}}
//   }
//
// 平台名是「系统-架构」：macos / windows / linux 加 arm64 / x86_64，macOS 还可以写 macos-universal。
// data 用 hex(SDK 的打包脚本只用 CMake 就能生成)或 base64。
//
// 安装：解出当前平台的库和清单，放进插件文件夹下的 .pending/<id>/，下次启动时(加载插件之前)换到
// <id>/ 里。卸载也是记下来，下次启动时删：Windows 上已经加载的库删不掉
namespace PluginPackage {

struct Manifest
{
    QString id;  // 文件夹名：小写字母、数字、-、.
    QString name;
    QString version;
    QString author;
    QString description;
    int apiVersion = 0;
    QStringList permissions;  // readChannels / sendCommands / readFiles / network …(只给用户看)
};

struct Package
{
    Manifest manifest;
    QStringList platforms;  // 包里有哪些平台
    QString fileName;       // 当前平台的库文件名；空 = 没有这个平台的
    QByteArray library;
};

QString currentPlatform();  // 比如 "macos-arm64"
// 权限的显示名(未知的原样显示)
QString permissionLabel(const QString &permission);

bool parse(const QString &path, Package *package, QString *error);
bool parseData(const QByteArray &json, Package *package, QString *error);

// 装进 root(插件文件夹)：下次启动生效。替换同 id 的旧版本
bool install(const QString &root, const Package &package, QString *error);
// 记下要卸载 root 下的 id，下次启动时删
void scheduleUninstall(const QString &root, const QString &id);
// 启动时、加载插件之前调：做完上次记下的安装、卸载
void applyPending(const QString &root);

struct Installed
{
    Manifest manifest;
    QString folder;
    bool pendingInstall = false;    // 已装好新版本，重启后生效
    bool pendingUninstall = false;  // 已卸载，重启后删除
};
// root 下装了哪些安装包(包括等待重启的)
QList<Installed> installed(const QString &root);

} // namespace PluginPackage
