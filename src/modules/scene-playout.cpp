// Scene-source playout contributed by SunjooAn.
#include "scene-playout.hpp"
#include <obs-frontend-api.h>
#include <atomic>
#include <memory>
#include <QSet>
#include <QCoreApplication>
#include <QTimer>
#include <util/platform.h>
#include <QMutex>
#include <graphics/vec4.h>
#include <array>
#include <cmath>
#include <QFileInfo>
namespace mediatap {
static std::atomic<uint64_t> programEpoch{0};
static void requestReturn(obs_source_t *source, const std::shared_ptr<std::atomic<uint64_t>> &ticket,bool immediate=false);
static void stop(void *data);
static void play_pause(void *data,bool pause);
static_assert(LIBOBS_API_MAJOR_VER == 33);

enum Load { Idle, Loading, VideoReady, Delayed, Failed };
struct Player {
    Load load=Idle;
    std::atomic<int> fadeMs{0}, peak{0};
    std::atomic<bool> fadeOut{false};
    gs_texrender_t *fadeTexture=nullptr;
    uint64_t requested=0;
    QRecursiveMutex lock;
    obs_source_t *standby=nullptr;
    Cursor queued;
    bool attempted=false;
    int deck=0, swaps=0;
    obs_source_t *owner, *child;
    QStringList paths, ids, pendingPaths, pendingIds;
    QString displayedPath,displayedId;
    QList<double> gains,pendingGains;
    std::atomic<float> clipGain{1.f};
    Repeats repeats, pendingRepeats;
    bool pending=false, returnAfterCurrent=false;
    std::shared_ptr<std::atomic<uint64_t>> ticket=std::make_shared<std::atomic<uint64_t>>(0);
    std::atomic<qint64> play{1},round{1};
    std::atomic<int> index{},state{},width{},height{};
    std::atomic<int64_t> time{},duration{};
    obs_audio_info audio;
    bool started;
    uint64_t startRequest;
    uint64_t offset;
    std::atomic<bool> resync{};
};
template<class T> static T read_value(const std::atomic<T> &v) { return v.load(); }
template<class T, class U> static void write_value(std::atomic<T> &v,U value) { v.store(T(value)); }
static obs_media_state state(void *data) { return obs_media_state(read_value(((Player*)data)->state)); }

static void capture(void *data, obs_source_t *, const audio_data *in, bool muted)
{
    auto p=(Player*)data;
    if (muted || state(p)!=OBS_MEDIA_STATE_PLAYING || !obs_source_active(p->owner)) return;
    obs_source_audio out{};
    out.format=AUDIO_FORMAT_FLOAT_PLANAR;
    out.samples_per_sec=p->audio.samples_per_sec;
    out.speakers=p->audio.speakers;
    out.frames=in->frames;
    // Decoder timestamps restart for each clip. Anchor each run to the OBS clock.
    if (p->resync.exchange(false))
        p->offset=os_gettime_ns()-in->timestamp;
    out.timestamp=in->timestamp+p->offset;
    const auto duration=read_value(p->duration);
    const auto position=read_value(p->time);
    const auto half=qMin<qint64>(read_value(p->fadeMs)/2,duration/2);
    const auto clipGain=p->clipGain.load();
    std::array<QList<float>,MAX_AV_PLANES> faded;
    for(unsigned i=0;i<MAX_AV_PLANES;i++){
        out.data[i]=in->data[i];
        if(!in->data[i]||!out.samples_per_sec)continue;
        const bool applyFade=half>0&&(position<half || (read_value(p->fadeOut)&&position+qint64(out.frames)*1000/out.samples_per_sec>duration-half));
        if(!applyFade&&clipGain==1.f)continue;
        auto samples=reinterpret_cast<const float*>(in->data[i]);
        auto &buffer=faded[i];
        buffer.resize(out.frames);
        for(uint32_t j=0;j<out.frames;++j){
            auto t=position+qint64(j)*1000/out.samples_per_sec;
            auto gain=applyFade?float(qBound(0LL,(read_value(p->fadeOut)?qMin(t,duration-t):t),half))/float(half):1.f;
            buffer[j]=samples[j]*gain*clipGain;
        }
        out.data[i]=reinterpret_cast<const uint8_t*>(buffer.constData());
    }
    float peak=0;
    for(unsigned i=0;i<MAX_AV_PLANES;++i){
        auto samples=reinterpret_cast<const float*>(out.data[i]);
        if(samples)for(uint32_t j=0;j<out.frames;++j)peak=qMax(peak,std::fabs(samples[j]));
    }
    int level=int(qMin(peak,4.f)*1000000),previous=read_value(p->peak);
    while(level>previous&&!p->peak.compare_exchange_weak(previous,level)){}
    obs_source_output_audio(p->owner,&out);
}
static void release_child(Player *p)
{
    write_value(p->state,OBS_MEDIA_STATE_STOPPED);
    if (!p->child) return;
    obs_source_remove_audio_capture_callback(p->child,capture,p);
    obs_source_dec_showing(p->child);
    obs_source_release(p->child);
    p->child=nullptr;
}
static void discard(Player *p)
{
    if(p->standby){
        obs_source_dec_showing(p->standby);
        obs_source_release(p->standby);
        p->standby=nullptr;
    }
    p->attempted=false;
    p->load=Idle;
}
// AUX_VIEW opens the local decoder without starting its media clock.
static obs_source_t *openDeck(Player *p,int index,int deck)
{
    QFileInfo file(p->paths.value(index));
    if (!file.isFile() || !file.isReadable()) return nullptr;
    auto cfg=obs_data_create();
    obs_data_set_bool(cfg,"is_local_file",true);
    obs_data_set_string(cfg,"local_file",p->paths[index].toUtf8().constData());
    obs_data_set_bool(cfg,"restart_on_activate",true);
    obs_data_set_bool(cfg,"close_when_inactive",false);
    // OBS 33 preloads local video only when clearing at EOF or looping.
    obs_data_set_bool(cfg,"clear_on_media_end",true);
    obs_data_set_bool(cfg,"looping",false);
    auto source=obs_source_create_private("ffmpeg_source",deck?"MediaTap Playout B":"MediaTap Playout A",cfg);
    obs_data_release(cfg);
    if(source) obs_source_inc_showing(source);
    return source;
}
static void preload(Player *p)
{
    if(!p->attempted){
        p->attempted=true;
        p->queued={p->index,p->play,p->round};
        if(p->queued.advance(p->repeats)){
            p->requested=os_gettime_ns();
            p->load=Loading;
            p->standby=openDeck(p,p->queued.index,1-p->deck);
        }
    }
    if(p->load==Idle || p->load==Failed) return;
    auto c=p->standby;
    if(!c || obs_source_media_get_state(c)==OBS_MEDIA_STATE_ERROR){
        p->load=Failed;
        blog(LOG_WARNING,"[MediaTap Playout] Preload failed: item %d",p->queued.index+1);
        return;
    }
    if(!obs_source_get_width(c)) obs_source_show_preloaded_video(c);
    if(obs_source_get_width(c) && obs_source_get_height(c)) p->load=VideoReady;
    else if(os_gettime_ns()-p->requested>=10000000000ULL && obs_source_media_get_duration(c)<=0)
        p->load=Failed;
    else if(os_gettime_ns()-p->requested>=5000000000ULL) p->load=Delayed;
}
static void prepare(Player *p,int index,qint64 play=1,qint64 round=1)
{
    bool reuse=p->standby && p->load!=Failed && p->queued.index==index && p->queued.play==play &&
        p->queued.round==round && obs_source_media_get_state(p->standby)!=OBS_MEDIA_STATE_ERROR;
    release_child(p);
    write_value(p->play,play);
    write_value(p->round,round);
    write_value(p->index,index);
    p->displayedPath=p->paths.value(index);
    p->displayedId=p->ids.value(index);
    const auto db=p->gains.value(index);
    p->clipGain.store(float(std::pow(10.0,qBound(-24.0,std::isfinite(db)?db:0.0,12.0)/20.0)));
    Cursor next{index,play,round};
    write_value(p->fadeOut,next.advance(p->repeats));
    p->started=false;
    p->startRequest=0;
    write_value(p->time,0);
    write_value(p->duration,0);
    if(reuse){
        p->child=p->standby;
        p->standby=nullptr;
        p->deck=1-p->deck;
        ++p->swaps;
    }
    discard(p);
    if (p->paths.value(index).isEmpty()) {write_value(p->width,0);write_value(p->height,0);return;}
    if(!reuse) p->child=openDeck(p,index,p->deck);
    if (!p->child) {write_value(p->state,OBS_MEDIA_STATE_ERROR); return;}
    obs_source_add_audio_capture_callback(p->child,capture,p);
}
static void acceptPending(Player *p){
    if(!p->pending)return;
    p->paths=std::move(p->pendingPaths);
    p->ids=std::move(p->pendingIds);
    p->gains=std::move(p->pendingGains);
    p->repeats=std::move(p->pendingRepeats);
    p->pending=false;
}
static bool nextAfterEdit(Player *p,Cursor &next){
    if(!p->pending)return next.advance(p->repeats);
    const auto previousIds=p->ids;
    const auto currentId=previousIds.value(next.index);
    const auto oldIndex=next.index;
    acceptPending(p);
    if(p->paths.empty())return false;
    const int moved=p->ids.indexOf(currentId);
    if(moved>=0){
        next.index=moved;
        return next.advance(p->repeats);
    }
    // The removed item finishes playing. Continue after the nearest retained predecessor.
    int previous=-1;
    for(int i=oldIndex-1;i>=0&&previous<0;--i)previous=p->ids.indexOf(previousIds.value(i));
    next.index=previous+1;
    next.play=1;
    if(next.index<p->paths.size())return true;
    if(p->repeats.rounds&&next.round>=p->repeats.rounds)return false;
    next.index=0;
    ++next.round;
    return true;
}

static void update(void *data,obs_data_t *cfg)
{
    auto p=(Player*)data;
    QMutexLocker guard(&p->lock);
    ++*p->ticket;
    discard(p);

    write_value(p->fadeMs,qBound(0,int(obs_data_get_int(cfg,"fade_ms")),5000));
    p->pendingIds.clear();
    p->pendingGains.clear();
    p->pendingPaths=playlist(cfg,&p->pendingRepeats,&p->pendingIds,&p->pendingGains);
    p->pending=true;
    auto current=state(p);
    if(current==OBS_MEDIA_STATE_PLAYING||current==OBS_MEDIA_STATE_PAUSED){
        // Never replace the decoder while the current item is on air.
        return;
    }
    acceptPending(p);
    prepare(p,0);
}
static void *create(obs_data_t *cfg,obs_source_t *owner)
{
    auto p=new Player{};
    p->owner=owner;
    obs_get_audio_info(&p->audio);
    proc_handler_add(obs_source_get_proc_handler(owner),"void sj_decks(out int deck, out int queued, out int swaps, out int load)",[](void *data,calldata_t *cd){
        auto p=(Player*)data;
        QMutexLocker guard(&p->lock);
        calldata_set_int(cd,"deck",p->deck);
        calldata_set_int(cd,"load",p->load);
        calldata_set_int(cd,"queued",p->standby?p->queued.index:-1);
        calldata_set_int(cd,"swaps",p->swaps);
    },p);
    proc_handler_add(obs_source_get_proc_handler(owner),"void sj_status(out int index, out int play, out int round, out int peak, out bool pending, out string item, out string path)",[](void *data,calldata_t *cd){
        auto p=(Player*)data;
        QMutexLocker guard(&p->lock);
        calldata_set_bool(cd,"pending",p->pending);
        calldata_set_string(cd,"item",p->displayedId.toUtf8().constData());
        calldata_set_string(cd,"path",p->displayedPath.toUtf8().constData());
        calldata_set_int(cd,"peak",p->peak.exchange(0));
        calldata_set_int(cd,"play",read_value(((Player*)data)->play));
        calldata_set_int(cd,"round",read_value(((Player*)data)->round));
        calldata_set_int(cd,"index",read_value(((Player*)data)->index));
    },p);
    proc_handler_add(obs_source_get_proc_handler(owner),"void mt_select_item(string item, bool play, out bool accepted)",[](void *data,calldata_t *cd){
        auto p=static_cast<Player*>(data);
        QMutexLocker guard(&p->lock);
        const bool play=calldata_bool(cd,"play"), active=obs_source_active(p->owner);
        if(p->pending||play!=active)return;
        const int index=p->ids.indexOf(QString::fromUtf8(calldata_string(cd,"item")));
        if(index<0)return;
        if(index==p->index && state(p)==OBS_MEDIA_STATE_PLAYING){calldata_set_bool(cd,"accepted",true);return;}
        ++*p->ticket;
        prepare(p,index);
        if(play)play_pause(p,false);
        calldata_set_bool(cd,"accepted",true);
    },p);
    proc_handler_add(obs_source_get_proc_handler(owner),"void mt_return_after_current(bool enabled)",[](void *data,calldata_t *cd){
        auto p=static_cast<Player*>(data);
        QMutexLocker guard(&p->lock);
        p->returnAfterCurrent=calldata_bool(cd,"enabled");
    },p);
    proc_handler_add(obs_source_get_proc_handler(owner),"void mt_return_now()",[](void *data,calldata_t*){
        auto p=static_cast<Player*>(data);
        stop(p);
        requestReturn(p->owner,p->ticket,true);
    },p);
    update(p,cfg);
    return p;
}
static void destroy(void *data)
{
    auto p=(Player*)data;
    release_child(p);
    discard(p);
    if(p->fadeTexture){
        obs_enter_graphics();
        gs_texrender_destroy(p->fadeTexture);
        obs_leave_graphics();
    }
    delete p;
}
static void play_pause(void *data,bool pause)
{
    auto p=(Player*)data;
    QMutexLocker guard(&p->lock);
    if (!obs_source_active(p->owner)) return;
    if(!pause && state(p)==OBS_MEDIA_STATE_ENDED)prepare(p,0);
    if(!pause && state(p)==OBS_MEDIA_STATE_ERROR) prepare(p,p->index,p->play,p->round);
    if(!p->child) return;
    auto old=state(p);
    if (pause) {
        if (old!=OBS_MEDIA_STATE_PLAYING) return;
        write_value(p->state,OBS_MEDIA_STATE_PAUSED);
        obs_source_media_play_pause(p->child,true);
    } else if (old!=OBS_MEDIA_STATE_PLAYING) {
        ++*p->ticket;

        p->startRequest=os_gettime_ns();
        write_value(p->resync,true);
        write_value(p->state,OBS_MEDIA_STATE_PLAYING);
        if (old==OBS_MEDIA_STATE_PAUSED) obs_source_media_play_pause(p->child,false);
        else obs_source_media_restart(p->child);
        obs_source_media_started(p->owner);
    }
}
static void stop(void *data)
{
    auto p=(Player*)data;
    QMutexLocker guard(&p->lock);

    ++*p->ticket;
    p->returnAfterCurrent=false;
    const bool changed=p->pending;
    acceptPending(p);
    if (changed || p->index || p->play!=1 || p->round!=1 || state(p)!=OBS_MEDIA_STATE_STOPPED) prepare(p,0);
}
static void restart(void *data)
{
    auto p=(Player*)data;
    QMutexLocker guard(&p->lock);
    if (!obs_source_active(p->owner)) return;
    stop(p);
    play_pause(p,false);
}
static void step(Player *p,int delta)
{
    QMutexLocker guard(&p->lock);

    ++*p->ticket;
    if(p->pending){
        if(delta>0){
            Cursor next{p->index,p->play,p->round};
            p->play=p->repeats.items.value(next.index,1);
            next.play=p->play;
            const bool playing=state(p)==OBS_MEDIA_STATE_PLAYING;
            if(!nextAfterEdit(p,next)){stop(p);return;}
            prepare(p,next.index,1,next.round);
            if(playing)play_pause(p,false);
        }
        return;
    }
    int target=p->index+delta;
    if (target<0) return;
    if (target>=p->paths.size()) {stop(p); return;}
    bool playing=state(p)==OBS_MEDIA_STATE_PLAYING;
    prepare(p,target,1,p->round);
    if (playing) play_pause(p,false);
}
static void tick(void *data,float)
{
    auto p=(Player*)data;
    QMutexLocker guard(&p->lock);
    auto child=p->child;
    if (!child) return;
    auto s=state(p);
    if (s==OBS_MEDIA_STATE_STOPPED) {
        if (!obs_source_get_width(child)) obs_source_show_preloaded_video(child);
    } else if (s==OBS_MEDIA_STATE_PLAYING) {
        auto actual=obs_source_media_get_state(child);
        // OBS can report PLAYING even if FFmpeg could not open a corrupt file.
        if (!p->started && actual==OBS_MEDIA_STATE_PLAYING && (obs_source_get_width(child) || obs_source_media_get_time(child)>0)){
            p->started=true;
            // Keep the decoder's displayed texture at EOF. Preload still uses clear-on-end.
            {
                auto cfg=obs_data_create();
                obs_data_set_bool(cfg,"clear_on_media_end",false);
                obs_source_update(child,cfg);
                obs_data_release(cfg);
            }
        }
        // A failed open can also emit ENDED with no frames or duration.
        if (actual==OBS_MEDIA_STATE_ENDED && !p->started && obs_source_media_get_duration(child)<=0)
            actual=OBS_MEDIA_STATE_ERROR;
        if (actual==OBS_MEDIA_STATE_ENDED) {
            Cursor next{p->index,p->play,p->round};
            const bool returnAfterCurrent=p->returnAfterCurrent;
            p->returnAfterCurrent=false;
            if(!returnAfterCurrent&&nextAfterEdit(p,next)){
                prepare(p,next.index,next.play,next.round);
                play_pause(p,false);
            }
            else {
                write_value(p->state,OBS_MEDIA_STATE_ENDED);
                write_value(p->time,read_value(p->duration));
                discard(p);
                obs_source_media_ended(p->owner);
                requestReturn(p->owner,p->ticket,returnAfterCurrent);
            }
            return;
        }
        if (actual==OBS_MEDIA_STATE_ERROR || (!p->started && os_gettime_ns()-p->startRequest>=5000000000ULL)) {
            release_child(p);
            discard(p);
            write_value(p->state,OBS_MEDIA_STATE_ERROR);
            blog(LOG_WARNING,"[MediaTap Playout] Playback failed");
            return;
        }
        write_value(p->time,obs_source_media_get_time(child));
    }
    write_value(p->duration,obs_source_media_get_duration(child));
    if(!p->pending)preload(p);
    if (obs_source_get_width(child)) {
        write_value(p->width,obs_source_get_width(child));
        write_value(p->height,obs_source_get_height(child));
    }
}
static obs_properties_t *properties(void *)
{
    auto props=obs_properties_create();
    obs_properties_set_flags(props,OBS_PROPERTIES_DEFER_UPDATE);
    obs_properties_add_editable_list(props,"playlist","미디어 목록",OBS_EDITABLE_LIST_TYPE_FILES,
                                     "Video (*.mp4 *.mkv *.mov *.webm *.avi);;All files (*.*)",nullptr);
    obs_properties_add_int(props,"rounds","전체 반복 (0은 무한)",0,9999,1);
    obs_properties_add_int(props,"fade_ms","검정 페이드 (ms)",0,5000,50);
    return props;
}
using Source = std::unique_ptr<obs_source_t,decltype(&obs_source_release)>;
static QString sceneId(obs_source_t *source){
    return source?QString::fromUtf8(obs_source_get_uuid(source)):QString();
}
static void collectPlayers(obs_scene_t *scene,QSet<QString> &ids,QSet<obs_scene_t*> &visited){
    if(!scene||visited.contains(scene))return;
    visited.insert(scene);
    struct Context { QSet<QString> &ids; QSet<obs_scene_t*> &visited; } context{ids,visited};
    obs_scene_enum_items(scene,[](obs_scene_t*,obs_sceneitem_t *item,void *opaque){
        if(!obs_sceneitem_visible(item))return true;
        auto &context=*static_cast<Context*>(opaque);
        auto source=obs_sceneitem_get_source(item);
        if(source&&!strcmp(obs_source_get_id(source),"mediatap_playout_source"))
            context.ids.insert(sceneId(source));
        collectPlayers(obs_sceneitem_is_group(item)?obs_sceneitem_group_get_scene(item):obs_scene_from_source(source),
                       context.ids,context.visited);
        return true;
    },&context);
}
static QString previousProgram,preparedPreview;
static uint64_t cueEpoch=0;
static obs_weak_source_t *savedTransition=nullptr,*temporaryTransition=nullptr;
static int savedDuration=0,temporaryDuration=0;
static void restoreReturnTransition(){
    if(!savedTransition)return;
    Source old(obs_weak_source_get_source(savedTransition),obs_source_release);
    Source applied(obs_weak_source_get_source(temporaryTransition),obs_source_release);
    Source current(obs_frontend_get_current_transition(),obs_source_release);
    const int duration=obs_frontend_get_transition_duration();
    obs_weak_source_release(savedTransition);
    obs_weak_source_release(temporaryTransition);
    savedTransition=temporaryTransition=nullptr;
    if(old&&applied&&current.get()==applied.get()&&duration==temporaryDuration){
        obs_frontend_set_current_transition(old.get());
        obs_frontend_set_transition_duration(savedDuration);
    }
}
static void chooseReturnTransition(const QString &name,int ms){
    if(name.isEmpty()||savedTransition)return;
    const bool automatic=name=="[자동 페이드]";
    obs_frontend_source_list list{};
    obs_frontend_get_transitions(&list);
    Source previous(obs_frontend_get_current_transition(),obs_source_release);
    for(size_t i=0;previous&&i<list.sources.num;++i){
        auto item=list.sources.array[i];
        const bool match=automatic?!strcmp(obs_source_get_id(item),"fade_transition"):
            name==QString::fromUtf8(obs_source_get_name(item));
        if(!match)continue;
        savedDuration=obs_frontend_get_transition_duration();
        temporaryDuration=automatic?qBound(50,ms,5000):savedDuration;
        savedTransition=obs_source_get_weak_source(previous.get());
        temporaryTransition=obs_source_get_weak_source(item);
        obs_frontend_set_current_transition(item);
        if(automatic)obs_frontend_set_transition_duration(temporaryDuration);
        break;
    }
    obs_frontend_source_list_free(&list);
}
static QSet<QString> previousPlayers;
static void onFrontendEvent(enum obs_frontend_event event,void *){
    switch(event){
    case OBS_FRONTEND_EVENT_TRANSITION_STOPPED: ++programEpoch;restoreReturnTransition();break;
    case OBS_FRONTEND_EVENT_SCENE_CHANGED:
    case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING:
    case OBS_FRONTEND_EVENT_EXIT: ++programEpoch;break;
    default:break;
    }
    switch(event){
    case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING:
    case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP:
    case OBS_FRONTEND_EVENT_EXIT:
        ++cueEpoch;previousProgram.clear(); preparedPreview.clear(); previousPlayers.clear();
        return;
    case OBS_FRONTEND_EVENT_TRANSITION_STOPPED:
    case OBS_FRONTEND_EVENT_PREVIEW_SCENE_CHANGED:
    case OBS_FRONTEND_EVENT_SCENE_CHANGED:
    case OBS_FRONTEND_EVENT_FINISHED_LOADING:
    case OBS_FRONTEND_EVENT_STUDIO_MODE_ENABLED:
    case OBS_FRONTEND_EVENT_STUDIO_MODE_DISABLED: break;
    default: return;
    }
    Source program(obs_frontend_get_current_scene(),obs_source_release);
    const auto programId=sceneId(program.get());
    if(event==OBS_FRONTEND_EVENT_PREVIEW_SCENE_CHANGED&&programId!=previousProgram)return;
    if(programId!=previousProgram)++cueEpoch;
    const bool studio=obs_frontend_preview_program_mode_active();
    Source preview(studio?obs_frontend_get_current_preview_scene():nullptr,obs_source_release);
    QSet<QString> players;
    QSet<obs_scene_t*> visited;
    if(program)collectPlayers(obs_scene_from_source(program.get()),players,visited);
    if(event==OBS_FRONTEND_EVENT_TRANSITION_STOPPED&&studio&&!preparedPreview.isEmpty()&&
       preparedPreview==programId&&programId!=previousProgram){
        for(const auto &id:players-previousPlayers){
            Source source(obs_get_source_by_uuid(id.toUtf8().constData()),obs_source_release);
            if(!source||obs_source_media_get_state(source.get())!=OBS_MEDIA_STATE_STOPPED)continue;
            auto cfg=obs_source_get_settings(source.get());
            const auto delay=qBound(0,int(obs_data_get_int(cfg,"cue_delay_ms")),1500);
            obs_data_release(cfg);
            if(!delay){obs_source_media_play_pause(source.get(),false);continue;}
            auto app=QCoreApplication::instance();
            if(!app)continue;
            const auto armed=cueEpoch;
            QTimer::singleShot(delay,app,[id,programId,armed]{
                if(cueEpoch!=armed)return;
                Source program(obs_frontend_get_current_scene(),obs_source_release);
                if(sceneId(program.get())!=programId)return;
                Source source(obs_get_source_by_uuid(id.toUtf8().constData()),obs_source_release);
                if(source&&obs_source_active(source.get())&&obs_source_media_get_state(source.get())==OBS_MEDIA_STATE_STOPPED)
                    obs_source_media_play_pause(source.get(),false);
            });
        }
    }
    previousProgram=programId;
    preparedPreview=sceneId(preview.get())!=programId?sceneId(preview.get()):QString();
    previousPlayers=players;
}
void stopScenePlayout(){++cueEpoch;++programEpoch;restoreReturnTransition();obs_frontend_remove_event_callback(onFrontendEvent,nullptr);}
obs_source_t *findRouterFilter(obs_source_t *source){
    obs_source_t *found=nullptr;
    if(source)obs_source_enum_filters(source,[](obs_source_t*,obs_source_t *item,void *opaque){
        auto &result=*static_cast<obs_source_t**>(opaque);
        if(!result&&!strcmp(obs_source_get_id(item),"sj_audio_router_send"))
            result=obs_source_get_ref(item);
    },&found);
    return found;
}

void applyPlayoutRoute(obs_source_t *source,const QString &mode,bool routerOwnsPa){
    if(!source)return;
    auto settings=obs_source_get_settings(source);
    const uint32_t current=obs_source_get_audio_mixers(source);
    Source router(routerOwnsPa?findRouterFilter(source):nullptr,obs_source_release);
    const bool paOnly=mode=="pa_only"&&(!routerOwnsPa||bool(router));
    if(paOnly&&current){
        obs_data_set_int(settings,"mediatap_previous_tracks",current);
        obs_source_set_audio_mixers(source,0);
    } else if(!paOnly&&!current&&obs_data_has_user_value(settings,"mediatap_previous_tracks")){
        obs_source_set_audio_mixers(source,uint32_t(obs_data_get_int(settings,"mediatap_previous_tracks")));
        obs_data_unset_user_value(settings,"mediatap_previous_tracks");
    }
    obs_source_set_monitoring_enabled(source,!routerOwnsPa&&mode!="output_only");
    obs_data_release(settings);
}
static void requestReturn(obs_source_t *owner, const std::shared_ptr<std::atomic<uint64_t>> &ticket,bool immediate){
    auto app=QCoreApplication::instance();
    if(!app||!obs_source_active(owner))return;
    auto cfg=obs_source_get_settings(owner);
    auto mode=QString::fromUtf8(obs_data_get_string(cfg,"end_mode"));
    const auto targetId=QByteArray(obs_data_get_string(cfg,"return_uuid"));
    const auto effect=QString::fromUtf8(obs_data_get_string(cfg,"return_transition"));
    const auto ms=int(obs_data_get_int(cfg,"return_ms"));
    obs_data_release(cfg);
    if(immediate&&!targetId.isEmpty())mode="return_scene";
    if(mode!="return_scene"&&mode!="preview_scene")return;
    auto weak=std::shared_ptr<obs_weak_source_t>(obs_source_get_weak_source(owner),obs_weak_source_release);
    const auto run=ticket->load(),epoch=programEpoch.load();
    const auto expected=obs_source_media_get_state(owner);
    QMetaObject::invokeMethod(app,[weak,ticket,run,epoch,mode,targetId,effect,ms,expected]{
        if(ticket->load()!=run||programEpoch.load()!=epoch)return;
        Source owner(obs_weak_source_get_source(weak.get()),obs_source_release);
        if(!owner||obs_source_removed(owner.get())||obs_source_media_get_state(owner.get())!=expected)return;
        Source program(obs_frontend_get_current_scene(),obs_source_release);
        QSet<QString> ids;
        QSet<obs_scene_t*> visited;
        if(program)collectPlayers(obs_scene_from_source(program.get()),ids,visited);
        if(!ids.contains(sceneId(owner.get())))return;
        const bool studio=obs_frontend_preview_program_mode_active();
        Source target(mode=="preview_scene"?(studio?obs_frontend_get_current_preview_scene():nullptr):
                      (targetId.isEmpty()?nullptr:obs_get_source_by_uuid(targetId.constData())),obs_source_release);
        if(!target||target.get()==program.get()||!obs_scene_from_source(target.get())){
            blog(LOG_WARNING,"[MediaTap Playout] Return scene unavailable; holding final frame");
            return;
        }
        chooseReturnTransition(effect,ms>0?ms:1000);
        if(studio){
            if(mode=="return_scene")obs_frontend_set_current_preview_scene(target.get());
            obs_frontend_preview_program_trigger_transition();
        }else obs_frontend_set_current_scene(target.get());
    },Qt::QueuedConnection);
}

bool cueScenePlayout(obs_source_t *source){
    if(!source||!obs_frontend_preview_program_mode_active())return false;
    auto contains=[source](obs_source_t *scene){
        QSet<QString> ids;
        QSet<obs_scene_t*> visited;
        if(scene)collectPlayers(obs_scene_from_source(scene),ids,visited);
        return ids.contains(sceneId(source));
    };
    Source preview(obs_frontend_get_current_preview_scene(),obs_source_release);
    if(contains(preview.get()))return true;
    Source program(obs_frontend_get_current_scene(),obs_source_release);
    if(contains(program.get()))return false;
    struct Candidate { decltype(contains) &matches; obs_source_t *scene=nullptr; int count=0; } candidate{contains};
    obs_enum_scenes([](void *data,obs_source_t *scene){
        auto &candidate=*static_cast<Candidate*>(data);
        if(candidate.matches(scene)){
            ++candidate.count;
            if(!candidate.scene)candidate.scene=obs_source_get_ref(scene);
        }
        return candidate.count<2;
    },&candidate);
    Source scene(candidate.scene,obs_source_release);
    if(candidate.count!=1||!scene)return false;
    obs_frontend_set_current_preview_scene(scene.get());
    return true;
}

static obs_source_info info{};
void registerScenePlayout()
{
    info.id="mediatap_playout_source";
    info.type=OBS_SOURCE_TYPE_INPUT;
    info.output_flags=OBS_SOURCE_VIDEO|OBS_SOURCE_CUSTOM_DRAW|OBS_SOURCE_AUDIO|OBS_SOURCE_CONTROLLABLE_MEDIA;
    info.get_name=[](void*){return "MediaTap Playout";};
    info.create=create;
    info.destroy=destroy;
    info.update=update;
    info.get_properties=properties;
    info.get_defaults=[](obs_data_t *cfg){obs_data_set_default_int(cfg,"rounds",1);obs_data_set_default_int(cfg,"fade_ms",300);};
    info.get_width=[](void *d){return uint32_t(read_value(((Player*)d)->width));};
    info.get_height=[](void *d){return uint32_t(read_value(((Player*)d)->height));};
    info.video_tick=tick;
    info.video_render=[](void *d,gs_effect_t*){
        auto p=(Player*)d;
        obs_source_t *c;
        { QMutexLocker guard(&p->lock); c=p->child?obs_source_get_ref(p->child):nullptr; }
        if(!c)return;
        const auto duration=read_value(p->duration);
        const auto position=read_value(p->time);
        const auto half=qMin<qint64>(read_value(p->fadeMs)/2,duration/2);
        const auto mediaState=state(p);
        const float gain=half>0&&(mediaState==OBS_MEDIA_STATE_PLAYING||mediaState==OBS_MEDIA_STATE_PAUSED)
            ?float(qBound(0LL,(read_value(p->fadeOut)?qMin(position,duration-position):position),half))/float(half):1.f;
        const auto width=obs_source_get_width(c),height=obs_source_get_height(c);
        if(gain<1.f&&width&&height){
            if(!p->fadeTexture)p->fadeTexture=gs_texrender_create(GS_RGBA,GS_ZS_NONE);
            if(p->fadeTexture)gs_texrender_reset(p->fadeTexture);
            if(p->fadeTexture&&gs_texrender_begin(p->fadeTexture,width,height)){
                vec4 clearColor{};
                gs_clear(GS_CLEAR_COLOR,&clearColor,0,0);
                gs_ortho(0,float(width),0,float(height),-100,100);
                obs_source_video_render(c);
                gs_texrender_end(p->fadeTexture);
                auto effect=obs_get_base_effect(OBS_EFFECT_DEFAULT);
                gs_effect_set_texture(gs_effect_get_param_by_name(effect,"image"),gs_texrender_get_texture(p->fadeTexture));
                gs_effect_set_float(gs_effect_get_param_by_name(effect,"multiplier"),gain);
                while(gs_effect_loop(effect,"DrawMultiply"))gs_draw_sprite(nullptr,0,width,height);
            } else obs_source_video_render(c);
        } else obs_source_video_render(c);
        obs_source_release(c);
    };
    info.deactivate=stop;
    info.media_play_pause=play_pause;
    info.media_stop=stop;
    info.media_restart=restart;
    info.media_next=[](void *d){step((Player*)d,1);};
    info.media_previous=[](void *d){step((Player*)d,-1);};
    info.media_get_state=state;
    info.media_set_time=[](void *data,int64_t time){
        auto p=static_cast<Player*>(data);
        QMutexLocker guard(&p->lock);
        const auto current=state(p);
        const auto duration=read_value(p->duration);
        if(!p->child||duration<=0||(current!=OBS_MEDIA_STATE_PLAYING&&current!=OBS_MEDIA_STATE_PAUSED))return;
        const auto position=qBound<int64_t>(0,time,duration-1);
        write_value(p->resync,true);
        obs_source_media_set_time(p->child,position);
        write_value(p->time,position);
    };
    info.media_get_time=[](void *d){return read_value(((Player*)d)->time);};
    info.media_get_duration=[](void *d){return read_value(((Player*)d)->duration);};
    obs_register_source(&info);
    obs_frontend_add_event_callback(onFrontendEvent,nullptr);
}
}
