// Scene-source playout contributed by SunjooAn.
#include "scene-playout.hpp"
#include <obs-frontend-api.h>
#include <atomic>
#include <memory>
#include <QSet>
#include <util/platform.h>
#include <QMutex>
#include <graphics/vec4.h>
#include <array>
#include <cmath>
#include <QFileInfo>
namespace mediatap {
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
    QStringList paths;
    Repeats repeats;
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
    std::array<QList<float>,MAX_AV_PLANES> faded;
    for(unsigned i=0;i<MAX_AV_PLANES;i++){
        out.data[i]=in->data[i];
        if(!in->data[i]||half<=0||!out.samples_per_sec)continue;
        if(position>=half && position+qint64(out.frames)*1000/out.samples_per_sec<=duration-half)continue;
        auto samples=reinterpret_cast<const float*>(in->data[i]);
        auto &buffer=faded[i];
        buffer.resize(out.frames);
        for(uint32_t j=0;j<out.frames;++j){
            auto t=position+qint64(j)*1000/out.samples_per_sec;
            auto gain=float(qBound(0LL,(read_value(p->fadeOut)?qMin(t,duration-t):t),half))/float(half);
            buffer[j]=samples[j]*gain;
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
static void update(void *data,obs_data_t *cfg)
{
    auto p=(Player*)data;
    QMutexLocker guard(&p->lock);
    discard(p);

    write_value(p->fadeMs,qBound(0,int(obs_data_get_int(cfg,"fade_ms")),5000));
    p->paths=playlist(cfg,&p->repeats);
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
    proc_handler_add(obs_source_get_proc_handler(owner),"void sj_status(out int index, out int play, out int round, out int peak)",[](void *data,calldata_t *cd){
        calldata_set_int(cd,"peak",((Player*)data)->peak.exchange(0));
        calldata_set_int(cd,"play",read_value(((Player*)data)->play));
        calldata_set_int(cd,"round",read_value(((Player*)data)->round));
        calldata_set_int(cd,"index",read_value(((Player*)data)->index));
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

    if (p->index || p->play!=1 || p->round!=1 || state(p)!=OBS_MEDIA_STATE_STOPPED) prepare(p,0);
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
            if(!read_value(p->fadeOut)){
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
            if(next.advance(p->repeats)){
                prepare(p,next.index,next.play,next.round);
                play_pause(p,false);
            }
            else {
                write_value(p->state,OBS_MEDIA_STATE_ENDED);
                write_value(p->time,read_value(p->duration));
                discard(p);
                obs_source_media_ended(p->owner);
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
    preload(p);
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
static QSet<QString> previousPlayers;
static void onFrontendEvent(enum obs_frontend_event event,void *){
    switch(event){
    case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING:
    case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP:
    case OBS_FRONTEND_EVENT_EXIT:
        previousProgram.clear(); preparedPreview.clear(); previousPlayers.clear();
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
    const bool studio=obs_frontend_preview_program_mode_active();
    Source preview(studio?obs_frontend_get_current_preview_scene():nullptr,obs_source_release);
    QSet<QString> players;
    QSet<obs_scene_t*> visited;
    if(program)collectPlayers(obs_scene_from_source(program.get()),players,visited);
    if(event==OBS_FRONTEND_EVENT_TRANSITION_STOPPED&&studio&&!preparedPreview.isEmpty()&&
       preparedPreview==programId&&programId!=previousProgram){
        for(const auto &id:players-previousPlayers){
            Source source(obs_get_source_by_uuid(id.toUtf8().constData()),obs_source_release);
            if(source&&obs_source_media_get_state(source.get())==OBS_MEDIA_STATE_STOPPED)
                obs_source_media_play_pause(source.get(),false);
        }
    }
    previousProgram=programId;
    preparedPreview=sceneId(preview.get())!=programId?sceneId(preview.get()):QString();
    previousPlayers=players;
}
void stopScenePlayout(){obs_frontend_remove_event_callback(onFrontendEvent,nullptr);}
void applyPlayoutRoute(obs_source_t *source,const QString &mode){
    if(!source)return;
    auto settings=obs_source_get_settings(source);
    const uint32_t current=obs_source_get_audio_mixers(source);
    const bool paOnly=mode=="pa_only";
    if(paOnly&&current){
        obs_data_set_int(settings,"mediatap_previous_tracks",current);
        obs_source_set_audio_mixers(source,0);
    } else if(!paOnly&&!current&&obs_data_has_user_value(settings,"mediatap_previous_tracks")){
        obs_source_set_audio_mixers(source,uint32_t(obs_data_get_int(settings,"mediatap_previous_tracks")));
        obs_data_unset_user_value(settings,"mediatap_previous_tracks");
    }
    obs_source_set_monitoring_enabled(source,mode!="output_only");
    obs_data_release(settings);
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
    info.get_defaults=[](obs_data_t *cfg){obs_data_set_default_int(cfg,"rounds",1);};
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
    info.media_get_time=[](void *d){return read_value(((Player*)d)->time);};
    info.media_get_duration=[](void *d){return read_value(((Player*)d)->duration);};
    obs_register_source(&info);
    obs_frontend_add_event_callback(onFrontendEvent,nullptr);
}
}
