#pragma once
#ifdef __clang__
extern "C" unsigned long long _udiv128(unsigned long long,unsigned long long,unsigned long long,unsigned long long*);
#endif
#include <obs-module.h>
#include <QStringList>
#include "playout-schedule.hpp"
namespace mediatap {
inline int countSetting(obs_data_t *data,const char *key){
    auto n=obs_data_get_int(data,key);
    return obs_data_has_user_value(data,key)&&n>=0&&n<=9999?int(n):1;
}
bool cueScenePlayout(obs_source_t *source);
obs_source_t *findRouterFilter(obs_source_t *source);
inline QStringList playlist(obs_data_t *cfg,Repeats *r=nullptr,QStringList *ids=nullptr,QList<double> *gains=nullptr) {
    if(r)*r={{},countSetting(cfg,"rounds")};
    QStringList paths;
    auto a=obs_data_get_array(cfg,"playlist");
    if(a){
        for(size_t i=0;i<obs_data_array_count(a);++i){
            auto item=obs_data_array_item(a,i);
            paths << QString::fromUtf8(obs_data_get_string(item,"value"));
            if(ids){
                const auto id=QString::fromUtf8(obs_data_get_string(item,"id"));
                ids->append(id.isEmpty()?QString("legacy:%1:%2").arg(i).arg(paths.last()):id);
            }
            if(gains)gains->append(obs_data_get_double(item,"gain_db"));
            if(r)r->items<<countSetting(item,"plays");
            obs_data_release(item);
        }
        obs_data_array_release(a);
    } else for(auto key:{"first","second"}){
        auto path=obs_data_get_string(cfg,key);
        if(*path){
            paths<<QString::fromUtf8(path);
            if(gains)gains->append(0.0);
            if(ids)ids->append(QString("legacy:%1:%2").arg(paths.size()-1).arg(paths.last()));
        }
    }
    if(r&&!a)r->items.fill(1,paths.size());
    return paths;
}
inline void storeList(obs_data_t *cfg,const QStringList &paths,const Repeats &r,const QStringList &ids={},const QList<double> &gains={}){
    obs_data_set_int(cfg,"rounds",r.rounds);
    int index=0;
    auto a=obs_data_array_create();
    for(auto &path:paths){
        auto item=obs_data_create();
        obs_data_set_int(item,"plays",r.items.value(index,1));
        obs_data_set_string(item,"value",path.toUtf8().constData());
        if(index<gains.size())obs_data_set_double(item,"gain_db",gains[index]);
        if(index<ids.size())obs_data_set_string(item,"id",ids[index].toUtf8().constData());
        ++index;
        obs_data_array_push_back(a,item);
        obs_data_release(item);
    }
    obs_data_set_array(cfg,"playlist",a);
    obs_data_array_release(a);
}
void registerScenePlayout();
void stopScenePlayout();
void applyPlayoutRoute(obs_source_t *source,const QString &mode,bool routerOwnsPa=false);
}
