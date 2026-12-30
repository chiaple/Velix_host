#pragma once
#include <QByteArray>
#include <QMutex>
#include <QMutexLocker>
#include <QQueue>
#include <utility>

// One group per 5 ms. The producer may batch packets, the serial thread
// never drains a delayed batch in a single burst.
class PacedStream {
    mutable QMutex lock;
    QQueue<QByteArray> frames;
    bool closed=false;
    qint64 due=-1;
    unsigned sent=0, errors=0;
public:
    bool append(QByteArray frame) {
        QMutexLocker guard(&lock);
        if (closed) return false;
        if (frame.isEmpty() || frames.size()>=64) { failLocked(); return false; }
        frames.enqueue(std::move(frame));
        return true;
    }
    void stop() { QMutexLocker guard(&lock); closed=true; }
    std::pair<unsigned,unsigned> stats() const {
        QMutexLocker guard(&lock);
        return {sent,errors};
    }
    template<class Write> bool pump(qint64 ms,Write write) {
        QMutexLocker guard(&lock);
        if (closed) return false;
        if (due<0) {
            if (frames.size()<8) return true;
            due=ms;
        }
        if (ms<due) return true;
        if (ms-due>120) return failLocked();
        for (int burst=0; burst<4 && ms>=due && !frames.isEmpty(); ++burst) {
            if (!write(frames.head())) return failLocked();
            frames.dequeue();
            ++sent;
            due+=5;
        }
        return true;
    }
private:
    bool failLocked() { ++errors; closed=true; return false; }
};
