#pragma once

class QCoreApplication;

// Qt 自带按钮(对话框底部、QMessageBox 里的 OK / Cancel / Yes / No …)的文字换成中文。
// 这些字是 Qt 用 tr 取的，装一个只认这几句的翻译器就全程序统一，不用每个对话框自己 setText。
// 不依赖 Qt 带的 qtbase_zh_CN.qm，打包时也不用多带文件
namespace StandardButtonText {

void install(QCoreApplication &app);

}  // namespace StandardButtonText
