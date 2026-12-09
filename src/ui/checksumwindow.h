#pragma once

#include "comm/checksum.h"

#include <QWidget>

class ChecksumBatch;
class FileStore;
class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;
class QRadioButton;
class QSpinBox;
class QTabWidget;
class QTableWidget;
class QTimer;

// 校验计算器(#12 第 2 阶段)：不挡主窗口的独立小窗口，随开随用。
// 上面是算法(标准预设或自定义 6 个参数)、字节区间、输出写法，两种模式共用；
// 「文件」：批量算文件区或电脑上的文件，可以填 / 导入期望值比对、写入文件标签、导出 CSV 和校验清单；
// 「数据」：直接输入 Hex 字节或文本，实时算出各种写法
class ChecksumWindow : public QWidget
{
    Q_OBJECT

public:
    explicit ChecksumWindow(FileStore *files, QWidget *parent = nullptr);
    ~ChecksumWindow() override;

    // 加文件区里的文件(编号)；文件夹连同子文件夹里的所有文件
    void addFileEntries(const QStringList &ids);
    void addFolderEntries(const QString &folder);
    // 加电脑上的路径：文件夹里的文件连同子文件夹一起加
    void addPaths(const QStringList &paths);
    // 切到「数据」模式算这段内容：能读成十六进制字节就按 Hex，否则按文本
    void setData(const QString &text);
    void showWindow();

    ChecksumBatch *batch() const { return m_batch; }
    Checksum::Settings settings() const { return m_settings; }

protected:
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;

private:
    QWidget *buildParameters();
    QWidget *buildFileTab();
    QWidget *buildDataTab();
    void loadSettings();
    void saveSettings();

    void applyPreset(int index);
    void parametersEdited();
    void outputEdited();
    void settingsChanged();
    void updateParameterFields();
    void updateSpecSummary();

    void rebuildTable();
    void updateRow(int row);
    void updateProgress();
    void chooseFiles();
    void chooseFolder();
    void removeSelected();
    void importExpected();
    void writeTags();
    void exportCsv();
    void exportList();
    void copyResults();

    void computeData();

    FileStore *m_files;
    ChecksumBatch *m_batch;
    Checksum::Settings m_settings;
    bool m_updating = false;

    QComboBox *m_model = nullptr;
    QSpinBox *m_width = nullptr;
    QLineEdit *m_poly = nullptr;
    QLineEdit *m_init = nullptr;
    QLineEdit *m_xorOut = nullptr;
    QCheckBox *m_refIn = nullptr;
    QCheckBox *m_refOut = nullptr;
    QLabel *m_summary = nullptr;
    QLineEdit *m_start = nullptr;
    QLineEdit *m_end = nullptr;
    QLineEdit *m_excludeTail = nullptr;
    QLabel *m_rangeError = nullptr;
    QComboBox *m_base = nullptr;
    QComboBox *m_order = nullptr;
    QCheckBox *m_prefix = nullptr;
    QCheckBox *m_uppercase = nullptr;

    QTabWidget *m_tabs = nullptr;
    QTableWidget *m_table = nullptr;
    QLabel *m_progressText = nullptr;
    QProgressBar *m_progress = nullptr;
    QPushButton *m_stop = nullptr;
    QPushButton *m_writeTags = nullptr;

    QRadioButton *m_hexInput = nullptr;
    QRadioButton *m_textInput = nullptr;
    QPlainTextEdit *m_input = nullptr;
    QLabel *m_dataInfo = nullptr;
    QLineEdit *m_dataBig = nullptr;
    QLineEdit *m_dataLittle = nullptr;
    QLineEdit *m_dataDec = nullptr;
    QLineEdit *m_dataBin = nullptr;
    QLineEdit *m_dataExpected = nullptr;
    QLabel *m_dataMatch = nullptr;
    QTimer *m_dataTimer = nullptr;
    Checksum::Result m_dataResult;
    bool m_dataValid = false;
};
