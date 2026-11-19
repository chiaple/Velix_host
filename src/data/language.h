#pragma once

#include <QList>
#include <QString>

class QCoreApplication;

// 界面语言。源码里的文字都是中文(tr("…"))，换语言时装一个翻译器，按中文原文查翻译表。
// 一种语言就是一个翻译表文件 <代码>.json：{"@name": "English", "中文原文": "译文", …}，没翻的留空显示中文。
// 内置的在 assets/i18n/(tools/i18n.py 从源码更新)；用户自己放进数据文件夹 i18n/ 里的也认，不用重新编译。
// 换语言要重启程序才生效：界面都是代码搭的，建好以后不会自己换字
namespace Language {

inline constexpr char kChinese[] = "zh";

struct Entry
{
    QString code;  // 文件名去掉 .json，比如 "en"
    QString name;  // 翻译表里的 "@name"，用那种语言自己的写法，比如 "English"
    QString path;  // 翻译表文件(中文没有)
};

// 能选的语言：中文排第一，然后是内置的、用户文件夹里的(同一个代码用户的优先)
QList<Entry> available();
QString userFolder();  // 用户自己放翻译表的文件夹

QString current();  // 设置里存的语言代码，没存过或者那个翻译表没了是中文
void setCurrent(const QString &code);

// 程序启动时调：按 current() 装翻译器。返回装上了几条翻译(中文是 0)
int install(QCoreApplication &app);
// 装指定的翻译表文件(测试用)
int installTable(QCoreApplication &app, const QString &tablePath);

}  // namespace Language
