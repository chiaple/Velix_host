#pragma once
#include "audiopipeline.h"
#include <QComboBox>
#include <QGridLayout>
#include <QLabel>
#include <QSettings>
#include <array>

// Only used by the serial sink. Axis numbers are zero based, like M0 VIEW.
class AudioRouting final : public QWidget {
    QComboBox *count;
    std::array<QComboBox*,8> axes;
    std::array<QLabel*,8> labels;
    QString key;
public:
    explicit AudioRouting(const QString &device) : key("audio/routes/"+device+"/") {
        auto *grid=new QGridLayout(this);
        grid->setContentsMargins(0,0,0,0);
        count=new QComboBox(this);
        count->addItem(tr("单声道 · 跟随当前电机"));
        count->addItem(tr("立体声 · 左 / 右"));
        for (int n=3;n<=8;++n) count->addItem(tr("%1 声道").arg(n));
        grid->addWidget(count,0,0,1,4);
        QSettings settings;
        for (int i=0;i<8;++i) {
            int row=1+i/2, col=2*(i%2);
            axes[i]=new QComboBox(this);
            labels[i]=new QLabel(this);
            for (int m=0;m<8;++m) axes[i]->addItem(tr("电机 M%1").arg(m));
            int saved=settings.value(key+QString::number(i),i).toInt();
            axes[i]->setCurrentIndex(saved>=0 && saved<8 ? saved : i);
            grid->addWidget(labels[i],row,col);
            grid->addWidget(axes[i],row,col+1);
        }
        connect(count,&QComboBox::currentIndexChanged,this,[this]{ refresh(); });
        refresh();
    }
    void refresh() {
        int n=channels();
        for (int i=0;i<8;++i) {
            axes[i]->setVisible(n>1 && i<n);
            labels[i]->setVisible(n>1 && i<n);
            labels[i]->setText(n==2 ? (i ? tr("右") : tr("左")) : tr("声道 %1").arg(i+1));
        }
    }
    int channels() const { return count->currentIndex()+1; }
    QByteArray mapping() const {
        QByteArray result;
        if (channels()>1)
            for (int i=0;i<channels();++i) result.append(char(axes[i]->currentIndex()));
        return result;
    }
    void save() const {
        QSettings settings;
        for (int i=0;i<channels() && channels()>1;++i)
            settings.setValue(key+QString::number(i),axes[i]->currentIndex());
    }
    QString summary() const {
        QStringList list;
        for (int i=0;i<channels() && channels()>1;++i)
            list << labels[i]->text()+" → "+axes[i]->currentText();
        return list.isEmpty() ? QString() : list.join("，")+"\n";
    }
};
