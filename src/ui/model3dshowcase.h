#pragma once

class QWidget;

// 工作台和侧边栏都收起时，中间空白处放一个自动旋转的 3D 模型展示。
// 工厂只返回 QWidget，不把内部的 Model3DView 暴露出去；实现在 attitudetile.cpp 里，
// 和姿态控件共用同一套渲染 / 模型 / 特效。
QWidget *createModel3DShowcase(QWidget *parent = nullptr);
