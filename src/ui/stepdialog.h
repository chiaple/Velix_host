#pragma once

#include <QDialog>
#include <QJsonObject>
#include <QList>

#include <functional>

#include "automation/flow.h"
#include "comm/modbus.h"
#include "automation/variables.h"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QDialogButtonBox;
class QFormLayout;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QSpinBox;
class CheckGroupEditor;
class ChecksumSettingsEditor;
class CommandStore;
class FileStore;
class MatchEditor;
class ModbusCommandEditor;
class SoundPlayer;
class TransferOptionsEditor;
class FileScopeEditor;
class FolderCombo;

// 修改流程里的一步。步骤类型在打开前就定了(添加时从菜单里选的)，这里只显示这种类型要填的项：
//   发送：直接写内容(文本 / 十六进制、行尾)，或者选指令台里的指令
//   等待：取值 + 条件、超时、重试、重试时重发、超时后怎么办
//   延时：多少毫秒
//   判断：取值 + 条件(分支里的步骤在流程编辑窗口里加)
//   日志 / 返回 / 调用子流程
//   传输：选文件区里的文件(或者一个变量，变量的值是文件名)，用它设好的传输方式，或者这一步单独指定
//   提示音：选内置的或导入的声音、放一遍还是循环几秒，可以试听
//   循环：几遍 / 直到满足某个条件(循环里的步骤在流程编辑窗口里加)
//   跳转：跳到流程里的哪一步(按备注名)
//   设变量：变量名 + 值
//   提示：提示的话，要不要等用户点「继续」
//
// 填的内容拼成配置 JSON，用引擎的 Step::fromJson 检查，有错「确定」是灰的。
// 校验只在引擎里写一份，界面不重复
class StepDialog : public QDialog
{
    Q_OBJECT

public:
    // flows：所有流程(调用子流程时选)；selfId：正在编辑的流程，不能调用自己
    StepDialog(const Automation::Step &step, const QList<Automation::Flow> &flows, const QString &selfId,
               const CommandStore *commands, const FileStore *files, const Automation::Variables &variables,
               QWidget *parent = nullptr, const QStringList &stepIds = {}, const QStringList &runtimeVariables = {});
    // stepIds：这个流程里所有写了备注名的步骤(跳转选目标)；
    // runtimeVariables：这个流程里 set / saveAs 写的变量名(插入变量、判断变量时也能选)

    Automation::Step step() const { return m_step; }
    // 「Modbus 读写」步骤的表单里列哪些测点(主窗口接到 Modbus 连接的读取列表；没设就只能填地址)
    static void setModbusPoints(std::function<QList<Modbus::Point>()> points, std::function<int()> base = {});

private:
    void refresh();
    QString refreshFileStep(const QString &previousError);
    void rebuildCallArgs(const QList<QPair<QString, QString>> &initial);
    void fillSounds(const QString &select);  // 提示音下拉框：内置的、导入的，最后是「导入…」
    QJsonObject buildJson() const;
    void buildFilePicker(const Automation::Step &step, const FileStore *files, const Automation::Variables &variables);  // 按现在填的内容拼出这一步的配置

    Automation::Step m_step;  // 一开始是传进来的那一步；判断步骤的分支原样留着
    const CommandStore *m_commands;
    QList<Automation::Flow> m_allFlows;
    QFormLayout *m_form;

    // 每种类型只建自己用到的控件，没用到的保持空指针
    QLineEdit *m_id;
    QComboBox *m_source = nullptr;   // 发送：直接写 / 用指令台里的指令
    QComboBox *m_channelAction = nullptr; // 通道发送：启动 / 停止 / 一次
    QComboBox *m_channelProfile = nullptr;
    QComboBox *m_command = nullptr;
    QLineEdit *m_content = nullptr;
    QComboBox *m_format = nullptr;
    QComboBox *m_ending = nullptr;
    QHBoxLayout *m_contentRow = nullptr;  // 内容输入框 + 「变量」按钮那一行
    Automation::Variables m_variables;  // 发送预览时把变量换成现在的值
    QLabel *m_preview = nullptr;     // 发送：实际发哪些字节
    MatchEditor *m_match = nullptr;  // 等待、判断
    CheckGroupEditor *m_more = nullptr;  // 等待、判断、循环：组合条件(第一个条件之外的)
    QLineEdit *m_expr = nullptr;     // 等待、判断、循环：JS 布尔表达式
    QLabel *m_exprNote = nullptr;
    QComboBox *m_waitKind = nullptr;  // 等待：等一行文字 / 等字节(二进制应答) / 表达式条件
    QLineEdit *m_bytes = nullptr;     // 等待：按字节等的写法(见 BytePattern)
    QLabel *m_bytesNote = nullptr;
    QSpinBox *m_timeout = nullptr;
    QSpinBox *m_retries = nullptr;
    QCheckBox *m_resend = nullptr;
    QComboBox *m_onTimeout = nullptr;
    QComboBox *m_gotoTarget = nullptr;   // 等待超时跳到哪、跳转步骤的目标(可以手打)
    QLineEdit *m_saveAs = nullptr;       // 等待、调用、运行、HTTP、脚本：存进哪个变量
    QComboBox *m_checkSource = nullptr;  // 判断、循环条件：那一行 / 变量 / 表达式
    QComboBox *m_checkVariable = nullptr;
    QSpinBox *m_times = nullptr;         // 循环
    QComboBox *m_repeatMode = nullptr;   // 循环模式：固定次数 / until / while / 遍历文件夹
    // 循环遍历文件夹：文件区的文件夹 / 电脑上的文件夹、过滤、子文件夹、变量名
    QComboBox *m_eachSource = nullptr;
    QComboBox *m_eachFolder = nullptr;
    QLineEdit *m_eachDir = nullptr;
    QHBoxLayout *m_eachDirRow = nullptr;
    QLineEdit *m_eachFilter = nullptr;
    QCheckBox *m_eachRecursive = nullptr;
    QComboBox *m_eachSort = nullptr;
    QCheckBox *m_eachRefresh = nullptr;
    QLineEdit *m_eachAs = nullptr;
    QLabel *m_eachNote = nullptr;
    // 文件操作：操作种类、目标文件夹 / 新名称、不在文件区时先导入、导入后存编号、同步含子文件夹
    const FileStore *m_files = nullptr;
    QComboBox *m_fileAction = nullptr;
    QWidget *m_fileTargetRow = nullptr;
    FolderCombo *m_fileToFolder = nullptr;
    QLineEdit *m_fileToName = nullptr;
    QLineEdit *m_tagsSet = nullptr;
    QCheckBox *m_fileImport = nullptr;
    FolderCombo *m_fileImportTo = nullptr;
    QWidget *m_fileImportRow = nullptr;
    QLineEdit *m_fileSaveAs = nullptr;
    QCheckBox *m_fileSyncSub = nullptr;
    QLabel *m_fileNote = nullptr;
    QComboBox *m_fileTarget = nullptr;
    QLineEdit *m_tagsAdd = nullptr;
    QLineEdit *m_tagsRemove = nullptr;
    QLineEdit *m_tagPrefix = nullptr;
    QComboBox *m_tagConflict = nullptr;
    QComboBox *m_setName = nullptr;      // 设变量
    QLineEdit *m_setValue = nullptr;
    QHBoxLayout *m_setValueRow = nullptr;
    QCheckBox *m_setCalc = nullptr;      // 当成算式计算
    QLabel *m_setNote = nullptr;
    QCheckBox *m_waitForUser = nullptr;  // 提示
    QSpinBox *m_ms = nullptr;        // 延时
    QLineEdit *m_message = nullptr;  // 日志、返回
    QLineEdit *m_returnValue = nullptr;  // 返回：可选返回值
    QComboBox *m_success = nullptr;  // 返回：成功 / 失败
    QComboBox *m_level = nullptr;    // 日志：在命令行里的颜色
    QComboBox *m_flow = nullptr;     // 调用
    QWidget *m_callArgsBox = nullptr;
    QFormLayout *m_callArgsForm = nullptr;
    QList<QPair<QString, QLineEdit *>> m_callArgEdits;
    ModbusCommandEditor *m_modbusEditor = nullptr;  // Modbus 读写：表单拼命令
    QLineEdit *m_modbusRequest = nullptr;            // Modbus 读写：命令(可以带 ${变量})
    QComboBox *m_onFail = nullptr;   // 调用、传输
    QComboBox *m_file = nullptr;     // 传输
    QComboBox *m_fileBy = nullptr;
    FileScopeEditor *m_fileScope = nullptr;  // 传输、校验、文件操作的查找范围(#13)
    QString fileKey() const;  // 匹配值：选的是列表项取它的数据，手写的(通配符)原样   // 传输：文件是变量时按什么找(名字和标签 / 只按标签 / 只按文件名)
    TransferOptionsEditor *m_transfer = nullptr;
    QLineEdit *m_recordFile = nullptr;      // 记录到表格：写到哪个 CSV
    QPlainTextEdit *m_columns = nullptr;    // 每行一列「列名 = 值」
    QCheckBox *m_recordTime = nullptr;
    // 运行程序 / HTTP 请求
    QLineEdit *m_program = nullptr;
    QLineEdit *m_arguments = nullptr;
    QComboBox *m_method = nullptr;
    QLineEdit *m_url = nullptr;
    QPlainTextEdit *m_headers = nullptr;  // 每行一个「名字: 值」
    QPlainTextEdit *m_body = nullptr;
    QLineEdit *m_codeAs = nullptr;
    QPlainTextEdit *m_code = nullptr;       // 运行脚本
    // 计算校验：输入来源(文件区 / 电脑上的路径 / 十六进制 / 文本)、路径或数据、算法、期望值、字节数存到哪
    QComboBox *m_checksumSource = nullptr;
    QLineEdit *m_checksumPath = nullptr;
    QHBoxLayout *m_checksumPathRow = nullptr;
    QLineEdit *m_checksumData = nullptr;
    QHBoxLayout *m_checksumDataRow = nullptr;
    ChecksumSettingsEditor *m_checksumSettings = nullptr;
    QLineEdit *m_expect = nullptr;
    QLineEdit *m_sizeAs = nullptr;
    QList<QPair<QString, QWidget *>> m_extensionArgs;  // 扩展步骤：每个参数一个输入(QLineEdit / QComboBox)
    QComboBox *m_sound = nullptr;          // 提示音
    QDoubleSpinBox *m_soundSeconds = nullptr;
    SoundPlayer *m_player = nullptr;       // 试听
    QLabel *m_error;
    QDialogButtonBox *m_buttons;
};
