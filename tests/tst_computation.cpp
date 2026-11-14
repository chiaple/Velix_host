#include <QTest>
#include <QSemaphore>
#include <QElapsedTimer>
#include <QScopeGuard>
#include <QTimer>
#include <atomic>
#include <memory>
#include "ui/latestcomputation.h"

class TestComputation : public QObject
{
    Q_OBJECT
private slots:
    void boundedQueueAndThreadOwnership();
    void invalidationDropsOldGeneration();
    void closingDoesNotWait();
    void callbackMayDeleteOwner();
    void callbackNewRequestReplacesPending();
    void moveOnlyResults();
    void shutdownDrainsWorkers();
};

void TestComputation::boundedQueueAndThreadOwnership()
{
    auto gate = std::make_shared<QSemaphore>();
    std::atomic<int> started{0};
    std::atomic<bool> workerOnGui{false};
    QList<int> results;
    bool appliedOnGui = true;
    LatestComputation<int> task(nullptr, [&](int result) {
        appliedOnGui &= QThread::currentThread() == thread();
        results.append(result);
    });
    task.submit([&, gate] {
        workerOnGui = QThread::currentThread() == thread();
        ++started;
        gate->acquire();
        return 0;
    });
    const auto release = qScopeGuard([&] { gate->release(); controlComputationPool()->waitForDone(); });
    QTRY_COMPARE(started.load(), 1);
    for (int i = 1; i <= 200; ++i) task.submit([&, i] { ++started; return i; });
    QVERIFY(task.hasPending());
    bool heartbeat = false;
    QTimer::singleShot(0, this, [&] { heartbeat = true; });
    QTRY_VERIFY(heartbeat); // 主线程能继续处理操作，不等计算。
    gate->release();
    QTRY_COMPARE(results, (QList<int>{0, 200}));
    QCOMPARE(started.load(), 2); // 中间 199 项没有执行，也没有无限堆积。
    QVERIFY(!workerOnGui.load());
    QVERIFY(appliedOnGui);
    QVERIFY(!task.isRunning());
    QVERIFY(!task.hasPending());
}

void TestComputation::invalidationDropsOldGeneration()
{
    auto gate = std::make_shared<QSemaphore>();
    std::atomic<bool> started{false};
    QList<int> results;
    LatestComputation<int> task(nullptr, [&](int value) { results.append(value); });
    task.submit([&started, gate] { started = true; gate->acquire(); return 1; });
    const auto release = qScopeGuard([&] { gate->release(); controlComputationPool()->waitForDone(); });
    QTRY_VERIFY(started.load());
    task.submit([] { return 2; });
    task.invalidate();
    QVERIFY(!task.hasPending());
    task.submit([] { return 3; });
    gate->release();
    QTRY_COMPARE(results, QList<int>{3});
}

void TestComputation::closingDoesNotWait()
{
    auto gate = std::make_shared<QSemaphore>();
    std::atomic<bool> started{false}, finished{false};
    bool applied = false;
    auto *owner = new QObject;
    auto *task = new LatestComputation<int>(owner, [&](int) { applied = true; });
    task->submit([&, gate] { started = true; gate->acquire(); finished = true; return 1; });
    const auto release = qScopeGuard([&] { gate->release(); controlComputationPool()->waitForDone(); });
    QTRY_VERIFY(started.load());
    QElapsedTimer timer;
    timer.start();
    delete owner;
    QVERIFY(timer.elapsed() < 1000);
    QVERIFY(!finished.load()); // 析构确实没有等待被阻塞的后台任务。
    gate->release();
    QTRY_VERIFY(finished.load());
    QCoreApplication::processEvents();
    QVERIFY(!applied);
}

void TestComputation::callbackMayDeleteOwner()
{
    QPointer<QObject> owner = new QObject;
    auto *task = new LatestComputation<int>(owner, [&](int) { delete owner.data(); });
    task->submit([] { return 1; });
    QTRY_VERIFY(owner.isNull());
}

void TestComputation::moveOnlyResults()
{
    int value = 0;
    LatestComputation<std::unique_ptr<int>> task(nullptr, [&](std::unique_ptr<int> result) { value = *result; });
    task.submit([] { return std::make_unique<int>(37); });
    QTRY_COMPARE(value, 37); // 结果移交不要求可拷贝，多通道频谱不会在交付时深拷贝。
}

void TestComputation::callbackNewRequestReplacesPending()
{
    auto gate = std::make_shared<QSemaphore>();
    std::atomic<bool> started{false};
    QList<int> results;
    LatestComputation<int> *pointer = nullptr;
    LatestComputation<int> task(nullptr, [&](int value) {
        results.append(value);
        if (value == 0) pointer->submit([] { return 2; });
    });
    pointer = &task;
    task.submit([&, gate] { started = true; gate->acquire(); return 0; });
    const auto release = qScopeGuard([&] { gate->release(); controlComputationPool()->waitForDone(); });
    QTRY_VERIFY(started.load());
    task.submit([] { return 1; });
    gate->release();
    QTRY_VERIFY(!task.isRunning() && !task.hasPending());
    QCOMPARE(results, (QList<int>{0, 2}));
}

void TestComputation::shutdownDrainsWorkers()
{
    std::atomic<bool> finished{false};
    int result = 0;
    LatestComputation<int> task(nullptr, [&](int value) { result = value; });
    task.submit([&] { QThread::msleep(20); finished = true; return 7; });
    QVERIFY(QMetaObject::invokeMethod(QCoreApplication::instance(), "aboutToQuit", Qt::DirectConnection));
    QVERIFY(finished.load());
    QTRY_COMPARE(result, 7);
}

QTEST_GUILESS_MAIN(TestComputation)
#include "tst_computation.moc"
