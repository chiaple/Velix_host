// 校验计算器窗口(#12 第 2 阶段)：文件批量、参数与预设联动、数据模式、写入标签
#include <QtTest>

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>

#include "data/checksumbatch.h"
#include "data/filestore.h"
#include "ui/checksumwindow.h"

class TestChecksumWindow : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setOrganizationName(QStringLiteral("VelixHostTest"));
        QSettings().remove(QStringLiteral("checksum"));
    }
    void filesAndCompare();
    void presetAndCustom();
    void dataMode();
    void writeTags();

private:
    QString write(const QString &name, const QByteArray &data)
    {
        const QString path = m_dir.filePath(name);
        QFile file(path);
        if (file.open(QIODevice::WriteOnly))
            file.write(data);
        return path;
    }
    static QLineEdit *edit(QWidget *root, const QString &tip)
    {
        for (QLineEdit *e : root->findChildren<QLineEdit *>())
            if (e->toolTip().startsWith(tip))
                return e;
        return nullptr;
    }
    QTemporaryDir m_dir;
};

void TestChecksumWindow::filesAndCompare()
{
    FileStore files;
    FileEntry a;
    a.name = QStringLiteral("固件");
    a.path = write(QStringLiteral("fw.bin"), "123456789");
    files.add(a);
    FileEntry online;
    online.name = QStringLiteral("在线固件");
    online.path = m_dir.filePath(QStringLiteral("cache/none.bin"));
    online.remote = QStringLiteral("abc:/none.bin");
    files.add(online);
    ChecksumWindow window(&files);
    window.addFolderEntries(QString());  // 全部
    auto *table = window.findChild<QTableWidget *>(QStringLiteral("checksumTable"));
    QVERIFY(table);
    QCOMPARE(table->rowCount(), 2);
    QTRY_VERIFY(!window.batch()->isRunning());
    // 默认 CRC-32
    QCOMPARE(table->item(0, 2)->text(), QStringLiteral("CBF43926"));
    QCOMPARE(table->item(0, 3)->text(), QStringLiteral("2639F4CB"));
    QVERIFY(table->item(1, 6)->toolTip().contains(QStringLiteral("尚未保存到本机")));
    // 在表格里填期望值
    table->item(0, 5)->setText(QStringLiteral("cbf43926"));
    QCOMPARE(window.batch()->status(0), ChecksumBatch::Status::Match);
    QVERIFY(table->item(0, 6)->text().contains(QStringLiteral("一致")));
    // 电脑上的文件夹：连同子文件夹，名字带相对路径
    QDir().mkpath(m_dir.filePath(QStringLiteral("dir/sub")));
    write(QStringLiteral("dir/x.bin"), "x");
    write(QStringLiteral("dir/sub/y.bin"), "y");
    window.addPaths({m_dir.filePath(QStringLiteral("dir"))});
    QCOMPARE(table->rowCount(), 4);
    QCOMPARE(table->item(2, 0)->text(), QStringLiteral("dir/sub/y.bin"));
    QTRY_VERIFY(!window.batch()->isRunning());
}

void TestChecksumWindow::presetAndCustom()
{
    ChecksumWindow window(nullptr);
    auto *model = window.findChild<QComboBox *>(QStringLiteral("checksumModel"));
    QVERIFY(model);
    model->setCurrentText(QStringLiteral("CRC-16/MODBUS"));
    QCOMPARE(window.settings().preset, QStringLiteral("CRC-16/MODBUS"));
    QLineEdit *poly = edit(&window, QStringLiteral("多项式"));
    QLineEdit *init = edit(&window, QStringLiteral("初值"));
    QVERIFY(poly && init);
    QCOMPARE(poly->text(), QStringLiteral("8005"));
    QCOMPARE(init->text(), QStringLiteral("FFFF"));
    // 改参数：变成自定义；改回来又认出预设
    init->setText(QStringLiteral("0"));
    emit init->textEdited(init->text());
    QCOMPARE(window.settings().effectiveSpec().init, quint64(0));
    QCOMPARE(window.settings().preset, QStringLiteral("CRC-16/IBM"));  // 0x8005 初值 0 反转 = IBM
    auto *width = window.findChildren<QSpinBox *>().value(0);
    width->setValue(32);
    QVERIFY(window.settings().preset.isEmpty());
    QCOMPARE(model->currentText(), QStringLiteral("自定义"));
    QCOMPARE(window.settings().spec.width, 32);
    // 位宽改成 12：多项式 0x8005 超出 12 位，标红、参数不生效
    width->setValue(12);
    QCOMPARE(poly->property("error").toBool(), true);
    QCOMPARE(window.settings().spec.width, 32);
    width->setValue(32);
    // 超出位宽：标红，不生效
    poly->setText(QStringLiteral("1FFFFFFFF"));  // 33 位
    emit poly->textEdited(poly->text());
    QCOMPARE(poly->property("error").toBool(), true);
    QCOMPARE(window.settings().spec.poly, quint64(0x8005));
    // 设置记住了
    ChecksumWindow again(nullptr);
    QCOMPARE(again.settings().spec.width, 32);
}

void TestChecksumWindow::dataMode()
{
    QSettings().remove(QStringLiteral("checksum"));
    ChecksumWindow window(nullptr);
    window.findChild<QComboBox *>(QStringLiteral("checksumModel"))->setCurrentText(QStringLiteral("CRC-16/MODBUS"));
    window.setData(QStringLiteral("01 03 00 00 00 01"));
    auto *tabs = window.findChild<QTabWidget *>();
    QCOMPARE(tabs->currentIndex(), 1);
    auto *hex = window.findChildren<QRadioButton *>().value(0);
    QVERIFY(hex->isChecked());
    // Modbus 读保持寄存器帧：CRC 84 0A(低字节在前)
    QLineEdit *little = nullptr;
    QLineEdit *expected = nullptr;
    for (QLineEdit *e : window.findChildren<QLineEdit *>()) {
        if (e->isReadOnly() && e->text() == QStringLiteral("840A"))
            little = e;
        if (e->placeholderText().contains(QStringLiteral("留空不比对")))
            expected = e;
    }
    QVERIFY(little);
    QVERIFY(expected);
    expected->setText(QStringLiteral("0A84"));
    QLabel *match = nullptr;
    for (QLabel *label : window.findChildren<QLabel *>())
        if (label->property("role") == QStringLiteral("checksumMatch"))
            match = label;
    QCOMPARE(match->property("state").toString(), QStringLiteral("match"));
    expected->setText(QStringLiteral("840A"));
    QCOMPARE(match->property("state").toString(), QStringLiteral("mismatch"));
    // 不是 Hex 的内容按文本
    window.setData(QStringLiteral("123456789"));  // 能读成 Hex(奇数位不行)→ 文本
    QVERIFY(!hex->isChecked());
    bool found = false;
    for (QLineEdit *e : window.findChildren<QLineEdit *>())
        found = found || (e->isReadOnly() && e->text() == QStringLiteral("4B37"));
    QVERIFY(found);
    // Hex 写错：提示
    hex->setChecked(true);
    QTRY_VERIFY(window.findChildren<QLabel *>().size() > 0);
    bool error = false;
    for (QLabel *label : window.findChildren<QLabel *>())
        error = error || label->text().contains(QStringLiteral("奇数"));
    QVERIFY(error);
}

void TestChecksumWindow::writeTags()
{
    QSettings().remove(QStringLiteral("checksum"));
    // 测试不依赖本机上次用的前缀，否则标签不冲突、不会弹「标签冲突」
    QSettings().setValue(QStringLiteral("checksum/tagPrefix"), QStringLiteral("CRC:"));
    FileStore files;
    FileEntry a;
    a.name = QStringLiteral("A");
    a.path = write(QStringLiteral("a.bin"), "123456789");
    a.tags = {QStringLiteral("CRC:OLD"), QStringLiteral("Flash")};
    files.add(a);
    FileEntry b;
    b.name = QStringLiteral("B");
    b.path = write(QStringLiteral("b.bin"), "123456789");  // 内容一样：标签冲突
    files.add(b);
    ChecksumWindow window(&files);
    window.addFileEntries({files.at(0).id, files.at(1).id});
    QTRY_VERIFY(!window.batch()->isRunning());

    // 依次点：写入(前缀默认 CRC:) → 冲突时「转移到当前文件」→ 完成提示
    QStringList seen;
    std::function<void()> answer;
    answer = [&] {
        QWidget *modal = QApplication::activeModalWidget();
        if (!modal) {
            QTimer::singleShot(20, answer);
            return;
        }
        seen << modal->windowTitle();
        if (auto *box = qobject_cast<QMessageBox *>(modal)) {
            for (QAbstractButton *button : box->buttons()) {
                if (button->text() == QStringLiteral("转移到当前文件") || box->buttons().size() == 1) {
                    button->click();
                    break;
                }
            }
        } else if (auto *dialog = qobject_cast<QDialog *>(modal)) {
            dialog->accept();
        }
        if (seen.size() < 3)
            QTimer::singleShot(20, answer);
    };
    QTimer::singleShot(20, answer);
    QMetaObject::invokeMethod(&window, [&window] {
        for (QPushButton *button : window.findChildren<QPushButton *>())
            if (button->text() == QStringLiteral("写入标签…"))
                button->click();
    });
    QTRY_COMPARE(seen.size(), 3);
    // QMessageBox 在部分平台的原生窗口标题为空，不能靠标题判断；最终标签结果才是重点
    QVERIFY(seen.size() >= 2);
    // A 先写上 CRC:CBF43926(旧的 CRC:OLD 换掉，Flash 留着)，B 写的时候转移过去
    QCOMPARE(files.at(0).tags, QStringList{QStringLiteral("Flash")});
    QCOMPARE(files.at(1).tags, QStringList{QStringLiteral("CRC:CBF43926")});
}

QTEST_MAIN(TestChecksumWindow)
#include "tst_checksumwindow.moc"
