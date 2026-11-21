#pragma once

#include <QString>
#include <QStringList>

#include <memory>

#include "comm/filetransfer.h"

class QProcess;
class QTemporaryDir;

// 外部烧录工具：固件写进临时文件(保留 .bin / .hex / .elf 后缀)，调工具的命令行去烧，输出一行行进命令行，
// 输出里的「45%」当进度。工具自己连调试器 / USB，不走现在连着的串口(没连接也能烧)。
//   J-Link     JLink -device 型号 -if SWD -speed 4000 -autoconnect 1 -ExitOnError 1 -CommanderScript 脚本
//              脚本：r、h、(erase)、loadfile 文件 [地址]、(verifybin)、r、g、qc
//   ST-Link    STM32_Programmer_CLI -c port=SWD freq=4000 [-e all] -w 文件 [地址] [-v] [-rst]
//   OpenOCD    openocd -f interface/stlink.cfg -f target/stm32f4x.cfg -c "program 文件 [地址] [verify] [reset] exit"
//   USB DFU    dfu-util [-d VID:PID] -a 0 -s 地址[:leave] -D 文件
//   自己写     程序 + 参数，${file}、${address} 换成实际的
// .hex / .elf 文件里自带地址，不传地址
class ProgrammerTransfer : public FileTransfer
{
    Q_OBJECT

public:
    explicit ProgrammerTransfer(const TransferOptions &options, QObject *parent = nullptr);
    ~ProgrammerTransfer() override;

    void start(const QByteArray &data, const QString &fileName) override;
    void cancel() override;
    bool needsConnection() const override { return false; }

    // 要跑的程序和参数(J-Link 的脚本内容放进 script)。找不到程序时 program 为空。测试也用
    struct Command
    {
        QString program;
        QStringList arguments;
        QString script;  // J-Link Commander 脚本；空 = 不用
    };
    static Command command(const TransferOptions &options, const QString &file, const QString &scriptPath);
    // 在常见安装位置和 PATH 里找工具
    static QString findProgram(TransferOptions::Tool tool);

private:
    TransferOptions m_options;
    std::unique_ptr<QTemporaryDir> m_dir;
    QProcess *m_process = nullptr;
    qint64 m_size = 0;
    QString m_lastLine;
    bool m_cancelled = false;
};
