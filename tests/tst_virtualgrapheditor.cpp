#include <QTest>

#include "data/channelstore.h"
#include "ui/virtualchannelgrapheditor.h"

class TestVirtualGraphEditor : public QObject
{
    Q_OBJECT

private slots:
    void codeRoundTrip();
};

void TestVirtualGraphEditor::codeRoundTrip()
{
    ChannelStore store;
    store.applyMeta({{QStringLiteral("A相"), QStringLiteral("V")}});

    VirtualChannelGraphEditor editor(&store);
    editor.resetToDefault();
    const QString code = editor.code();
    QVERIFY(code.contains(QStringLiteral("velix-graph:")));

    VirtualChannelGraphEditor other(&store);
    QVERIFY(other.applyCode(code));
    QCOMPARE(other.code(), code);

    // 手动改代码后哈希对不上，不能再反解析成图形
    QVERIFY(!other.applyCode(code + QStringLiteral("// manual change\n")));
}

QTEST_MAIN(TestVirtualGraphEditor)
#include "tst_virtualgrapheditor.moc"
