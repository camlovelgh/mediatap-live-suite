#include <obs-frontend-api.h>
#include <windows.h>
#include <cstdio>
#include <atomic>

// Use actual libobs for playback while controlling the frontend's scene events.
static obs_source_t *programScene, *previewScene;
static bool studio = true;
static obs_frontend_event_cb frontendCallback;
static obs_source_t *testProgram(){return obs_source_get_ref(programScene);}
static obs_source_t *testPreview(){return obs_source_get_ref(previewScene);}
static bool testStudio(){return studio;}
static void testAdd(obs_frontend_event_cb cb,void *){frontendCallback=cb;}
static void testRemove(obs_frontend_event_cb,void *){frontendCallback=nullptr;}
#define obs_frontend_get_current_scene testProgram
#define obs_frontend_get_current_preview_scene testPreview
#define obs_frontend_preview_program_mode_active testStudio
#define obs_frontend_add_event_callback testAdd
#define obs_frontend_remove_event_callback testRemove
#include "../src/modules/scene-playout.cpp"

static std::atomic<int> audioPackets{0};
static std::atomic<unsigned> pictureHash{0};
static void audio(void *,obs_source_t *,const audio_data *,bool){++audioPackets;}
static void video(void *,video_data *frame){
	unsigned hash=0;
	for(int y=0;y<160;y+=4)
		for(int x=0;x<300;x+=4)
			hash=hash*31+frame->data[0][y*frame->linesize[0]+x];
	pictureHash=hash;
}
static bool waitState(obs_source_t *source,obs_media_state state,int timeout=5000){
	for(int elapsed=0;elapsed<timeout;elapsed+=25){
		if(obs_source_media_get_state(source)==state)return true;
		Sleep(25);
	}
	return false;
}
#define CHECK(expr) do { if(!(expr)){std::fprintf(stderr,"FAIL %d: %s\n",__LINE__,#expr);return 1;} } while(0)
int wmain(int argc,wchar_t **argv){
	CHECK(argc==3);
	SetDllDirectoryW(argv[1]);
	const QString base=QString::fromWCharArray(argv[1]);
	CHECK(obs_startup("en-US",nullptr,nullptr));
	obs_audio_info audioInfo{48000,SPEAKERS_STEREO};
	CHECK(obs_reset_audio(&audioInfo));
	obs_video_info videoInfo{};
	auto d3d=(base+"/libobs-d3d11.dll").toUtf8();
	videoInfo.graphics_module=d3d.constData();
	videoInfo.fps_num=30;
	videoInfo.fps_den=1;
	videoInfo.base_width=videoInfo.output_width=640;
	videoInfo.base_height=videoInfo.output_height=360;
	videoInfo.output_format=VIDEO_FORMAT_NV12;
	CHECK(obs_reset_video(&videoInfo)==0);
	auto modulePath=(base+"/../../core/obs-ffmpeg/").toUtf8();
	obs_module_t *module=nullptr;
	CHECK(obs_open_module(&module,(modulePath+"obs-ffmpeg.dll").constData(),(modulePath+"data").constData())==0);
	CHECK(obs_init_module(module));
	mediatap::registerScenePlayout();
	auto settings=obs_data_create();
	mediatap::storeList(settings,{QString::fromWCharArray(argv[2])},{{1},1});
	auto source=obs_source_create("mediatap_playout_source","MediaTap smoke test",settings,nullptr);
	obs_data_release(settings);
	CHECK(source);
	auto live=obs_scene_create_private("Live");
	auto cue=obs_scene_create_private("Cue");
	obs_scene_add(cue,source);
	programScene=obs_scene_get_source(cue);
	obs_set_output_source(0,programScene);
	obs_source_add_audio_capture_callback(source,audio,nullptr);
	obs_add_raw_video_callback(nullptr,video,nullptr);
	frontendCallback(OBS_FRONTEND_EVENT_FINISHED_LOADING,nullptr);
	Sleep(600);
	const unsigned firstFrame=pictureHash;
	CHECK(firstFrame!=0&&audioPackets==0&&obs_source_media_get_state(source)==OBS_MEDIA_STATE_STOPPED);
	obs_source_set_audio_mixers(source,5);
	mediatap::applyPlayoutRoute(source,"pa_only");
	CHECK(obs_source_get_audio_mixers(source)==0&&obs_source_get_monitoring_enabled(source));
	mediatap::applyPlayoutRoute(source,"output_only");
	CHECK(obs_source_get_audio_mixers(source)==5&&!obs_source_get_monitoring_enabled(source));
	programScene=obs_scene_get_source(live);
	previewScene=obs_scene_get_source(cue);
	obs_set_output_source(0,programScene);
	frontendCallback(OBS_FRONTEND_EVENT_SCENE_CHANGED,nullptr);
	Sleep(200);
	CHECK(audioPackets==0);
	programScene=previewScene;
	obs_set_output_source(0,programScene);
	frontendCallback(OBS_FRONTEND_EVENT_TRANSITION_STOPPED,nullptr);
	CHECK(waitState(source,OBS_MEDIA_STATE_PLAYING));
	CHECK(waitState(source,OBS_MEDIA_STATE_ENDED));
	Sleep(250);
	const auto finalFrame=pictureHash.load();
	const auto finalPackets=audioPackets.load();
	Sleep(450);
	CHECK(finalFrame!=0&&finalFrame!=firstFrame&&pictureHash==finalFrame);
	CHECK(audioPackets==finalPackets&&finalPackets>0);
	obs_source_media_play_pause(source,false);
	CHECK(waitState(source,OBS_MEDIA_STATE_PLAYING));
	obs_remove_raw_video_callback(video,nullptr);
	obs_source_remove_audio_capture_callback(source,audio,nullptr);
	obs_set_output_source(0,nullptr);
	obs_scene_release(live);
	obs_scene_release(cue);
	obs_source_release(source);
	mediatap::stopScenePlayout();
	obs_wait_for_destroy_queue();
	obs_shutdown();
	std::puts("PASS manual startup, studio promotion, final frame, final silence, replay, PA tracks");
}
