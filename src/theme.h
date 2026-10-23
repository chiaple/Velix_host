#pragma once

class QApplication;
class QWidget;

// 全局外观：Fusion 风格 + 深色调色板 + style/dark.qss 样式表。
// namespace 把相关的函数归到一组，调用时写 Theme::apply(...)
namespace Theme {

void apply(QApplication &app);

// 样式表里用到了控件属性(比如 [connected="true"])，代码改了属性之后
// 样式不会自动刷新，要调这个函数让它重新套一遍样式
void repolish(QWidget *widget);

} // namespace Theme
