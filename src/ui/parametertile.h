#pragma once

#include <functional>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QStringList>

#include "data/channelstore.h"
#include "ui/tile.h"

struct ModbusConfig;
class ChannelStore;
class QGraphicsOpacityEffect;
class QMenu;
class QLabel;
class QLineEdit;
class QScrollBar;
class QTableWidget;
class QTimer;
class QVariantAnimation;
class TopGlass;

// 参数表：一张表，每行一个通道，显示当前值；双击「当前值」那一格填要写的数，回车(或点别处)，
// 按命令模板发给设备。命令模板默认 "W ${name} ${value}"，Modbus 连接直接认(写保持寄存器 / 线圈)；
// 别的设备改成自己的写法，比如 "SET ${name}=${value}"。${name} 是设备给的通道名(#CH 里的，不是用户改的别名)。
//
// 列：名称、通道(设备里的位置)、当前值、单位、备注。表格下面那一行「写其他参数」管不在表里的参数。
// 「备注」一列双击就能写(40001 是电机转速这种)，按设备给的名字记，存进布局；写命令不受它影响。
//
// 名字和 ✕ 平时不显示，整块地方给表格：鼠标在顶上停 0.5 秒才跟一条渐变毛玻璃一起淡入
// (玻璃是底下那一条抓下来糊掉的，跟视频控件顶部一样)，挪到表格中间又藏起来。
//
// 右键「导出当前值…」把表里的参数存成文件，「从文件写入…」把文件里的一组参数一条条发给设备：
// 调好的参数存一份，换板子、恢复出厂后一次写回去
class ParameterTile : public Tile
{
    Q_OBJECT

public:
    ParameterTile(const QString &title, ChannelStore *store, QWidget *parent = nullptr);

    std::function<ModbusConfig()> activeModbusConfig;
    QString typeName() const override { return QStringLiteral("params"); }
    QSize defaultGridSize() const override { return {100, 60}; }
    QSize minimumGridSize() const override { return {60, 30}; }

    // 表里列哪些通道(按数据中心里的编号)。showAll：全部通道，以后新出现的也列
    QList<int> rows() const;
    // 按模板填好要发的命令(不带行尾)
    QString commandFor(const QString &name, const QString &value) const;
    QString note(const QString &name) const { return m_notes.value(name); }
    // 参数文件：{"velixParams": 1, "params": [{"name": "Kp", "value": 1.5}, ...]}
    QJsonObject exportValues() const;
    // 文件里的每个参数要发的命令(带行尾)。文件格式不对返回空，原因写进 error
    QList<QByteArray> commandsFromFile(const QJsonObject &file, QString *error) const;
    // 当前值怎么显示：十进制，或者十六进制 / 二进制(整数才这样显示，Modscan 看寄存器位的习惯)
    enum class Format { Decimal = 0, Hex = 1, Binary = 2 };
    static QString formatValue(double value, Format format, int decimals);
    void refresh();  // 按现在的通道重新列表 / 刷新当前值(定时器调；测试直接调)

    // 右键表头弹出的菜单里放哪些项(现在是「恢复默认列宽」)。单独拿出来，测试不用真的弹菜单
    // (macOS 上是系统原生菜单，测试里拿不到)
    void fillHeaderMenu(QMenu *menu);

protected:
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void channelRemoved(int index) override;
    void channelInserted(int index) override;
    QJsonObject saveSettings() const override;
    void loadSettings(const QJsonObject &settings) override;
    void openSettings() override;
    void fillContextMenu(QMenu *menu) override;
    // 名字和 ✕ 平时不显示：表格从控件顶上开始，鼠标在顶上停半秒才出来(见构造函数里的 setChromeRevealDelay)
    ChromeMode defaultTitleMode() const override { return ChromeMode::Hover; }
    // 顶上那条渐变毛玻璃跟着名字、✕ 一起淡入淡出
    void chromeOpacityChanged(double opacity) override;

private:
    void rebuild();               // 通道变了：整张表重新列
    void filterRows();
    void writeValue(int row, const QString &value);  // 用户在当前值那一格填完：按模板发出去
    void updateTopGlass();        // 顶上那条渐变毛玻璃显不显示、多不透明
    void refreshTopGlass();       // 底下那一条抓成图糊掉，玻璃才有"糊"的效果
    QString deviceName(int channel) const;
    QString nameText(const ChannelStore::Channel &channel) const;  // 「参数」那一格：还没起名的写「未命名」
    void exportToFile();
    void writeFromFile();

    ChannelStore *m_store;
    QTableWidget *m_table;
    QScrollBar *m_vScroll = nullptr;
    void placeVerticalScrollBar();
    QLineEdit *m_search;
    QLabel *m_status;
    QWidget *m_direct = nullptr;
    QLineEdit *m_directAddress = nullptr;
    QLineEdit *m_directValue = nullptr;
    void writeDirect();
    void refreshOtherRow();
    QTimer *m_timer;
    QWidget *m_content = nullptr;
    QWidget *m_searchBar = nullptr;
    QVariantAnimation *m_searchAnim = nullptr;
    QTimer *m_searchHideTimer = nullptr;
    bool m_searchOpen = false;
    bool topBarHasText() const;
    void setSearchBarOpen(bool open);
    // 顶上那条渐变毛玻璃：跟名字、✕ 一起淡入淡出，遮住压在表格上的那一条
    TopGlass *m_topGlass = nullptr;
    QGraphicsOpacityEffect *m_topGlassEffect = nullptr;
    QTimer *m_glassTimer = nullptr;  // 玻璃显示着的时候，隔一会儿重新糊一张底下的

    bool m_showAll = true;
    QList<int> m_channels;  // 不是 showAll 时列哪些
    QString m_template = QStringLiteral("W ${name} ${value}");
    QByteArray m_lineEnding = "\r\n";
    int m_decimals = 3;
    bool m_showNote = false;  // 备注列默认隐藏，可右键表头或设置开关
    // 列宽：用户拖过就记下来(存进布局)；没拖过时最后一列占剩下的地方，跟着控件变宽变窄
    QList<int> m_columnWidths;
    bool m_applyingWidths = false;
    void setNoteColumnVisible(bool visible);
    void applyColumnWidths();
    void fitColumnWidths(int changed = -1, int oldSize = -1);
    bool eventFilter(QObject *watched, QEvent *event) override;  // 表格变宽变窄与顶部滚轮呼出搜索
    Format m_format = Format::Decimal;
    QHash<QString, QString> m_notes;  // 设备给的名字 → 备注
    QList<int> m_listed;
    QStringList m_listedNames;  // 列的时候每行设备给的名字：设备后来改了名(#CH 晚到)，备注要按新名字重新取  // 表里现在列着的(每行对应的通道)，没变就只刷新值
};
