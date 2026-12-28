#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QPair>
#include <QString>

#include <optional>
#include <vector>

#include "automation/check.h"
#include "automation/condition.h"
#include "automation/extractor.h"
#include "comm/checksum.h"
#include "comm/filetransfer.h"
#include "data/commandstore.h"
#include "data/filestore.h"

namespace Automation {

// 流程里的一步。不同类型用到不同的字段，没用到的保持默认值。
// 跟单片机里"一个 struct 装下所有类型的消息，用 type 区分"是一个做法
// 日志步骤预设的颜色名(level)，界面上的颜色按主题取。不在里面的只能是 "#rrggbb"
QStringList logLevels();
bool isValidLogLevel(const QString &level);

struct Step
{
    enum class Type {
        Send,    // 发送：引用指令台里的指令(command)，或者直接写内容(data)
        ChannelSend, // 控制已配置的通道发送：启动、停止、发送一次
        Wait,    // 等一行满足条件的数据，带超时和重试
        Delay,   // 延时
        If,      // 条件分支：拿"最近等到的那一行"判断，满足走 then，不满足走 else
        Log,     // 写一条运行日志
        Return,  // 结束当前流程，返回成功或失败
        Call,    // 调用子流程，拿到它的结果再决定往下走还是一起失败
        Transfer,  // 传输文件区里的一个文件(XMODEM / YMODEM / 原样发送)，传完再往下走
        Sound,     // 放提示音(比如流程完成了提醒一下)，不等声音放完就往下走
        Repeat,    // 循环：把里面的步骤执行 times 次，或者执行到 until 满足为止
        Goto,      // 跳到同一层或外层的某一步(按步骤 id 找)
        Set,       // 运行中给变量赋值，后面的步骤用 ${名字} 取
        Notify,    // 弹出提示；可以等用户点「继续」再往下走(比如"请插上下一块板子")
        Record,    // 记录到表格：往 CSV 追加一行(序列号、读到的值、结果)，产线汇总用
        Run,       // 运行程序：调电脑上的程序 / 脚本(python、bat)，等它结束，输出和退出码存进变量
        Http,      // HTTP 请求：把结果传给产线系统(MES)、从服务器取参数，响应和状态码存进变量
        Script,    // 运行脚本：一段 JavaScript，读写变量(vars.名字)、看最近一行(line)、读通道(ch)，return false 算失败
        Break,     // 跳出当前所在的最内层循环
        Continue,  // 跳过当前循环体剩余步骤，直接进入下一轮判断
        File,      // 文件操作：给文件区里的文件加 / 去标签(#13)
        Checksum,  // 计算校验：文件区文件、电脑上的文件、十六进制字节或文本算 CRC，存进变量，可核对期望值(#12)
        Extension, // 已移除的扩展步骤(#9)：只为老流程保留配置，运行时按失败处理
        Modbus,    // Modbus 读写：发一行 Modbus 命令(W06 40101 ${x}、R03 40001 2)，等应答确认；读到的值存进变量(#15)
    };

    static constexpr int kMaxRepeat = 100000;  // 循环次数上限

    Type type = Type::Log;
    QString id;  // 可选，日志里显示，方便认出是哪一步

    // Send
    QString command;  // 指令台里指令的编号；写了这个就不看下面三项
    Command inlineCommand;  // 直接写在步骤里的内容(复用指令的格式：文本 / 十六进制、行尾)
    QString channelAction = QStringLiteral("start");
    QString channelProfile;  // 空 = 旧版默认发送配置；否则是命名配置的稳定 ID

    // Wait、If、Repeat 的 until / while
    Extract extract;
    Condition condition;
    // 组合条件(Wait、If、Repeat 的 until / while)：上面这一个之外再加的条件。
    // anyCheck 为 false：全部满足才算满足(并且)；true：任一满足即可(或者)
    std::vector<Check> moreChecks;
    bool anyCheck = false;
    static constexpr int kMaxChecks = Automation::kMaxChecks;  // 一个组合里最多几个条件(含第一个)
    // 全部条件，第一个是 variable / extract / condition
    std::vector<Check> checks() const;
    bool hasLineCheck() const;     // 有看设备一行的条件
    bool hasChannelCheck() const;  // 有看通道数值的条件
    void writeMoreChecks(QJsonObject &json) const;  // 有组合条件时写 "and" / "or"
    // Wait、If、Repeat：JavaScript 布尔表达式（非空时优先按表达式求值，支持 &&、||、!、line、变量名、ch("通道")）
    QString expression;
    // If、Repeat 的 until / while：判断这个变量的值，而不是"最近等到的那一行"。空 = 判断那一行
    // Set：要赋值的变量名
    QString variable;
    // Wait / Call / Run / Http / Script：结果存进这个变量(运行中的变量)，空 = 不存
    QString saveAs;
    // Wait 的 onTimeout 为 goto 时、Goto 步骤：跳到 id 是这个的步骤
    QString gotoTarget;
    // Wait：按字节等(见 BytePattern)，比如 "79 | 1F"、"AA 55 ${speed:i16le} ??"。空 = 按行等(上面的 extract + condition 或 expression)。
    // 等到的那段写成 "AA 55 01 00" 当成"最近等到的一行"，后面的判断、saveAs 都拿它
    QString bytes;
    // Wait
    int timeoutMs = 1000;
    int retries = 0;            // 超时后再等几次
    bool resendOnRetry = false;  // 重试前把上一次发送的内容再发一遍
    bool continueOnTimeout = false;  // 次数用完：false 流程失败，true 记一笔接着往下走(gotoTarget 不空就跳过去)

    // Delay
    int ms = 0;

    // If：两个分支里可以再放任意步骤(包括 if、call)。
    // 用 std::vector 而不是 QList：Step 里面装 Step 的列表，这时 Step 还没定义完，
    // C++17 起 std::vector 明确允许这样用
    std::vector<Step> thenSteps;
    std::vector<Step> elseSteps;

    // Repeat：执行几次(0 = 不限次数，这时必须有 until 或 while)；
    // hasUntil：每执行完一遍判断一次，满足就结束；whileMode：每遍开始前判断一次，满足才继续执行
    int times = 0;
    bool hasUntil = false;
    bool whileMode = false;
    std::vector<Step> repeatSteps;
    // Repeat 的「遍历文件夹」(#13)：forEach 为 true 时不看 times / until / while，文件夹里每个匹配的文件执行一遍。
    // forEachDisk：false 是文件区的文件夹(「主控/Flash」，空 = 未分类)，true 是电脑上的文件夹；都可以带 ${变量}。
    // forEachFilter：文件名通配符，多个用 ; 或空格隔开(*.bin;*.hex)，空 = 全部。
    // 每一遍给变量赋值(forEachAs 默认 F)：F 文件编号(文件区)或完整路径(电脑上)、F_NAME 名称、F_PATH 本机路径、
    // F_SIZE 字节数、F_INDEX 第几个(从 1 数)、F_EXT 扩展名(不带点)、F_MTIME 修改时间(yyyy-MM-dd HH:mm:ss)。
    // forEachSort：name(按名称，默认)、name_desc、oldest(先旧后新)、newest(先新后旧)。
    // 文件区的在线 / 关联本机目录文件夹可以先刷新(fileRefresh，同上)
    bool forEach = false;
    bool forEachDisk = false;
    QString forEachFolder;
    QString forEachFilter;
    bool forEachRecursive = false;
    QString forEachAs = QStringLiteral("F");
    QString forEachSort = QStringLiteral("name");
    QStringList forEachVariables() const;  // 遍历时赋值的变量名

    // Set：赋的值，可以带 ${别的变量}；Return：可选返回值（供调用方 saveAs 接收）
    QString value;
    // Set：value 当成算式(JavaScript)算出结果再存。变量名直接当名字用(N + 1)，ch("通道名") 取通道最新值，
    // ${N} 的写法也照样先换成值。没勾时 value 是普通文字(${N}+1 得到的是文字 5+1)
    bool calc = false;

    // Notify：true = 弹窗等用户点「继续」才往下走(点「停止」流程就取消)；false = 弹出来就接着往下走
    bool waitForUser = false;

    // Log、Return、Notify
    QString message;
    // Log：这一行在命令行里用什么颜色。空 = 默认(自动化日志的颜色)；预设的见 logLevels()
    // ("success" 绿、"error" 红、"warning" 橙、"blue"、"cyan"、"purple"、"pink"、"gray")，也可以写 "#rrggbb" 自定义
    QString level;
    // Return
    bool success = true;

    // Call
    QString flow;
    QList<QPair<QString, QString>> callArgs;  // 传给子流程的参数：(参数名, 值表达式，支持 ${变量})
    bool continueOnFail = false;  // 子流程失败了：false 一起失败，true 记一笔接着往下走(Transfer 也用)

    // Sound：引擎只说"放哪个、放多久"，真正放声音的是界面(SoundPlayer)
    QString sound = QStringLiteral("done");  // 内置的(done、error、notice、alarm、chime)，或者用户导入的文件名
    int durationMs = 0;                      // 0：放一遍；大于 0：循环放这么久再停
    static constexpr int kMaxSoundMs = 600000;  // 最长 10 分钟

    // Transfer
    QString file;                     // 文件区里文件的编号、名字或标签
    FileStore::Match fileBy = FileStore::Match::Any;  // 只按名字 / 只按标签找；不写两种都找
    // Transfer、Checksum(文件区的文件)、File 的查找范围(#13)：fileScoped 时只在 fileFolder(可带 ${变量}，空 = 未分类)里找，
    // fileSubfolders 连同子文件夹；file 可以写通配符(*.bin)；fileNewest 匹配到多个时取修改时间最新的。
    // fileRefresh：使用前先刷新在线 / 关联本机目录的文件夹；fileDownload：在线文件本机没有副本时先下载(默认开)
    bool fileCaseSensitive = true;  // 由引用的全局变量决定，仅运行时使用
    bool fileScoped = false;
    QString fileFolder;
    bool fileSubfolders = false;
    bool fileNewest = false;
    bool fileRefresh = false;
    bool fileDownload = true;
    FileStore::Scope fileScope(const QString &expandedFolder) const;
    bool ownTransferOptions = false;  // false：用文件区里给这个文件设好的传输方式
    TransferOptions transferOptions;  // ownTransferOptions 为 true 时用这个

    // Record：写到哪个 CSV(file，可以带 ${变量}；不是完整路径就放在日志文件夹的「测试记录」里)、每列的名字和值
    QList<QPair<QString, QString>> columns;  // (列名, 值)，值可以写 ${变量}
    bool recordTime = true;                  // 第一列自动写时间

    // Run：程序、参数(每个都可以带 ${变量})；Http：方法、地址、请求头、内容。
    // 两种都用 timeoutMs(0 = 不限)、saveAs(输出 / 响应存进这个变量)、codeAs(退出码 / HTTP 状态码)、continueOnFail
    QString program;
    QStringList arguments;
    QString method = QStringLiteral("GET");
    QString url;
    QList<QPair<QString, QString>> headers;
    QString body;
    QString codeAs;
    // Script：代码。里面不用 ${变量}(会跟 JavaScript 的模板字符串打架)，用 vars.名字
    QString code;

    // File(#13)：对文件区里的文件 file(编号、名称、标签或本机路径，可带 ${变量})做 fileAction。现在只有 "tag"：
    // 先去掉 tagsRemove 里的和以 tagRemovePrefix 开头的标签，再加上 tagsAdd 里的(都可带 ${变量})。
    // 要加的标签已经在别的文件上时按 tagConflict：报错 / 跳过这个标签 / 从那个文件挪过来
    enum class TagConflict { Fail, Skip, Move, Suffix };
    QString fileAction = QStringLiteral("tag");
    QStringList tagsAdd;
    QStringList tagsRemove;
    QString tagRemovePrefix;
    TagConflict tagConflict = TagConflict::Fail;
    // 其余文件操作(#13 阶段 4、5)：
    //   tag：tagsSet 不空时先清掉全部标签再设成它(覆盖)
    //   move(fileTo = 文件区文件夹)、rename(fileTo = 新显示名)、favorite、unfavorite、remove(从文件区移除，不删电脑上的文件)
    //   import：把电脑上的文件 file 加进文件区文件夹 fileTo(已有同一路径的不重复)，saveAs 存文件编号
    //   upload：把 file(文件区的文件或电脑上的路径；相对路径按测试记录文件夹)上传到在线文件夹 fileTo，传完刷新该文件夹
    //   sync：刷新文件区文件夹 fileTo(在线文件夹重新读取、关联本机目录按磁盘同步；fileSubfolders 连同子文件夹)
    // fileImportTo：标签、移动、改名、收藏这类只改文件区的操作，file 是还不在文件区里的电脑上的文件时，
    // 先导入到这个文件区文件夹再操作(不写就按失败处理)
    QStringList tagsSet;
    QString fileTo;
    QString fileImportTo;
    bool hasFileImportTo = false;
    static QStringList fileActions();

    // Checksum：输入来源 checksumSource(文件区的文件用上面的 file、fileBy；其余用 checksumInput：
    // 电脑上的路径 / 十六进制字节 / 文本，都可以带 ${变量})，算法和输出写法 checksum。
    // saveAs 存校验值，sizeAs 存参与计算的字节数，expect 不空时核对(可带 ${变量})，不符按 continueOnFail 处理
    enum class ChecksumSource { File, Path, Hex, Text };
    ChecksumSource checksumSource = ChecksumSource::File;
    QString checksumInput;
    Checksum::Settings checksum;
    QString expect;
    QString sizeAs;

    // Modbus：一行 Modbus 命令(见 comm/modbuscommand.h)，可以带 ${变量}。
    // 用 timeoutMs(等应答多久，默认 3000)、saveAs(读到的值，多个用空格隔开；RAW 存应答的十六进制)、continueOnFail
    QString modbusRequest;
    static constexpr int kDefaultModbusTimeoutMs = 3000;
    // 只看命令字(W / W06 / R03 / RAW …)对不对，目标、值要连上设备、知道测点才能检查
    static bool checkModbusRequest(const QString &request, QString *error);

    // Extension(已移除，只读写不运行)：扩展声明的步骤类型(acme.readReg)和参数(参数名, 值)。
    // 用 saveAs、continueOnFail
    QString extensionStep;
    QList<QPair<QString, QString>> extensionArgs;

    // 读配置。where 是这一步的位置，出错时拼进 error，比如"第 2 步(if) → then 第 1 步"
    static bool fromJson(const QJsonObject &json, Step &out, const QString &where, QString *error);
    QJsonObject toJson() const;
};

// 一个流程：编号、名字、可选的参数/局部变量、一串步骤
// 代码视图里的方案变量声明：var NAME = "值" [ask] [label "说明"] [choices("A", "B") | choices(checksum_models)]
// 保存时写进方案的「变量」(侧边栏「自动化」里显示)，不存进流程本身；打开代码视图时按方案变量填回来
struct VariableDecl
{
    QString name;
    QString value;
    bool ask = false;
    QString label;
    QStringList choices;
    QString choicesFrom;  // 可选值来源(配置里的写法，如 checksumModels)，代替 choices
    QString choicesScript = {};
    bool allowCustom = false;
    bool caseSensitive = true;
};

struct VariableInput
{
    bool ask = false;
    QString label;
    QStringList choices;    // 有 choicesFrom 时是生成出来的列表
    QString choicesFrom;    // 可选值来源，见 choiceSourceValues
    std::optional<double> min;
    std::optional<double> max;
    QString choicesScript;
    bool allowCustom = false;
    QHash<QString, QString> choiceLabels;  // 候选值 → 显示名称
    QString choiceError;
    QStringList choiceDependencies;
    bool caseSensitive = true;
    bool isDefault() const
    {
        return !ask && label.isEmpty() && choices.isEmpty() && choicesFrom.isEmpty() && choicesScript.isEmpty()
               && caseSensitive && !allowCustom && !min && !max;
    }
    // 这个值能不能用：不在可选值里、不是数字、超出范围时返回原因，能用返回空
    QString check(const QString &value) const;
    QJsonObject settingsJson() const;
    static QStringList readSettings(const QJsonObject &json, VariableInput &input);
};

struct Flow
{
    QString id;
    QString name;
    // 参数：(参数名, 默认值)。被 call 调用时接收实参，未传或直接运行时使用默认值；离开该流程时自动恢复外层同名变量
    QList<QPair<QString, QString>> params;
    // 局部变量：(变量名, 初值，支持 ${变量})。每次进入流程初始化，作用域限于本流程（不污染外层同名变量）
    QList<QPair<QString, QString>> locals;
    std::vector<Step> steps;
    // 收尾：流程失败、超时或被停止时，结束前执行这些步骤(比如给电机发 STOP)。成功结束时不执行。
    // 收尾里的 goto 只能跳到收尾里的步骤；收尾本身失败只记日志，流程仍按原来的结果结束
    std::vector<Step> cleanup;
    // 代码视图里声明的方案变量(不进 toJson)
    QList<VariableDecl> variables;
    // 直接运行时询问的全局变量。未设置时沿用旧方案中的全局询问规则；空表表示无需询问。
    std::optional<QMap<QString, VariableInput>> runInputs;

    QStringList paramNames() const;
    QStringList localNames() const;

    // {"id": "DeviceUpgrade", "name": "设备升级", "params": [...], "locals": {...}, "steps": [...]}
    static bool fromJson(const QJsonObject &json, Flow &out, QString *error);
    QJsonObject toJson(bool includeRunInputs = true) const;
};

QString stepTypeName(Step::Type type);  // "send"、"wait"……日志和出错信息里用

// 内置的运行中变量：规则启动流程时，触发的那一行和按规则取到的值(手动运行、连接后自动运行时是空的)
inline const QString kTriggerLine = QStringLiteral("TRIGGER_LINE");
inline const QString kTriggerValue = QStringLiteral("TRIGGER_VALUE");

// 运行中会变的变量名：内置的 TRIGGER_LINE、TRIGGER_VALUE，加上这些步骤里 set、wait 的 saveAs 用到的
// (包括 if、repeat 里面的)。读配置时不换成值，运行到那一步才换
QStringList runtimeVariableNames(const std::vector<Step> &steps);
// 同上，并包含流程自身声明的参数与局部变量
QStringList runtimeVariableNames(const Flow &flow);
// 流程的步骤和收尾步骤里 set、saveAs 用到的变量名(不含参数、局部变量)
QStringList stepVariableNames(const Flow &flow);

} // namespace Automation
