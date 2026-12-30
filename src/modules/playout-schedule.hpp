// Playout timing model contributed by SunjooAn.
#pragma once
#include <QList>
#include <limits>
namespace mediatap {

// Counts include the first play. Zero is unlimited.
struct Repeats {
    QList<int> items;
    int rounds=1;
};
struct Cursor {
    int index=0;
    qint64 play=1, round=1;
    bool advance(const Repeats &r){
        if(!r.items.value(index,1)||play<r.items.value(index)){++play;return true;}
        play=1;
        if(++index<r.items.size())return true;
        index=0;
        if(!r.rounds||round<r.rounds){++round;return true;}
        return false;
    }
};
constexpr qint64 unknown=-1, unlimited=-2;
inline qint64 addMs(qint64 a,qint64 b){
    if(a==unlimited||b==unlimited)return unlimited;
    if(a<0||b<0||a>std::numeric_limits<qint64>::max()-b)return unknown;
    return a+b;
}
inline qint64 scaled(qint64 ms,qint64 count){
    if(count==0)return 0;
    if(ms==unlimited)return unlimited;
    if(ms<0||count<0||ms>std::numeric_limits<qint64>::max()/count)return unknown;
    return ms*count;
}
inline qint64 subtotal(qint64 duration,int count){
    return count?scaled(duration,count):unlimited;
}
struct Timing {
    qint64 lap=0,total=0,elapsed=0,left=0,itemLeft=0,playLeft=0;
};
inline Timing calculate(const QList<qint64> &lengths,const Repeats &r,Cursor c,qint64 position){
    Timing t;
    if(lengths.empty())return t;
    qint64 before=0,after=0;
    for(int i=0;i<lengths.size();++i){
        auto sum=subtotal(lengths[i],r.items.value(i,1));
        t.lap=addMs(t.lap,sum);
        if(i<c.index)before=addMs(before,sum);
        if(i>c.index)after=addMs(after,sum);
    }
    auto duration=lengths.value(c.index,unknown);
    auto times=r.items.value(c.index,1);
    position=qMax(0LL,position);
    if(duration>=0)position=qMin(position,duration);
    t.total=subtotal(t.lap,r.rounds);
    t.playLeft=duration<0?unknown:duration-position;
    t.itemLeft=times?addMs(t.playLeft,scaled(duration,times-c.play)):unlimited;
    t.left=r.rounds?addMs(addMs(t.itemLeft,after),scaled(t.lap,r.rounds-c.round)):unlimited;
    t.elapsed=addMs(addMs(scaled(t.lap,c.round-1),before),addMs(scaled(duration,c.play-1),position));
    if(t.elapsed==unlimited)t.elapsed=unknown;
    return t;
}
}
