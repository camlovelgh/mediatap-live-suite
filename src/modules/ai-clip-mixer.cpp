#include "ai-clip-mixer.hpp"
#include "pa-output.hpp"
#include "playout-source.hpp"
#include <cstring>
#include "plugin-support.hpp"

#include <obs-audio-controls.h>
#include <obs-frontend-api.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QPointer>
#include <QTimer>

#include <algorithm>
#include <cmath>
#include <memory>

namespace mediatap {

namespace {
constexpr const char *kInternalSceneNames[2] = {
	"mediatap_playout_scene_a",
	"mediatap_playout_scene_b"
};
constexpr const char *kInternalDeckNames[2] = {
	"mediatap_playout_deck_a",
	"mediatap_playout_deck_b"
};

constexpr int kFadeTickMs = 20;
constexpr int kPlayoutTickMs = 50;
constexpr int64_t kHardLockMs = 1500;
constexpr int64_t kConfirmPlayingMinTimeMs = 200;
constexpr int64_t kPreloadMinTimeMs = 1000;
constexpr int64_t kCrossfadeMinDurationMs = 2000;
constexpr int64_t kCrossfadeMinTimeMs = 1000;
constexpr int64_t kCrossfadeLeadMs = 450;
constexpr int64_t kCrossfadeConfirmMinElapsedMs = 250;
constexpr int64_t kStuckRecoveryTimeoutMs = 3500;
constexpr int kReturnFallbackMinMs = 1200;
constexpr int kReturnFallbackMaxMs = 5000;
constexpr double kMinDb = -96.0;
} // namespace

AiClipMixer::AiClipMixer(QObject *parent)
	: QObject(parent),
	  m_fadeTimer(new QTimer(this)),
	  m_playoutTimer(new QTimer(this)),
	  m_broadcastTimer(new QTimer(this)),
	  m_returnFallbackTimer(new QTimer(this)),
	  m_activateDelayTimer(new QTimer(this))
{
	last_switch_time_ = std::chrono::steady_clock::now() - std::chrono::seconds(10);

	m_fadeTimer->setInterval(kFadeTickMs);
	connect(m_fadeTimer, &QTimer::timeout, this, &AiClipMixer::onFadeTimerTick);

	m_playoutTimer->setInterval(kPlayoutTickMs);
	connect(m_playoutTimer, &QTimer::timeout, this, &AiClipMixer::onPlayoutTimerTick);
	m_broadcastTimer->setTimerType(Qt::PreciseTimer);
	m_broadcastTimer->setInterval(10);
	connect(m_broadcastTimer, &QTimer::timeout, this, [this] {
		updatePaMix();
		if (m_broadcastAudio && m_playoutInput)
			m_broadcastAudio->send(m_playoutInput);
	});

	m_returnFallbackTimer->setSingleShot(true);
	connect(m_returnFallbackTimer, &QTimer::timeout, this, [this]() {
		onReturnFallbackTimeout();
	});

	m_activateDelayTimer->setSingleShot(true);
	connect(m_activateDelayTimer, &QTimer::timeout, this, [this]() {
		m_activateDelayPending = false;
		if (m_shuttingDown || m_playState != PlayState::PREVIEW_STANDBY) {
			return;
		}
		if (!isPublicPlayoutSceneOnProgram()) {
			mt_info("[Playout] Activate delay timer expired but playout scene is no longer on Program; restoring audio");
			restoreAudioImmediate(false);
			return;
		}
		mt_info("[Playout] Activate delay (%dms) elapsed -> starting cued playback on Deck A",
			m_config.activateDelayMs);
		startPlaybackFromCuedDeckA();
	});

	loadPresets();
}

void AiClipMixer::cancelActivateDelayTimer(bool restoreAudioIfPending)
{
	const bool wasPending = m_activateDelayPending;
	m_activateDelayPending = false;
	if (m_activateDelayTimer && m_activateDelayTimer->isActive()) {
		m_activateDelayTimer->stop();
	}
	if (wasPending && restoreAudioIfPending) {
		restoreAudioImmediate(false);
	}
}

AiClipMixer::~AiClipMixer()
{
	shutdown();
}

void AiClipMixer::shutdown()
{
	m_shuttingDown = true;
	play_session_id_.fetch_add(1);

	cancelActivateDelayTimer(false);
	if (m_playoutTimer && m_playoutTimer->isActive()) {
		m_playoutTimer->stop();
	}
	if (m_returnFallbackTimer && m_returnFallbackTimer->isActive()) {
		m_returnFallbackTimer->stop();
	}

	m_pendingClipEnd = false;
	m_pendingClipEndSession = 0;
	m_isPaused = false;
	m_standbyHoldPending = false;
	m_cuedSeekMs = 0;

	disconnectMediaEnded();
	restoreAudioImmediate(false);
	restoreSavedTransition();
	releaseInternalDecks();
	m_playState = PlayState::IDLE;
}

void AiClipMixer::onSceneCollectionReset()
{
	if (m_shuttingDown) {
		return;
	}

	m_waitingForReturnScene = false;
	play_session_id_.fetch_add(1);
	cancelActivateDelayTimer(false);
	if (m_playoutTimer && m_playoutTimer->isActive()) {
		m_playoutTimer->stop();
	}
	if (m_returnFallbackTimer && m_returnFallbackTimer->isActive()) {
		m_returnFallbackTimer->stop();
	}

	m_pendingClipEnd = false;
	m_pendingClipEndSession = 0;
	next_preloaded_ = false;
	preloaded_file_path_.clear();
	preloaded_item_id_.clear();
	m_returnAfterCurrent = false;
	m_standbyHoldPending = false;
	m_cuedSeekMs = 0;
	resetPauseState();

	disconnectMediaEnded();
	restoreAudioImmediate(false);
	restoreSavedTransition();
	releaseInternalDecks();
	setPlayState(PlayState::IDLE);
}

void AiClipMixer::setQueueCallbacks(PeekNextClipCallback peekCb, CommitNextClipCallback commitCb)
{
	m_peekNextClipCallback = std::move(peekCb);
	m_commitNextClipCallback = std::move(commitCb);
}

void AiClipMixer::setReturnAfterCurrent(bool enabled)
{
	if (m_returnAfterCurrent == enabled) {
		return;
	}
	m_returnAfterCurrent = enabled;
	if (m_returnAfterCurrent) {
		next_preloaded_ = false;
		preloaded_file_path_.clear();
		preloaded_item_id_.clear();
	}
	mt_info("[Playout] Return after current set to %s", m_returnAfterCurrent ? "true" : "false");
}

bool AiClipMixer::isNoneLabel(const QString &name)
{
	const QString trimmed = name.trimmed();
	return trimmed.isEmpty() ||
	       trimmed == QString::fromUtf8(kNoneAudioLabel) ||
	       trimmed == QStringLiteral("[None]");
}

bool AiClipMixer::isKeepTransitionLabel(const QString &name)
{
	const QString trimmed = name.trimmed();
	return trimmed.isEmpty() ||
	       trimmed == QString::fromUtf8(kKeepTransitionLabel) ||
	       trimmed == QStringLiteral("[Keep Current]");
}

bool AiClipMixer::isCutClipTransition(const QString &modeOrName)
{
	const QString t = modeOrName.trimmed();
	return t.compare(QStringLiteral("cut"), Qt::CaseInsensitive) == 0 ||
	       t.compare(QStringLiteral("컷"), Qt::CaseInsensitive) == 0 ||
	       t.compare(QStringLiteral("컷 (즉시 전환)"), Qt::CaseInsensitive) == 0 ||
	       t.compare(QStringLiteral("자르기"), Qt::CaseInsensitive) == 0;
}

QString AiClipMixer::normalizeClipTransitionMode(const QString &raw, bool allowEmpty)
{
	const QString trimmed = raw.trimmed();
	if (allowEmpty && trimmed.isEmpty()) {
		return QString();
	}
	return isCutClipTransition(trimmed) ? QStringLiteral("cut") : QStringLiteral("fade");
}

bool AiClipMixer::isPublicPlayoutSceneInPreview() const
{
	if (m_shuttingDown || !m_publicPlayoutScene ||
	    !obs_frontend_preview_program_mode_active()) {
		return false;
	}
	const obs_source_t *pubSrc = obs_scene_get_source(m_publicPlayoutScene);
	if (!pubSrc) {
		return false;
	}
	obs_source_t *curPvw = obs_frontend_get_current_preview_scene();
	const bool match = (curPvw == pubSrc);
	if (curPvw) {
		obs_source_release(curPvw);
	}
	return match;
}

bool AiClipMixer::restorePreviewScene()
{
	if (m_shuttingDown || !ensureInternalDecks() || !m_publicPlayoutScene) {
		return false;
	}
	if (!obs_frontend_preview_program_mode_active()) {
		obs_frontend_set_preview_program_mode(true);
	}
	obs_frontend_set_current_preview_scene(obs_scene_get_source(m_publicPlayoutScene));
	return isPublicPlayoutSceneInPreview();
}

bool AiClipMixer::seekActiveDeck(int64_t targetMs)
{
	if (m_shuttingDown || m_playState == PlayState::IDLE ||
	    m_playState == PlayState::RETURNING || m_standbyHoldPending) {
		return false;
	}

	obs_source_t *deck = activeDeckSource();
	if (!deck) {
		return false;
	}

	const int64_t durationMs = obs_source_media_get_duration(deck);
	if (durationMs <= 0) {
		return false;
	}

	const int64_t maxSeekMs = std::max<int64_t>(0, durationMs - 60);
	const int64_t clampedMs = std::clamp<int64_t>(targetMs, 0, maxSeekMs);
	m_rewoundPlayback = false;
	obs_source_media_set_time(deck, clampedMs);

	if (m_isPaused || m_playState == PlayState::STANDBY || m_playState == PlayState::PREVIEW_STANDBY) {
		m_cuedSeekMs = clampedMs;
	} else if (m_playState == PlayState::STARTING || m_playState == PlayState::CROSSFADING) {
		markSwitchTimestamp();
	}
	return true;
}

bool AiClipMixer::getActiveDeckProgress(int64_t &outCurrentMs, int64_t &outDurationMs) const
{
	if (m_shuttingDown || m_playState == PlayState::IDLE || m_playState == PlayState::RETURNING) {
		return false;
	}

	obs_source_t *deck = activeDeckSource();
	if (!deck) {
		return false;
	}

	const enum obs_media_state mediaState = obs_source_media_get_state(deck);
	const int64_t durationMs = obs_source_media_get_duration(deck);
	const int64_t currentMs = obs_source_media_get_time(deck);

	if (durationMs <= 0 || currentMs < 0) {
		return false;
	}

	if (m_playState == PlayState::STANDBY || m_playState == PlayState::PREVIEW_STANDBY) {
		if (m_standbyHoldPending || durationMs <= 0) {
			return false;
		}
		outCurrentMs = std::clamp<int64_t>(m_cuedSeekMs, 0, durationMs);
		outDurationMs = durationMs;
		return true;
	}

	// Avoid flashing stale tail time right after STARTING/CROSSFADING switch
	if ((m_playState == PlayState::STARTING || m_playState == PlayState::CROSSFADING) &&
	    msSinceLastSwitch() < kCrossfadeConfirmMinElapsedMs &&
	    (mediaState != OBS_MEDIA_STATE_PLAYING || (durationMs - currentMs) <= kCrossfadeLeadMs)) {
		return false;
	}

	outCurrentMs = currentMs;
	outDurationMs = durationMs;
	return true;
}

bool AiClipMixer::getActiveDeckAudioLevel(
	float &outPeakDb, float &outMagDb, bool &outHasAudio) const
{
	if (m_shuttingDown || m_playState == PlayState::IDLE || m_playState == PlayState::RETURNING) {
		outPeakDb = -60.0f;
		outMagDb = -60.0f;
		outHasAudio = false;
		return false;
	}

	outPeakDb = m_audioPeakDb.load();
	outMagDb = m_audioMagDb.load();
	outHasAudio = m_audioHasSignal.load();
	return true;
}

void AiClipMixer::onVolmeterUpdated(
	void *param, const float magnitude[MAX_AUDIO_CHANNELS],
	const float peak[MAX_AUDIO_CHANNELS], const float input_peak[MAX_AUDIO_CHANNELS])
{
	Q_UNUSED(input_peak);
	auto *self = static_cast<AiClipMixer *>(param);
	if (!self || self->m_shuttingDown) {
		return;
	}

	float maxPeak = -60.0f;
	float maxMag = -60.0f;
	for (int ch = 0; ch < 2 && ch < MAX_AUDIO_CHANNELS; ++ch) {
		if (std::isfinite(peak[ch])) {
			maxPeak = std::max(maxPeak, peak[ch]);
		}
		if (std::isfinite(magnitude[ch])) {
			maxMag = std::max(maxMag, magnitude[ch]);
		}
	}

	maxPeak = std::clamp(maxPeak, -60.0f, 0.0f);
	maxMag = std::clamp(maxMag, -60.0f, 0.0f);
	self->m_audioPeakDb.store(maxPeak);
	self->m_audioMagDb.store(maxMag);
	if (maxPeak > -59.5f || maxMag > -59.5f) {
		self->m_audioHasSignal.store(true);
	}
}

void AiClipMixer::forwardPaAudio(void *data, obs_source_t *source, const audio_data *audio, bool muted)
{
	auto *self = static_cast<AiClipMixer *>(data);
	if (muted || !audio->data[0])
		return;
	const size_t deck = source == self->m_deckSource[0] ? 0 : 1;
	self->m_broadcastAudio->push(deck, *audio);
	const auto *left = reinterpret_cast<const float *>(audio->data[0]);
	const auto *right = self->m_paStereo ? reinterpret_cast<const float *>(audio->data[1]) : nullptr;
	self->m_paOutput->push(deck, left, right, audio->frames);
}

void AiClipMixer::updatePaMix()
{
	if (!m_paOutput || !m_broadcastAudio)
		return;
	if (m_isPaused ||
	    (m_playState != PlayState::STARTING && m_playState != PlayState::PLAYING &&
	     m_playState != PlayState::CROSSFADING)) {
		m_paOutput->setMix(0.f, 0.f);
		m_broadcastAudio->setLevels(0.f, 0.f);
		m_broadcastTimer->stop();
		return;
	}
	if (!m_broadcastTimer->isActive())
		m_broadcastTimer->start();
	const float progress = m_abMixer
		? std::clamp(obs_transition_get_time(m_abMixer), 0.f, 1.f) : 1.f;
	const float a = m_activeIsB ? 1.f - progress : progress;
	const float b = m_activeIsB ? progress : 1.f - progress;
	const double broadcastDb = m_config.mediaVolumeDb;
	m_broadcastAudio->setLevels(broadcastDb <= -60.0 ? 0.f : a * dbToMul(broadcastDb + m_deckGainDb[0]),
				    broadcastDb <= -60.0 ? 0.f : b * dbToMul(broadcastDb + m_deckGainDb[1]));
	if (m_config.mediaAudioMode == QStringLiteral("output_only"))
		m_paOutput->setMix(0.f, 0.f);
	else
		m_paOutput->setMix(a * dbToMul(m_deckGainDb[0]), b * dbToMul(m_deckGainDb[1]));
}

void AiClipMixer::applyMediaAudioRouting()
{
	for (auto *deck : m_deckSource) {
		if (!deck)
			continue;
		obs_source_set_monitoring_enabled(deck, false);
	}
	if (m_playoutInput) {
		auto *settings = obs_source_get_private_settings(m_playoutInput);
		const char *savedTracks = "mediatap_broadcast_tracks";
		if (m_config.mediaAudioMode == QStringLiteral("pa_only")) {
			if (!obs_data_has_user_value(settings, savedTracks))
				obs_data_set_int(settings, savedTracks, obs_source_get_audio_mixers(m_playoutInput));
			obs_source_set_audio_mixers(m_playoutInput, 0);
		} else if (obs_data_has_user_value(settings, savedTracks)) {
			obs_source_set_audio_mixers(m_playoutInput, static_cast<uint32_t>(obs_data_get_int(settings, savedTracks)));
			obs_data_unset_user_value(settings, savedTracks);
		}
		obs_data_release(settings);
	}
	if (m_paOutput) {
		const bool paEnabled = m_config.mediaAudioMode != QStringLiteral("output_only");
		m_paOutput->configure(m_config.paDevice, paEnabled ? m_paRate : 0);
		m_paOutput->volume = dbToMul(m_config.paVolumeDb);
	}
	updatePaMix();
	applyMediaVolume();
}

void AiClipMixer::applyMediaVolume()
{
	for (int i = 0; i < 2; ++i) {
		if (!m_deckSource[i]) {
			continue;
		}
		float volMul = 0.0f;
		if (m_config.mediaVolumeDb > -60.0) {
			const double totalDb = std::clamp(
				m_config.mediaVolumeDb + m_deckGainDb[i], -60.0, 12.0);
			volMul = dbToMul(totalDb);
		}
		obs_source_set_volume(m_deckSource[i], volMul);
	}
}

void AiClipMixer::setMediaVolumeDb(double db, bool save)
{
	m_config.mediaVolumeDb = std::clamp(db, -60.0, 0.0);
	applyMediaVolume();
	if (save) {
		savePresets();
	}
}

void AiClipMixer::resetPauseState()
{
	if (m_isPaused) {
		m_isPaused = false;
		emit pauseStateChanged(false);
	}
}

void AiClipMixer::togglePause()
{
	setPaused(!m_isPaused);
}

void AiClipMixer::setPaused(bool paused)
{
	if (m_shuttingDown || !isActive() ||
	    m_playState == PlayState::RETURNING ||
	    m_playState == PlayState::STANDBY ||
	    m_playState == PlayState::PREVIEW_STANDBY) {
		return;
	}
	if (m_isPaused == paused) {
		return;
	}

	obs_source_t *deck = activeDeckSource();
	if (!deck) {
		return;
	}

	if (paused) {
		play_session_id_.fetch_add(1);
		m_pendingClipEnd = false;
		m_pendingClipEndSession = 0;
		disconnectMediaEnded();
		obs_source_set_muted(deck, true);
		if (m_paOutput)
			m_paOutput->setMix(0.f, 0.f);
		obs_source_media_play_pause(deck, true);
		obs_source_media_set_time(deck, 0);
		m_cuedSeekMs = 0;
		m_isPaused = true;
		mt_info("[Playout] Paused and rewound to frame 0 on Deck %c",
			m_activeIsB ? 'B' : 'A');
	} else {
		play_session_id_.fetch_add(1);
		m_pendingClipEnd = false;
		m_pendingClipEndSession = 0;
		markSwitchTimestamp();
		m_rewoundPlayback = m_cuedSeekMs == 0;
		connectMediaEnded(deck);
		obs_source_set_muted(deck, false);
		applyMediaVolume();
		if (obs_source_media_get_state(deck) == OBS_MEDIA_STATE_PAUSED)
			obs_source_media_play_pause(deck, false);
		else
			obs_source_media_restart(deck);
		m_isPaused = false;
		mt_info("[Playout] Resumed from frame 0 on Deck %c",
			m_activeIsB ? 'B' : 'A');
	}
	updatePaMix();
	emit pauseStateChanged(m_isPaused);
}

void AiClipMixer::attachVolmeterToDeck(obs_source_t *deck)
{
	m_audioPeakDb.store(-60.0f);
	m_audioMagDb.store(-60.0f);
	m_audioHasSignal.store(false);

	if (!deck) {
		detachVolmeter();
		return;
	}

	if (!m_volmeter) {
		m_volmeter = obs_volmeter_create(OBS_FADER_LOG);
		if (m_volmeter) {
			obs_volmeter_add_callback(m_volmeter, &AiClipMixer::onVolmeterUpdated, this);
		}
	}

	if (m_volmeter) {
		obs_volmeter_detach_source(m_volmeter);
		obs_volmeter_attach_source(m_volmeter, deck);
	}
}

void AiClipMixer::detachVolmeter()
{
	if (m_volmeter) {
		obs_volmeter_detach_source(m_volmeter);
	}
	m_audioPeakDb.store(-60.0f);
	m_audioMagDb.store(-60.0f);
	m_audioHasSignal.store(false);
}

void AiClipMixer::destroyVolmeter()
{
	if (m_volmeter) {
		obs_volmeter_remove_callback(m_volmeter, &AiClipMixer::onVolmeterUpdated, this);
		obs_volmeter_detach_source(m_volmeter);
		obs_volmeter_destroy(m_volmeter);
		m_volmeter = nullptr;
	}
	m_audioPeakDb.store(-60.0f);
	m_audioMagDb.store(-60.0f);
	m_audioHasSignal.store(false);
}

bool AiClipMixer::ensurePlayoutSceneReady()
{
	if (m_shuttingDown) {
		return false;
	}
	return ensureInternalDecks();
}

void AiClipMixer::onPublicSceneActivateSignal(void *data, calldata_t *cd)
{
	Q_UNUSED(cd);
	auto *self = static_cast<AiClipMixer *>(data);
	if (!self || self->m_shuttingDown) {
		return;
	}
	QPointer<AiClipMixer> safeSelf(self);
	QMetaObject::invokeMethod(
		self,
		[safeSelf]() {
			if (safeSelf && !safeSelf->m_shuttingDown) {
				safeSelf->handlePublicSceneActivated();
			}
		},
		Qt::QueuedConnection);
}

void AiClipMixer::onPublicSceneDeactivateSignal(void *data, calldata_t *cd)
{
	Q_UNUSED(cd);
	auto *self = static_cast<AiClipMixer *>(data);
	if (!self || self->m_shuttingDown) {
		return;
	}
	QPointer<AiClipMixer> safeSelf(self);
	QMetaObject::invokeMethod(
		self,
		[safeSelf]() {
			if (safeSelf && !safeSelf->m_shuttingDown) {
				safeSelf->handlePublicSceneDeactivated();
			}
		},
		Qt::QueuedConnection);
}

void AiClipMixer::connectPublicSceneSignals(obs_source_t *publicSceneSource)
{
	disconnectPublicSceneSignals();
	if (!publicSceneSource) {
		return;
	}
	signal_handler_t *sh = obs_source_get_signal_handler(publicSceneSource);
	if (sh) {
		signal_handler_connect(sh, "activate", &AiClipMixer::onPublicSceneActivateSignal, this);
		signal_handler_connect(sh, "deactivate", &AiClipMixer::onPublicSceneDeactivateSignal, this);
		m_connectedPublicSceneWeak = obs_source_get_weak_source(publicSceneSource);
	}
}

void AiClipMixer::disconnectPublicSceneSignals()
{
	if (!m_connectedPublicSceneWeak) {
		return;
	}
	obs_source_t *src = obs_weak_source_get_source(m_connectedPublicSceneWeak);
	if (src) {
		signal_handler_t *sh = obs_source_get_signal_handler(src);
		if (sh) {
			signal_handler_disconnect(sh, "activate", &AiClipMixer::onPublicSceneActivateSignal, this);
			signal_handler_disconnect(sh, "deactivate", &AiClipMixer::onPublicSceneDeactivateSignal, this);
		}
		obs_source_release(src);
	}
	obs_weak_source_release(m_connectedPublicSceneWeak);
	m_connectedPublicSceneWeak = nullptr;
}

bool AiClipMixer::isPublicPlayoutSceneOnProgram() const
{
	if (!m_publicPlayoutScene) {
		return false;
	}
	const obs_source_t *pubSrc = obs_scene_get_source(m_publicPlayoutScene);
	if (!pubSrc) {
		return false;
	}
	if (obs_source_active(pubSrc)) {
		return true;
	}
	obs_source_t *cur = obs_frontend_get_current_scene();
	const bool match = (cur == pubSrc);
	if (cur) {
		obs_source_release(cur);
	}
	return match;
}

bool AiClipMixer::ensureInternalDecks()
{
	if (m_publicPlayoutScene && m_abMixer &&
	    m_deckScene[0] && m_deckScene[1] &&
	    m_deckSource[0] && m_deckSource[1]) {
		syncDeckCanvasBounds();
		return true;
	}

	releaseInternalDecks();

	// 1. Find or create the single public playout scene in OBS Scene List (for Preview & Stream Deck)
	obs_source_t *existingSceneSrc = obs_get_source_by_name(kPublicPlayoutSceneName);
	if (existingSceneSrc) {
		obs_scene_t *existingScene = obs_scene_from_source(existingSceneSrc);
		if (existingScene) {
			m_publicPlayoutScene = obs_scene_get_ref(existingScene);
		}
		obs_source_release(existingSceneSrc);
	}
	if (!m_publicPlayoutScene) {
		m_publicPlayoutScene = obs_scene_create(kPublicPlayoutSceneName);
	}
	if (!m_publicPlayoutScene) {
		mt_error("[Playout] Failed to create or acquire public playout scene '%s'",
			 kPublicPlayoutSceneName);
		return false;
	}

	// 2. Create internal private fade_transition A/B mixer so multi-clip crossfades never touch OBS global transitions
	m_abMixer = obs_source_create_private("fade_transition", "[MediaTap] 비디오 엔진", nullptr);
	if (!m_abMixer) {
		mt_error("[Playout] Failed to create internal fade_transition A/B mixer");
		releaseInternalDecks();
		return false;
	}

	// 3. Create internal private A/B deck scenes and ffmpeg_source decks
	for (int i = 0; i < 2; ++i) {
		m_deckScene[i] = obs_scene_create_private(kInternalSceneNames[i]);
		if (!m_deckScene[i]) {
			mt_error("[Playout] Failed to create private playout scene %d", i);
			releaseInternalDecks();
			return false;
		}

		obs_data_t *initSettings = obs_data_create();
		obs_data_set_bool(initSettings, "is_local_file", true);
		obs_data_set_bool(initSettings, "looping", false);
		obs_data_set_bool(initSettings, "restart_on_activate", true);
		obs_data_set_bool(initSettings, "clear_on_media_end", false);
		obs_data_set_bool(initSettings, "close_when_inactive", true);
		m_deckSource[i] = obs_source_create_private(
			"ffmpeg_source", kInternalDeckNames[i], initSettings);
		obs_data_release(initSettings);

		if (!m_deckSource[i]) {
			mt_error("[Playout] Failed to create private ffmpeg_source %d", i);
			releaseInternalDecks();
			return false;
		}
		obs_source_set_async_unbuffered(m_deckSource[i], true);

		m_deckItem[i] = obs_scene_add(m_deckScene[i], m_deckSource[i]);
		if (!m_deckItem[i]) {
			mt_error("[Playout] Failed to add private deck %d to private scene", i);
			releaseInternalDecks();
			return false;
		}
	}

	obs_transition_set(m_abMixer, obs_scene_get_source(m_deckScene[0]));

	const char *engineName = "[MediaTap] 비디오 엔진";
	m_abMixerItem = obs_scene_find_source(m_publicPlayoutScene, engineName);
	if (m_abMixerItem) {
		auto *existing = obs_sceneitem_get_source(m_abMixerItem);
		if (qstrcmp(obs_source_get_id(existing), kPlayoutInputId) == 0) {
			m_playoutInput = obs_source_get_ref(existing);
		} else {
			obs_sceneitem_remove(m_abMixerItem);
			m_abMixerItem = nullptr;
		}
	}
	if (!m_playoutInput)
		m_playoutInput = obs_source_create(kPlayoutInputId, engineName, nullptr, nullptr);
	if (!m_playoutInput) {
		releaseInternalDecks();
		return false;
	}
	static_cast<PlayoutSource *>(obs_obj_get_data(m_playoutInput))->setChild(m_abMixer);
	if (!m_abMixerItem)
		m_abMixerItem = obs_scene_add(m_publicPlayoutScene, m_playoutInput);
	if (!m_abMixerItem) {
		mt_error("[Playout] Failed to attach A/B mixer to public playout scene");
		releaseInternalDecks();
		return false;
	}
	obs_sceneitem_set_order(m_abMixerItem, OBS_ORDER_MOVE_BOTTOM);
	obs_sceneitem_set_locked(m_abMixerItem, true);

	if (auto *item = obs_scene_find_source(m_publicPlayoutScene, "[MediaTap] 비디오 엔진 · PA")) {
		auto *source = obs_sceneitem_get_source(item);
		if (strcmp(obs_source_get_id(source), "mediatap_playout_pa") == 0)
			obs_sceneitem_remove(item);
	}
	obs_audio_info audioInfo{};
	if (obs_get_audio_info(&audioInfo)) {
		m_paRate = audioInfo.samples_per_sec;
		m_paStereo = audioInfo.speakers != SPEAKERS_MONO;
		m_broadcastAudio = std::make_unique<PlayoutAudio>(audioInfo);
		m_paOutput = std::make_unique<PaOutput>();
		for (auto *deck : m_deckSource)
			obs_source_add_audio_capture_callback(deck, forwardPaAudio, this);
	}
	connectPublicSceneSignals(obs_scene_get_source(m_publicPlayoutScene));
	syncDeckCanvasBounds();
	applyMediaAudioRouting();
	mt_info("[Playout] Initialized public playout scene '%s' + internal A/B fade mixer",
		kPublicPlayoutSceneName);
	return true;
}

void AiClipMixer::syncDeckCanvasBounds()
{
	struct obs_video_info ovi = {};
	if (!obs_get_video_info(&ovi) || ovi.base_width == 0 || ovi.base_height == 0) {
		return;
	}

	if (m_abMixer) {
		obs_transition_set_size(m_abMixer, ovi.base_width, ovi.base_height);
		obs_transition_set_scale_type(m_abMixer, OBS_TRANSITION_SCALE_ASPECT);
		obs_transition_set_alignment(m_abMixer, OBS_ALIGN_CENTER);
	}

	struct vec2 pos = {0.0f, 0.0f};
	struct vec2 bounds = {
		static_cast<float>(ovi.base_width),
		static_cast<float>(ovi.base_height)
	};

	if (m_abMixerItem) {
		obs_sceneitem_set_pos(m_abMixerItem, &pos);
		obs_sceneitem_set_bounds_type(m_abMixerItem, OBS_BOUNDS_SCALE_INNER);
		obs_sceneitem_set_bounds_alignment(m_abMixerItem, OBS_ALIGN_CENTER);
		obs_sceneitem_set_bounds_crop(m_abMixerItem, false);
		obs_sceneitem_set_bounds(m_abMixerItem, &bounds);
	}

	for (int i = 0; i < 2; ++i) {
		if (!m_deckItem[i]) {
			continue;
		}
		obs_sceneitem_set_pos(m_deckItem[i], &pos);
		obs_sceneitem_set_bounds_type(m_deckItem[i], OBS_BOUNDS_SCALE_INNER);
		obs_sceneitem_set_bounds_alignment(m_deckItem[i], OBS_ALIGN_CENTER);
		obs_sceneitem_set_bounds_crop(m_deckItem[i], false);
		obs_sceneitem_set_bounds(m_deckItem[i], &bounds);
	}
}

void AiClipMixer::releaseInternalDecks()
{
	m_broadcastTimer->stop();
	if (m_paOutput) {
		for (auto *deck : m_deckSource) {
			if (deck)
				obs_source_remove_audio_capture_callback(deck, forwardPaAudio, this);
		}
		m_paOutput.reset();
	}
	m_broadcastAudio.reset();
	disconnectPublicSceneSignals();
	disconnectMediaEnded();
	destroyVolmeter();

	if (m_abMixerItem) {
		m_abMixerItem = nullptr;
	}
	if (m_playoutInput) {
		static_cast<PlayoutSource *>(obs_obj_get_data(m_playoutInput))->setChild(nullptr);
		obs_source_release(m_playoutInput);
		m_playoutInput = nullptr;
	}
	if (m_abMixer) {
		obs_transition_set(m_abMixer, nullptr);
		obs_source_release(m_abMixer);
		m_abMixer = nullptr;
	}
	if (m_publicPlayoutScene) {
		obs_scene_release(m_publicPlayoutScene);
		m_publicPlayoutScene = nullptr;
	}

	for (int i = 0; i < 2; ++i) {
		m_deckItem[i] = nullptr;
		if (m_deckScene[i]) {
			obs_scene_release(m_deckScene[i]);
			m_deckScene[i] = nullptr;
		}
		if (m_deckSource[i]) {
			obs_source_release(m_deckSource[i]);
			m_deckSource[i] = nullptr;
		}
	}
}

int64_t AiClipMixer::msSinceLastSwitch() const
{
	const auto now = std::chrono::steady_clock::now();
	return std::chrono::duration_cast<std::chrono::milliseconds>(now - last_switch_time_).count();
}

bool AiClipMixer::isHardLocked() const
{
	return msSinceLastSwitch() < kHardLockMs;
}

void AiClipMixer::markSwitchTimestamp()
{
	m_rewoundPlayback = false;
	last_switch_time_ = std::chrono::steady_clock::now();
}

QString AiClipMixer::resolveReadPresetPath() const
{
	const std::string configPath = get_config_file_path("presets.json");
	if (!configPath.empty()) {
		const QString qConfigPath = QString::fromStdString(configPath);
		if (QFileInfo::exists(qConfigPath)) {
			return qConfigPath;
		}
	}

	const std::string dataPath = get_data_file_path("presets.json");
	if (!dataPath.empty()) {
		const QString qDataPath = QString::fromStdString(dataPath);
		if (QFileInfo::exists(qDataPath)) {
			return qDataPath;
		}
	}

	return {};
}

bool AiClipMixer::loadPresets()
{
	const QString path = resolveReadPresetPath();
	if (path.isEmpty()) {
		mt_warn("presets.json path could not be resolved; using default ai_clip config");
		return false;
	}

	QFile file(path);
	if (!file.open(QIODevice::ReadOnly)) {
		mt_warn("Failed to open presets.json at %s", path.toUtf8().constData());
		return false;
	}

	QJsonParseError parseError;
	const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parseError);
	if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
		mt_error("Failed to parse presets.json: %s",
			 parseError.errorString().toUtf8().constData());
		return false;
	}

	const QJsonObject root = doc.object();
	QJsonObject aiClipObj;

	const QString activePreset = root.value(QStringLiteral("active_preset")).toString();
	const QJsonObject presetsObj = root.value(QStringLiteral("presets")).toObject();
	if (!activePreset.isEmpty() && presetsObj.contains(activePreset)) {
		aiClipObj = presetsObj.value(activePreset).toObject()
				    .value(QStringLiteral("ai_clip")).toObject();
	} else if (root.contains(QStringLiteral("ai_clip"))) {
		aiClipObj = root.value(QStringLiteral("ai_clip")).toObject();
	}

	if (aiClipObj.isEmpty()) {
		mt_warn("ai_clip section not found in presets.json; using defaults");
		return false;
	}

	m_config.clipFolder = aiClipObj.value(QStringLiteral("clip_folder")).toString(m_config.clipFolder);
	const QString savedClipTr = aiClipObj.value(QStringLiteral("clip_transition")).toString();
	if (!savedClipTr.isEmpty()) {
		m_config.clipTransition = normalizeClipTransitionMode(savedClipTr, false);
	}
	m_config.clipTransitionMs = std::clamp(
		aiClipObj.value(QStringLiteral("clip_transition_ms")).toInt(m_config.clipTransitionMs),
		0, 5000);
	m_config.returnScene = aiClipObj.value(QStringLiteral("return_scene")).toString(m_config.returnScene);
	m_config.returnTransition = aiClipObj.value(QStringLiteral("return_transition")).toString(m_config.returnTransition);
	m_config.returnTransitionMs = std::clamp(
		aiClipObj.value(QStringLiteral("return_transition_ms")).toInt(m_config.returnTransitionMs),
		0, 5000);
	m_config.activateDelayMs = std::clamp(
		aiClipObj.value(QStringLiteral("activate_delay_ms")).toInt(m_config.activateDelayMs),
		0, 1500);
	m_config.bottomOptionsExpanded =
		aiClipObj.value(QStringLiteral("bottom_options_expanded")).toBool(m_config.bottomOptionsExpanded);
	m_config.endAction = aiClipObj.value(QStringLiteral("end_action")).toString(m_config.endAction);
	m_config.playlistLoopCount = std::max(
		0, aiClipObj.value(QStringLiteral("playlist_loop_count")).toInt(m_config.playlistLoopCount));
	m_config.activePlaylist =
		aiClipObj.value(QStringLiteral("active_playlist")).toString(m_config.activePlaylist);
	m_config.playlists.clear();
	const QJsonArray plArr = aiClipObj.value(QStringLiteral("playlists")).toArray();
	for (const QJsonValue &plVal : plArr) {
		const QJsonObject plObj = plVal.toObject();
		PlaylistData pl;
		pl.name = plObj.value(QStringLiteral("name")).toString();
		if (pl.name.isEmpty()) {
			continue;
		}
		const QJsonArray itemsArr = plObj.value(QStringLiteral("items")).toArray();
		for (const QJsonValue &itemVal : itemsArr) {
			const QJsonObject io = itemVal.toObject();
			PlaylistItemData item;
			item.title = io.value(QStringLiteral("title")).toString();
			item.filePath = io.value(QStringLiteral("path")).toString();
			item.durationMs = static_cast<int64_t>(
				io.value(QStringLiteral("duration_ms")).toDouble(0.0));
			item.repeatCount = std::max(1, io.value(QStringLiteral("repeat_count")).toInt(1));
			item.transition = normalizeClipTransitionMode(
				io.value(QStringLiteral("transition")).toString(), true);
			item.gainDb = std::clamp(io.value(QStringLiteral("gain_db")).toDouble(0.0), -24.0, 12.0);
			item.enabled = io.value(QStringLiteral("enabled")).toBool(true);
			if (!item.filePath.isEmpty()) {
				pl.items.append(item);
			}
		}
		m_config.playlists.append(pl);
	}
	m_config.bgmSource = aiClipObj.value(QStringLiteral("bgm_source")).toString(m_config.bgmSource);
	m_config.paDevice = aiClipObj.value(QStringLiteral("pa_device")).toString();
	m_config.paVolumeDb = std::clamp(aiClipObj.value(QStringLiteral("pa_volume_db")).toDouble(), -60.0, 0.0);
	m_config.mediaAudioMode = aiClipObj.value(QStringLiteral("media_audio_mode")).toString(m_config.mediaAudioMode);
	m_config.mediaVolumeDb = std::clamp(
		aiClipObj.value(QStringLiteral("media_volume_db")).toDouble(m_config.mediaVolumeDb),
		-60.0, 0.0);
	m_config.fullMute = aiClipObj.value(QStringLiteral("full_mute")).toBool(m_config.fullMute);
	m_config.duckDb = aiClipObj.value(QStringLiteral("duck_db")).toDouble(m_config.duckDb);
	m_config.fadeMs = std::max(0, aiClipObj.value(QStringLiteral("fade_ms")).toInt(m_config.fadeMs));

	mt_info("Loaded ai_clip preset from %s (clip_tr=%s, return=%s/%s)",
		path.toUtf8().constData(),
		m_config.clipTransition.toUtf8().constData(),
		m_config.returnScene.toUtf8().constData(),
		m_config.returnTransition.toUtf8().constData());

	return true;
}

bool AiClipMixer::writeJsonToFile(const QString &filePath, const QByteArray &jsonBytes) const
{
	if (filePath.isEmpty()) {
		return false;
	}

	const QFileInfo info(filePath);
	QDir dir = info.dir();
	if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
		return false;
	}

	QFile file(filePath);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		return false;
	}

	const qint64 written = file.write(jsonBytes);
	file.close();
	return written == jsonBytes.size();
}

bool AiClipMixer::savePresets() const
{
	QJsonObject root;
	const QString existingPath = resolveReadPresetPath();
	if (!existingPath.isEmpty()) {
		QFile existingFile(existingPath);
		if (existingFile.open(QIODevice::ReadOnly)) {
			const QJsonDocument doc = QJsonDocument::fromJson(existingFile.readAll());
			if (doc.isObject()) {
				root = doc.object();
			}
		}
	}

	if (!root.contains(QStringLiteral("version"))) {
		root.insert(QStringLiteral("version"), QStringLiteral("1.0.0"));
	}

	QString activePreset = root.value(QStringLiteral("active_preset")).toString();
	if (activePreset.isEmpty()) {
		activePreset = QStringLiteral("studio_default");
		root.insert(QStringLiteral("active_preset"), activePreset);
	}

	QJsonObject presetsObj = root.value(QStringLiteral("presets")).toObject();
	QJsonObject presetEntry = presetsObj.value(activePreset).toObject();
	QJsonObject aiClipObj = presetEntry.value(QStringLiteral("ai_clip")).toObject();

	aiClipObj.insert(QStringLiteral("clip_folder"), m_config.clipFolder);
	aiClipObj.insert(QStringLiteral("clip_transition"),
			 normalizeClipTransitionMode(m_config.clipTransition, false));
	aiClipObj.insert(QStringLiteral("clip_transition_ms"), m_config.clipTransitionMs);
	aiClipObj.insert(QStringLiteral("return_scene"), m_config.returnScene);
	aiClipObj.insert(QStringLiteral("return_transition"), m_config.returnTransition);
	aiClipObj.insert(QStringLiteral("return_transition_ms"), m_config.returnTransitionMs);
	aiClipObj.insert(QStringLiteral("activate_delay_ms"), m_config.activateDelayMs);
	aiClipObj.insert(QStringLiteral("bottom_options_expanded"), m_config.bottomOptionsExpanded);
	aiClipObj.insert(QStringLiteral("end_action"), m_config.endAction);
	aiClipObj.insert(QStringLiteral("playlist_loop_count"), m_config.playlistLoopCount);
	aiClipObj.insert(QStringLiteral("active_playlist"), m_config.activePlaylist);
	QJsonArray plArr;
	for (const PlaylistData &pl : m_config.playlists) {
		QJsonObject plObj;
		plObj.insert(QStringLiteral("name"), pl.name);
		QJsonArray itemsArr;
		for (const PlaylistItemData &item : pl.items) {
			QJsonObject io;
			io.insert(QStringLiteral("title"), item.title);
			io.insert(QStringLiteral("path"), item.filePath);
			io.insert(QStringLiteral("duration_ms"), static_cast<double>(item.durationMs));
			io.insert(QStringLiteral("repeat_count"), item.repeatCount);
			io.insert(QStringLiteral("transition"),
				  normalizeClipTransitionMode(item.transition, true));
			io.insert(QStringLiteral("gain_db"), item.gainDb);
			io.insert(QStringLiteral("enabled"), item.enabled);
			itemsArr.append(io);
		}
		plObj.insert(QStringLiteral("items"), itemsArr);
		plArr.append(plObj);
	}
	aiClipObj.insert(QStringLiteral("playlists"), plArr);
	aiClipObj.insert(QStringLiteral("bgm_source"), m_config.bgmSource);
	aiClipObj.remove(QStringLiteral("overlay_source"));
	aiClipObj.remove(QStringLiteral("show_overlay"));
	aiClipObj.insert(QStringLiteral("pa_device"), m_config.paDevice);
	aiClipObj.insert(QStringLiteral("pa_volume_db"), m_config.paVolumeDb);
	aiClipObj.insert(QStringLiteral("media_audio_mode"), m_config.mediaAudioMode);
	aiClipObj.insert(QStringLiteral("media_volume_db"), m_config.mediaVolumeDb);
	aiClipObj.insert(QStringLiteral("full_mute"), m_config.fullMute);
	aiClipObj.insert(QStringLiteral("duck_db"), m_config.duckDb);
	aiClipObj.insert(QStringLiteral("fade_ms"), m_config.fadeMs);

	presetEntry.insert(QStringLiteral("ai_clip"), aiClipObj);
	presetsObj.insert(activePreset, presetEntry);
	root.insert(QStringLiteral("presets"), presetsObj);

	const QByteArray jsonBytes = QJsonDocument(root).toJson(QJsonDocument::Indented);

	const QString configPath = QString::fromStdString(get_config_file_path("presets.json"));
	if (writeJsonToFile(configPath, jsonBytes)) {
		mt_info("Saved presets.json to user config directory: %s", configPath.toUtf8().constData());
		return true;
	}

	const QString dataPath = QString::fromStdString(get_data_file_path("presets.json"));
	if (writeJsonToFile(dataPath, jsonBytes)) {
		mt_info("Saved presets.json to data fallback: %s", dataPath.toUtf8().constData());
		return true;
	}

	mt_warn("Failed to save presets.json to both data and user config directories");
	return false;
}

void AiClipMixer::setConfig(const AiClipConfig &config, bool save)
{
	m_config = config;
	m_config.clipTransition = normalizeClipTransitionMode(m_config.clipTransition, false);
	m_config.activateDelayMs = std::clamp(m_config.activateDelayMs, 0, 1500);
	applyMediaAudioRouting();
	if (save) {
		savePresets();
	}
}

void AiClipMixer::applyTemporaryTransition(const QString &transitionName, int overrideDurationMs)
{
	if (isKeepTransitionLabel(transitionName)) {
		return;
	}

	obs_frontend_source_list transitions = {};
	obs_frontend_get_transitions(&transitions);

	obs_source_t *targetTransition = nullptr;
	const QString targetName = transitionName.trimmed();
	for (size_t i = 0; i < transitions.sources.num; ++i) {
		obs_source_t *tr = transitions.sources.array[i];
		if (!tr) {
			continue;
		}
		const char *name = obs_source_get_name(tr);
		if (!name) {
			continue;
		}
		const QString trName = QString::fromUtf8(name).trimmed();
		if (trName == targetName ||
		    QString::compare(trName, targetName, Qt::CaseInsensitive) == 0) {
			targetTransition = tr;
			break;
		}
	}

	if (targetTransition) {
		if (!m_restoreTransitionPending) {
			obs_source_t *currentTr = obs_frontend_get_current_transition();
			if (currentTr) {
				if (m_savedTransitionWeak) {
					obs_weak_source_release(m_savedTransitionWeak);
					m_savedTransitionWeak = nullptr;
				}
				m_savedTransitionWeak = obs_source_get_weak_source(currentTr);
				m_savedTransitionDurationMs = obs_frontend_get_transition_duration();
				m_restoreTransitionPending = true;
				obs_source_release(currentTr);
			}
		}

		const char *trId = obs_source_get_id(targetTransition);
		const QString qTrId = trId ? QString::fromUtf8(trId) : QString();
		const bool fixedDuration = (qTrId == QStringLiteral("cut_transition") ||
					    qTrId == QStringLiteral("obs_stinger_transition"));

		obs_frontend_set_current_transition(targetTransition);
		if (!fixedDuration && overrideDurationMs > 0) {
			obs_frontend_set_transition_duration(overrideDurationMs);
		}
		mt_info("[Playout] Applied transition '%s' (duration=%dms, fixed=%s)",
			obs_source_get_name(targetTransition),
			(!fixedDuration && overrideDurationMs > 0)
				? overrideDurationMs
				: obs_frontend_get_transition_duration(),
			fixedDuration ? "true" : "false");
	} else {
		mt_warn("[Playout] Transition not found: %s", targetName.toUtf8().constData());
	}

	obs_frontend_source_list_free(&transitions);
}

QString AiClipMixer::resolveTargetReturnScene(bool forceReturnScene) const
{
	if (!forceReturnScene && m_config.endAction == QStringLiteral("preview_scene")) {
		obs_source_t *preview = obs_frontend_get_current_preview_scene();
		if (preview) {
			const char *pName = obs_source_get_name(preview);
			const QString qPreview = pName ? QString::fromUtf8(pName) : QString();
			obs_source_release(preview);
			if (!qPreview.isEmpty() &&
			    qPreview != QString::fromUtf8(kPublicPlayoutSceneName)) {
				return qPreview;
			}
		}
	}
	return m_config.returnScene;
}

bool AiClipMixer::isCurrentSceneReturnScene() const
{
	const QString target =
		m_activeReturnTargetScene.isEmpty() ? m_config.returnScene : m_activeReturnTargetScene;
	if (target.isEmpty()) {
		return false;
	}

	obs_source_t *currentScene = obs_frontend_get_current_scene();
	if (!currentScene) {
		return false;
	}

	const char *curName = obs_source_get_name(currentScene);
	const bool match = (curName && QString::fromUtf8(curName) == target);
	obs_source_release(currentScene);
	return match;
}

void AiClipMixer::handlePublicSceneActivated()
{
	if (m_shuttingDown) {
		return;
	}

	if (m_playState == PlayState::PREVIEW_STANDBY) {
		if (m_activateDelayPending) {
			return;
		}
		if (m_config.activateDelayMs > 0 && m_activateDelayTimer) {
			mt_info("[Playout] Stream Deck / Studio Mode transition activated '%s' -> holding frame 0 for %dms (Stinger delay)",
				kPublicPlayoutSceneName,
				m_config.activateDelayMs);
			m_activateDelayPending = true;
			startControlledAudioFadeOut();
			m_activateDelayTimer->start(m_config.activateDelayMs);
			return;
		}
		mt_info("[Playout] Stream Deck / Studio Mode transition activated '%s' onto Program -> starting cued playback",
			kPublicPlayoutSceneName);
		startPlaybackFromCuedDeckA();
	}
}

void AiClipMixer::handlePublicSceneDeactivated()
{
	if (m_shuttingDown) {
		return;
	}
	if (m_playState == PlayState::PREVIEW_STANDBY && m_activateDelayPending) {
		mt_info("[Playout] Playout scene deactivated during activate delay; cancelling pending start and restoring audio");
		cancelActivateDelayTimer(true);
		return;
	}
	if (m_playState == PlayState::STANDBY ||
	    m_playState == PlayState::STARTING ||
	    m_playState == PlayState::PLAYING ||
	    m_playState == PlayState::CROSSFADING) {
		onExternalSceneChanged();
	}
}

void AiClipMixer::onExternalSceneChanged()
{
	if (m_waitingForReturnScene && !isPublicPlayoutSceneOnProgram())
		m_waitingForReturnScene = false;
	if (m_shuttingDown ||
	    m_playState == PlayState::IDLE ||
	    m_playState == PlayState::RETURNING) {
		return;
	}

	// While waiting in Preview, switching between Camera 1 / Camera 2 on Program must NOT cancel Preview Standby!
	if (m_playState == PlayState::PREVIEW_STANDBY) {
		if (isPublicPlayoutSceneOnProgram()) {
			handlePublicSceneActivated();
		}
		return;
	}

	obs_source_t *currentScene = obs_frontend_get_current_scene();
	if (!currentScene) {
		return;
	}

	const obs_source_t *pubSceneSrc =
		m_publicPlayoutScene ? obs_scene_get_source(m_publicPlayoutScene) : nullptr;
	const bool onPlayoutScene = (currentScene == pubSceneSrc);
	const char *curName = obs_source_get_name(currentScene);
	const QString switchedSceneName = curName ? QString::fromUtf8(curName) : QString();
	obs_source_release(currentScene);

	if (onPlayoutScene) {
		return;
	}

	// Operator manually switched Program to another OBS scene -> immediately unlock host mic & exit playout cleanly
	mt_warn("[Playout] External Program scene switch to '%s' detected during state=%d; auto-restoring audio and stopping decks",
		switchedSceneName.toUtf8().constData(),
		static_cast<int>(m_playState));

	play_session_id_.fetch_add(1);
	cancelActivateDelayTimer(false);
	if (m_playoutTimer && m_playoutTimer->isActive()) {
		m_playoutTimer->stop();
	}
	if (m_returnFallbackTimer && m_returnFallbackTimer->isActive()) {
		m_returnFallbackTimer->stop();
	}

	m_pendingClipEnd = false;
	m_pendingClipEndSession = 0;
	next_preloaded_ = false;
	preloaded_file_path_.clear();
	preloaded_item_id_.clear();
	m_returnAfterCurrent = false;
	m_standbyHoldPending = false;
	m_cuedSeekMs = 0;
	resetPauseState();

	disconnectMediaEnded();
	detachVolmeter();
	for (int i = 0; i < 2; ++i) {
		if (m_deckSource[i]) {
			obs_source_media_stop(m_deckSource[i]);
			obs_source_set_muted(m_deckSource[i], false);
		}
	}

	restoreAudioImmediate(false);
	restoreSavedTransition();
	setPlayState(PlayState::IDLE);
	emit returnedToLive();
}

void AiClipMixer::onTransitionStopped()
{
	if (m_shuttingDown) {
		return;
	}

	if (m_playState == PlayState::RETURNING) {
		if (isCurrentSceneReturnScene()) {
			completeReturnToLive();
			return;
		}

		// TRANSITION_STOPPED came from an earlier A/B transition while Program is still on a private deck.
		// Re-issue the return_scene transition instead of stopping decks prematurely.
		const QString targetScene = m_activeReturnTargetScene.isEmpty()
						    ? m_config.returnScene
						    : m_activeReturnTargetScene;
		if (m_returnRetryCount < 2) {
			++m_returnRetryCount;
			mt_info("[Playout] Ignoring pre-return TRANSITION_STOPPED (not on '%s'); retrying return (%d/2)",
				targetScene.toUtf8().constData(),
				m_returnRetryCount);
			applyTemporaryTransition(m_config.returnTransition, m_config.returnTransitionMs);
			if (switchToScene(targetScene)) {
				const int trDurationMs = obs_frontend_get_transition_duration();
				const int fallbackMs = std::clamp(
					trDurationMs + 500, kReturnFallbackMinMs, kReturnFallbackMaxMs);
				m_returnFallbackTimer->start(fallbackMs);
				return;
			}
		}

		mt_warn("[Playout] Return retry exhausted on TRANSITION_STOPPED; forcing return check");
		onReturnFallbackTimeout();
		return;
	}

	restoreSavedTransition();
}

void AiClipMixer::onReturnFallbackTimeout()
{
	if (m_shuttingDown || m_playState != PlayState::RETURNING) {
		return;
	}

	const QString targetScene = m_activeReturnTargetScene.isEmpty()
					    ? m_config.returnScene
					    : m_activeReturnTargetScene;

	if (isCurrentSceneReturnScene()) {
		mt_info("[Playout] Return fallback confirmed Program on '%s'; completing return to IDLE",
			targetScene.toUtf8().constData());
		completeReturnToLive();
		return;
	}

	if (m_returnRetryCount < 2) {
		++m_returnRetryCount;
		mt_warn("[Playout] Return fallback: Program not yet on '%s'; retrying switch (%d/2)",
			targetScene.toUtf8().constData(),
			m_returnRetryCount);
		applyTemporaryTransition(m_config.returnTransition, m_config.returnTransitionMs);
		if (switchToScene(targetScene)) {
			m_returnFallbackTimer->start(kReturnFallbackMinMs);
			return;
		}
	}

	// If return_scene itself does not exist in OBS, do NOT stop decks or fake IDLE (prevents black frame)
	obs_source_t *checkReturn = obs_get_source_by_name(targetScene.toUtf8().constData());
	if (!checkReturn) {
		mt_error("[Playout] return_scene '%s' not found in OBS; keeping RETURNING without stopping decks",
			 targetScene.toUtf8().constData());
		restoreSavedTransition();
		emit returnFailed(QStringLiteral("복귀 씬('%1')을 OBS에서 찾을 수 없습니다. [⚙ 설정]을 확인하세요.")
					  .arg(targetScene));
		return;
	}
	obs_source_release(checkReturn);

	// Final bounded safety cut to return_scene if transition was blocked/rejected
	mt_warn("[Playout] Return fallback safety cut to '%s' (attempt %d)",
		targetScene.toUtf8().constData(),
		m_returnRetryCount);
	obs_frontend_source_list transitions = {};
	obs_frontend_get_transitions(&transitions);
	for (size_t i = 0; i < transitions.sources.num; ++i) {
		obs_source_t *tr = transitions.sources.array[i];
		const char *id = tr ? obs_source_get_id(tr) : nullptr;
		if (id && QString::fromUtf8(id) == QStringLiteral("cut_transition")) {
			obs_frontend_set_current_transition(tr);
			break;
		}
	}
	obs_frontend_source_list_free(&transitions);

	const bool switched = switchToScene(targetScene);
	if (switched && isCurrentSceneReturnScene()) {
		completeReturnToLive();
		return;
	}

	// Give the cut 150ms to settle, then verify Program == return_scene before completing
	QPointer<AiClipMixer> safeThis(this);
	QTimer::singleShot(150, this, [safeThis]() {
		if (!safeThis || safeThis->m_shuttingDown ||
		    safeThis->m_playState != PlayState::RETURNING) {
			return;
		}

		if (safeThis->isCurrentSceneReturnScene()) {
			safeThis->completeReturnToLive();
			return;
		}

		if (safeThis->m_returnRetryCount < 5) {
			++safeThis->m_returnRetryCount;
			mt_warn("[Playout] Program still not on '%s' after cut; scheduling retry (%d/5)",
				safeThis->m_config.returnScene.toUtf8().constData(),
				safeThis->m_returnRetryCount);
			safeThis->m_returnFallbackTimer->start(500);
			return;
		}

		mt_error("[Playout] Failed to confirm return_scene '%s' after bounded retries; keeping RETURNING without stopping decks",
			 safeThis->m_config.returnScene.toUtf8().constData());
		safeThis->restoreSavedTransition();
		emit safeThis->returnFailed(
			QStringLiteral("복귀 씬('%1') 전환 확인 실패 — 수동 전환 또는 긴급 복구를 사용하세요.")
				.arg(safeThis->m_config.returnScene));
	});
}

void AiClipMixer::restoreSavedTransition()
{
	if (!m_restoreTransitionPending && !m_savedTransitionWeak) {
		return;
	}

	m_restoreTransitionPending = false;
	if (m_savedTransitionWeak) {
		obs_source_t *origTr = obs_weak_source_get_source(m_savedTransitionWeak);
		if (origTr) {
			obs_frontend_set_current_transition(origTr);
			if (m_savedTransitionDurationMs > 0) {
				obs_frontend_set_transition_duration(m_savedTransitionDurationMs);
			}
			mt_info("[Playout] Restored original transition '%s' (%dms)",
				obs_source_get_name(origTr),
				m_savedTransitionDurationMs);
			obs_source_release(origTr);
		}
		obs_weak_source_release(m_savedTransitionWeak);
		m_savedTransitionWeak = nullptr;
	}
	m_savedTransitionDurationMs = -1;
}

bool AiClipMixer::updateClipSourceSettings(
	obs_source_t *clip, const std::string &file_path, QByteArray &outNormalizedUtf8,
	bool closeWhenInactive, bool restartOnActivate) const
{
	if (!clip || file_path.empty()) {
		return false;
	}

	const QString rawPath = QString::fromUtf8(file_path.c_str());
	const QFileInfo fileInfo(rawPath);
	if (!fileInfo.exists() || !fileInfo.isFile()) {
		mt_error("Video file does not exist: %s", file_path.c_str());
		return false;
	}

	const QString normalizedPath = QDir::fromNativeSeparators(fileInfo.absoluteFilePath());
	outNormalizedUtf8 = normalizedPath.toUtf8();

	obs_data_t *settings = obs_source_get_settings(clip);
	if (settings) {
		obs_data_set_bool(settings, "is_local_file", true);
		obs_data_set_string(settings, "local_file", outNormalizedUtf8.constData());
		obs_data_set_bool(settings, "looping", false);
		obs_data_set_bool(settings, "restart_on_activate", restartOnActivate);
		obs_data_set_bool(settings, "clear_on_media_end", false);
		obs_data_set_bool(settings, "close_when_inactive", closeWhenInactive);
		obs_source_update(clip, settings);
		obs_data_release(settings);
	}

	return true;
}

void AiClipMixer::triggerCue()
{
	PlayClip({});
}

void AiClipMixer::startControlledAudioFadeOut()
{
	if (isNoneLabel(m_config.bgmSource)) {
		return;
	}

	const QByteArray audioNameUtf8 = m_config.bgmSource.toUtf8();
	obs_source_t *audioSrc = obs_get_source_by_name(audioNameUtf8.constData());
	if (!audioSrc) {
		mt_warn("Audio source not found: %s", audioNameUtf8.constData());
		return;
	}

	if (!m_audioControlled) {
		m_originalBgmMul = obs_source_get_volume(audioSrc);
		m_originalBgmMuted = obs_source_muted(audioSrc);
		m_controlledAudioSource = m_config.bgmSource;
		m_audioControlled = true;
	}

	const float currentMul = obs_source_get_volume(audioSrc);
	obs_source_release(audioSrc);

	if (m_config.fullMute) {
		startVolumeFade(m_controlledAudioSource, currentMul, 0.0f,
				m_config.fadeMs, FadeMode::FadeOutToMute);
	} else {
		startVolumeFade(m_controlledAudioSource, currentMul,
				dbToMul(m_config.duckDb), m_config.fadeMs,
				FadeMode::FadeOutToDuck);
	}
}

bool AiClipMixer::CuePreview(const std::string &file_path, double gainDb)
{
	if (m_shuttingDown) {
		return false;
	}
	if (m_playState != PlayState::IDLE &&
	    m_playState != PlayState::PREVIEW_STANDBY &&
	    m_playState != PlayState::STANDBY) {
		mt_warn("CuePreview ignored while active playback is running (state=%d)",
			static_cast<int>(m_playState));
		return false;
	}
	if (file_path.empty()) {
		mt_warn("CuePreview called with empty file path");
		return false;
	}

	// Auto-detect current Live Camera Program scene as return_scene if none configured yet
	if (m_config.returnScene.isEmpty()) {
		obs_source_t *curPgm = obs_frontend_get_current_scene();
		if (curPgm) {
			const char *cName = obs_source_get_name(curPgm);
			const QString qCur = cName ? QString::fromUtf8(cName) : QString();
			obs_source_release(curPgm);
			if (!qCur.isEmpty() && qCur != QString::fromUtf8(kPublicPlayoutSceneName)) {
				m_config.returnScene = qCur;
			}
		}
	}

	if (!ensureInternalDecks()) {
		return false;
	}

	// If the playout scene is already live on Program, fall back to Program frame-0 standby
	if (isPublicPlayoutSceneOnProgram()) {
		return CueStandby(file_path, gainDb);
	}

	if (!obs_frontend_preview_program_mode_active()) {
		obs_frontend_set_preview_program_mode(true);
	}

	obs_source_t *deckA = m_deckSource[0];
	obs_scene_t *sceneA = m_deckScene[0];
	if (!deckA || !sceneA || !m_publicPlayoutScene || !m_abMixer) {
		return false;
	}

	m_deckGainDb[0] = std::clamp(gainDb, -24.0, 12.0);
	obs_source_set_muted(deckA, true);

	// Keep Deck A open while inactive in Preview, and do NOT destroy/re-open on activate (0ms instant start!)
	QByteArray normalizedUtf8;
	if (!updateClipSourceSettings(deckA, file_path, normalizedUtf8, false, false)) {
		obs_source_set_muted(deckA, false);
		return false;
	}

	cancelActivateDelayTimer(true);
	play_session_id_.fetch_add(1);
	markSwitchTimestamp();
	m_activeIsB = false;
	next_preloaded_ = false;
	preloaded_file_path_.clear();
	preloaded_item_id_.clear();
	m_pendingClipEnd = false;
	m_pendingClipEndSession = 0;
	m_standbyHoldPending = true;
	m_standbyPauseRequested = false;
	m_standbySeekRequested = false;
	m_playWhenReady = false;
	m_cuedSeekMs = 0;
	m_isPaused = true;

	disconnectMediaEnded();
	applyMediaAudioRouting();
	detachVolmeter();

	obs_transition_set(m_abMixer, obs_scene_get_source(sceneA));
	setPlayState(PlayState::PREVIEW_STANDBY);

	// Show [MediaTap] 영상 플레이어 in OBS Preview window without touching Program or Host Mic
	obs_frontend_set_current_preview_scene(obs_scene_get_source(m_publicPlayoutScene));
	obs_source_media_restart(deckA);

	if (!m_playoutTimer->isActive()) {
		m_playoutTimer->start();
	}

	mt_info("[Playout] PREVIEW_STANDBY cued in OBS Preview window (Deck A, file=%s)",
		normalizedUtf8.constData());
	return true;
}

void AiClipMixer::CancelPreviewStandby()
{
	if (m_shuttingDown || m_playState != PlayState::PREVIEW_STANDBY) {
		return;
	}

	cancelActivateDelayTimer(true);
	play_session_id_.fetch_add(1);
	if (m_playoutTimer && m_playoutTimer->isActive()) {
		m_playoutTimer->stop();
	}
	m_standbyHoldPending = false;
	m_cuedSeekMs = 0;
	m_pendingClipEnd = false;
	m_pendingClipEndSession = 0;
	next_preloaded_ = false;
	preloaded_file_path_.clear();
	preloaded_item_id_.clear();

	disconnectMediaEnded();
	detachVolmeter();
	for (int i = 0; i < 2; ++i) {
		if (m_deckSource[i]) {
			obs_source_media_stop(m_deckSource[i]);
			obs_source_set_muted(m_deckSource[i], false);
		}
	}

	resetPauseState();
	setPlayState(PlayState::IDLE);
	emit returnedToLive();
	mt_info("[Playout] Cancelled PREVIEW_STANDBY without affecting Program");
}

bool AiClipMixer::CueStandby(const std::string &file_path, double gainDb)
{
	if (m_shuttingDown) {
		return false;
	}
	if (m_playState != PlayState::IDLE &&
	    m_playState != PlayState::STANDBY &&
	    m_playState != PlayState::PREVIEW_STANDBY) {
		mt_warn("CueStandby ignored while active playback is running (state=%d)",
			static_cast<int>(m_playState));
		return false;
	}

	if (file_path.empty()) {
		mt_warn("CueStandby called with empty file path");
		return false;
	}

	if (!ensureInternalDecks()) {
		return false;
	}

	obs_source_t *deckA = m_deckSource[0];
	obs_scene_t *sceneA = m_deckScene[0];
	if (!deckA || !sceneA || !m_publicPlayoutScene || !m_abMixer) {
		return false;
	}

	const bool alreadyOnPgm = isPublicPlayoutSceneOnProgram();
	m_deckGainDb[0] = std::clamp(gainDb, -24.0, 12.0);

	// Temporarily mute Deck A while decoding the first frame so there is no audio blip
	obs_source_set_muted(deckA, true);

	QByteArray normalizedUtf8;
	if (!updateClipSourceSettings(deckA, file_path, normalizedUtf8, false, false)) {
		obs_source_set_muted(deckA, false);
		return false;
	}

	cancelActivateDelayTimer(true);
	play_session_id_.fetch_add(1);
	markSwitchTimestamp();
	m_activeIsB = false;
	next_preloaded_ = false;
	preloaded_file_path_.clear();
	preloaded_item_id_.clear();
	m_pendingClipEnd = false;
	m_pendingClipEndSession = 0;
	m_standbyHoldPending = true;
	m_standbyPauseRequested = false;
	m_standbySeekRequested = false;
	m_playWhenReady = false;
	m_cuedSeekMs = 0;
	m_isPaused = true;

	disconnectMediaEnded();
	applyMediaAudioRouting();
	attachVolmeterToDeck(deckA);

	obs_transition_set(m_abMixer, obs_scene_get_source(sceneA));
	setPlayState(PlayState::STANDBY);
	if (!alreadyOnPgm) {
		switchToSceneSource(obs_scene_get_source(m_publicPlayoutScene));
	}
	obs_source_media_restart(deckA);

	if (!m_playoutTimer->isActive()) {
		m_playoutTimer->start();
	}

	mt_info("[Playout] STANDBY cued on Program (Deck A, file=%s)",
		normalizedUtf8.constData());
	return true;
}

bool AiClipMixer::startPlaybackFromCuedDeckA()
{
	obs_source_t *deckA = m_deckSource[0];
	if (!deckA) {
		return false;
	}

	cancelActivateDelayTimer(false);
	if (m_standbyHoldPending) {
		m_playWhenReady = true;
		return true;
	}
	const int64_t resumeTimeMs = std::max<int64_t>(0, m_cuedSeekMs);
	m_cuedSeekMs = 0;

	const uint64_t session = play_session_id_.fetch_add(1) + 1;
	markSwitchTimestamp();
	m_rewoundPlayback = resumeTimeMs == 0;
	m_activeIsB = false;
	m_standbyHoldPending = false;
	next_preloaded_ = false;
	preloaded_file_path_.clear();
	preloaded_item_id_.clear();
	m_pendingClipEnd = false;
	m_pendingClipEndSession = 0;
	resetPauseState();
	setPlayState(PlayState::STARTING);

	mt_info("[Playout] Stage 1 STARTING from cued Deck A (session=%llu, seek=%lldms)",
		static_cast<unsigned long long>(session),
		static_cast<long long>(resumeTimeMs));

	startControlledAudioFadeOut();
	applyMediaAudioRouting();
	obs_source_set_muted(deckA, false);
	attachVolmeterToDeck(deckA);
	connectMediaEnded(deckA);

	const enum obs_media_state curState = obs_source_media_get_state(deckA);
	if (curState == OBS_MEDIA_STATE_PAUSED) {
		if (resumeTimeMs > 0)
			obs_source_media_set_time(deckA, resumeTimeMs);
		obs_source_media_play_pause(deckA, false);
	} else {
		obs_source_media_restart(deckA);
	}

	if (!m_playoutTimer->isActive()) {
		m_playoutTimer->start();
	}
	return true;
}

bool AiClipMixer::PlayFromStandby()
{
	if (m_shuttingDown) {
		return false;
	}

	if (m_playState == PlayState::PREVIEW_STANDBY) {
		if (!m_publicPlayoutScene) {
			return false;
		}
		obs_source_t *pubSrc = obs_scene_get_source(m_publicPlayoutScene);
		if (isPublicPlayoutSceneOnProgram())
			return startPlaybackFromCuedDeckA();
		if (obs_frontend_preview_program_mode_active()) {
			obs_source_t *curPvw = obs_frontend_get_current_preview_scene();
			const bool pvwMatches = (curPvw == pubSrc);
			if (curPvw) {
				obs_source_release(curPvw);
			}
			if (!pvwMatches) {
				obs_frontend_set_current_preview_scene(pubSrc);
			}
			// Trigger OBS Studio Mode transition (Stinger / Cut / Fade); activate signal starts playback!
			obs_frontend_preview_program_trigger_transition();
			return true;
		}
		switchToSceneSource(pubSrc);
		if (m_config.activateDelayMs > 0) {
			handlePublicSceneActivated();
			return true;
		}
		return startPlaybackFromCuedDeckA();
	}

	if (m_playState != PlayState::STANDBY) {
		return false;
	}

	return startPlaybackFromCuedDeckA();
}

bool AiClipMixer::PlayClip(const std::string &file_path, double gainDb)
{
	if (m_shuttingDown) {
		return false;
	}
	if (m_playState == PlayState::STANDBY || m_playState == PlayState::PREVIEW_STANDBY) {
		return PlayFromStandby();
	}
	if (m_playState != PlayState::IDLE) {
		mt_warn("PlayClip ignored while a clip session is active (state=%d)",
			static_cast<int>(m_playState));
		return false;
	}

	if (file_path.empty()) {
		mt_warn("PlayClip called with empty file path");
		return false;
	}

	if (m_config.returnScene.isEmpty()) {
		mt_warn("PlayClip aborted: return_scene is not configured");
		return false;
	}

	obs_source_t *returnSceneCheck =
		obs_get_source_by_name(m_config.returnScene.toUtf8().constData());
	if (!returnSceneCheck) {
		mt_warn("PlayClip aborted: return_scene '%s' not found in OBS",
			m_config.returnScene.toUtf8().constData());
		return false;
	}
	obs_source_release(returnSceneCheck);

	if (!ensureInternalDecks()) {
		return false;
	}

	obs_source_t *deckA = m_deckSource[0];
	obs_scene_t *sceneA = m_deckScene[0];
	if (!deckA || !sceneA || !m_publicPlayoutScene || !m_abMixer) {
		return false;
	}

	m_deckGainDb[0] = std::clamp(gainDb, -24.0, 12.0);
	obs_source_set_muted(deckA, false);
	QByteArray normalizedUtf8;
	if (!updateClipSourceSettings(deckA, file_path, normalizedUtf8, false, true)) {
		return false;
	}

	// Stage 1: IDLE -> STARTING (Hard Lock begins)
	cancelActivateDelayTimer(false);
	const uint64_t session = play_session_id_.fetch_add(1) + 1;
	markSwitchTimestamp();
	m_activeIsB = false;
	m_standbyHoldPending = false;
	m_cuedSeekMs = 0;
	next_preloaded_ = false;
	preloaded_file_path_.clear();
	preloaded_item_id_.clear();
	m_pendingClipEnd = false;
	m_pendingClipEndSession = 0;
	resetPauseState();
	setPlayState(PlayState::STARTING);

	mt_info("[Playout] Stage 1 STARTING (session=%llu, public Playout Scene -> Deck A, file=%s)",
		static_cast<unsigned long long>(session),
		normalizedUtf8.constData());

	startControlledAudioFadeOut();

	applyMediaAudioRouting();
	attachVolmeterToDeck(deckA);
	connectMediaEnded(deckA);
	obs_transition_set(m_abMixer, obs_scene_get_source(sceneA));
	switchToSceneSource(obs_scene_get_source(m_publicPlayoutScene));
	obs_source_media_restart(deckA);

	if (!m_playoutTimer->isActive()) {
		m_playoutTimer->start();
	}
	return true;
}

bool AiClipMixer::JumpToClip(const QueuedClipInfo &clip)
{
	if (m_shuttingDown || clip.filePath.empty()) {
		return false;
	}
	if (m_playState == PlayState::IDLE || m_playState == PlayState::RETURNING) {
		return PlayClip(clip.filePath, clip.gainDb);
	}
	if (m_playState == PlayState::PREVIEW_STANDBY) {
		return CuePreview(clip.filePath, clip.gainDb);
	}
	if (m_playState == PlayState::STANDBY) {
		return CueStandby(clip.filePath, clip.gainDb);
	}

	const int sbIdx = standbyDeckIndex();
	obs_source_t *nextDeck = standbyDeckSource();
	obs_scene_t *nextScene = standbyDeckScene();
	if (!nextDeck || !nextScene || !m_abMixer) {
		return false;
	}

	m_deckGainDb[sbIdx] = std::clamp(clip.gainDb, -24.0, 12.0);
	applyMediaVolume();
	obs_source_set_muted(nextDeck, false);
	QByteArray normalizedUtf8;
	if (!updateClipSourceSettings(nextDeck, clip.filePath, normalizedUtf8, true, true)) {
		return false;
	}

	const uint64_t newSession = play_session_id_.fetch_add(1) + 1;
	markSwitchTimestamp();
	m_pendingClipEnd = false;
	m_pendingClipEndSession = 0;
	resetPauseState();
	setPlayState(PlayState::CROSSFADING);

	const QString trName = clip.transitionOverride.isEmpty()
				       ? m_config.clipTransition
				       : clip.transitionOverride;
	const int trMs = clip.transitionDurationMs >= 0
				 ? clip.transitionDurationMs
				 : m_config.clipTransitionMs;
	const bool useCut = (trMs <= 0 || isCutClipTransition(trName));

	mt_info("[Playout] Manual JumpToClip (session=%llu): Deck %c -> Deck %c (%s, internal fade=%dms)",
		static_cast<unsigned long long>(newSession),
		m_activeIsB ? 'B' : 'A',
		m_activeIsB ? 'A' : 'B',
		normalizedUtf8.constData(),
		useCut ? 0 : trMs);

	attachVolmeterToDeck(nextDeck);
	connectMediaEnded(nextDeck);
	if (useCut) {
		obs_transition_set(m_abMixer, obs_scene_get_source(nextScene));
	} else {
		obs_transition_start(m_abMixer, OBS_TRANSITION_MODE_AUTO,
				     static_cast<uint32_t>(trMs),
				     obs_scene_get_source(nextScene));
	}
	if (obs_source_media_get_state(nextDeck) != OBS_MEDIA_STATE_PLAYING) {
		obs_source_media_restart(nextDeck);
	}

	m_activeIsB = !m_activeIsB;
	next_preloaded_ = false;
	preloaded_file_path_.clear();
	preloaded_item_id_.clear();

	if (m_commitNextClipCallback) {
		m_commitNextClipCallback(clip.itemId);
	}
	return true;
}

void AiClipMixer::onPlayoutTimerTick()
{
	updatePaMix();
	if (m_shuttingDown || m_playState == PlayState::IDLE || m_playState == PlayState::RETURNING) {
		if (m_playoutTimer->isActive()) {
			m_playoutTimer->stop();
		}
		return;
	}

	// Hold first frame cleanly in STANDBY or PREVIEW_STANDBY once ffmpeg_source finishes initial decode
	if (m_playState == PlayState::STANDBY || m_playState == PlayState::PREVIEW_STANDBY) {
		if (!m_standbyHoldPending) {
			return;
		}
		obs_source_t *deckA = m_deckSource[0];
		if (!deckA) {
			m_standbyHoldPending = false;
			return;
		}
		const enum obs_media_state st = obs_source_media_get_state(deckA);
		const int64_t dur = obs_source_media_get_duration(deckA);
		if (!m_standbyPauseRequested && st == OBS_MEDIA_STATE_PLAYING && dur > 0) {
			m_standbyPauseRequested = true;
			obs_source_media_play_pause(deckA, true);
			return;
		}
		if (m_standbyPauseRequested && st == OBS_MEDIA_STATE_PAUSED) {
			if (!m_standbySeekRequested) {
				m_standbySeekRequested = true;
				obs_source_media_set_time(deckA, 0);
				return;
			}
			const int64_t time = obs_source_media_get_time(deckA);
			if (time >= 0 && time <= kPlayoutTickMs) {
				m_standbyHoldPending = false;
				mt_info("[Playout] First-frame standby ready (clock=%lldms)", static_cast<long long>(time));
				emit pauseStateChanged(true);
				if (m_playWhenReady)
					startPlaybackFromCuedDeckA();
				return;
			}
		}
		if (st == OBS_MEDIA_STATE_ERROR || msSinceLastSwitch() >= 5000) {
			obs_source_media_stop(deckA);
			m_standbyHoldPending = false;
			m_playWhenReady = false;
			mt_warn("[Playout] Unable to prepare a paused first frame");
		}
		return;
	}

	if (m_isPaused) {
		return;
	}

	obs_source_t *activeDeck = activeDeckSource();
	if (!activeDeck) {
		mt_warn("[Playout] Internal active deck missing; returning to live");
		beginReturnToLive(false);
		return;
	}

	const enum obs_media_state mediaState = obs_source_media_get_state(activeDeck);
	const int64_t durationMs = obs_source_media_get_duration(activeDeck);
	const int64_t elapsedSinceSwitch = msSinceLastSwitch();
	const int64_t decoderTimeMs = obs_source_media_get_time(activeDeck);
	// ffmpeg may still report a decoded frame from ahead of the rewind point.
	const int64_t currentMs = m_rewoundPlayback
		? std::min(decoderTimeMs, elapsedSinceSwitch + 500) : decoderTimeMs;
	const uint64_t currentSession = play_session_id_.load();

	// Execute deferred clip end once the 1500ms hard lock expires
	if (m_pendingClipEnd && m_pendingClipEndSession == currentSession) {
		if (mediaState != OBS_MEDIA_STATE_ENDED && mediaState != OBS_MEDIA_STATE_ERROR) {
			m_pendingClipEnd = false;
			m_pendingClipEndSession = 0;
		} else if (isHardLocked()) {
			return;
		} else {
			m_pendingClipEnd = false;
			m_pendingClipEndSession = 0;
			mt_info("[Playout] Hard lock expired; executing deferred clip end");
			handleActiveClipEnded();
			return;
		}
	}

	// Stage 1: STARTING -> PLAYING confirmation
	if (m_playState == PlayState::STARTING) {
		if (mediaState == OBS_MEDIA_STATE_PLAYING &&
		    currentMs > kConfirmPlayingMinTimeMs &&
		    durationMs > 0) {
			mt_info("[Playout] Confirmed PLAYING on Deck %c (cur=%lldms, dur=%lldms)",
				m_activeIsB ? 'B' : 'A',
				static_cast<long long>(currentMs),
				static_cast<long long>(durationMs));
			setPlayState(PlayState::PLAYING);
			return;
		}

		if (elapsedSinceSwitch > kStuckRecoveryTimeoutMs) {
			mt_warn("[Playout] STARTING timed out (media state=%d); returning to live",
				static_cast<int>(mediaState));
			beginReturnToLive(false);
		}
		return;
	}

	// Stage 3b: CROSSFADING -> PLAYING confirmation on new Active Deck
	if (m_playState == PlayState::CROSSFADING) {
		if (elapsedSinceSwitch >= kCrossfadeConfirmMinElapsedMs &&
		    mediaState == OBS_MEDIA_STATE_PLAYING &&
		    currentMs > kConfirmPlayingMinTimeMs &&
		    durationMs > 0) {
			mt_info("[Playout] Crossfade complete -> PLAYING on Deck %c (cur=%lldms, dur=%lldms)",
				m_activeIsB ? 'B' : 'A',
				static_cast<long long>(currentMs),
				static_cast<long long>(durationMs));
			setPlayState(PlayState::PLAYING);
			return;
		}

		if (elapsedSinceSwitch > kStuckRecoveryTimeoutMs) {
			mt_warn("[Playout] CROSSFADING timed out (media state=%d); returning to live",
				static_cast<int>(mediaState));
			beginReturnToLive(false);
		}
		return;
	}

	if (m_playState != PlayState::PLAYING) {
		return;
	}

	// Watchdog: prevent infinite wait if media_ended signal was missed, respecting 1500ms hard lock
	if (elapsedSinceSwitch >= 500 &&
	    (mediaState == OBS_MEDIA_STATE_ENDED || mediaState == OBS_MEDIA_STATE_ERROR)) {
		if (isHardLocked()) {
			m_pendingClipEnd = true;
			m_pendingClipEndSession = currentSession;
			mt_info("[Playout] Watchdog deferred ended/error (%d) during hard lock (%lldms)",
				static_cast<int>(mediaState),
				static_cast<long long>(elapsedSinceSwitch));
			return;
		}
		mt_warn("[Playout] Watchdog detected ended/error (%d); advancing/returning",
			static_cast<int>(mediaState));
		handleActiveClipEnded();
		return;
	}

	// When return-after-current is ON, do not preload or crossfade; wait for current clip end
	if (m_returnAfterCurrent) {
		return;
	}

	// Stage 2: Pre-load ONLY the next clip on inactive Standby Deck (at most 2 files total)
	if (!next_preloaded_ && currentMs > kPreloadMinTimeMs && m_peekNextClipCallback) {
		const QueuedClipInfo nextClip = m_peekNextClipCallback();
		if (!nextClip.filePath.empty()) {
			obs_source_t *standbyDeck = standbyDeckSource();
			if (standbyDeck) {
				QByteArray normalizedUtf8;
				if (updateClipSourceSettings(standbyDeck, nextClip.filePath, normalizedUtf8)) {
					next_preloaded_ = true;
					preloaded_file_path_ = nextClip.filePath;
					preloaded_item_id_ = nextClip.itemId;
					mt_info("[Playout] Stage 2 Pre-loaded Standby Deck %c: %s",
						m_activeIsB ? 'A' : 'B',
						normalizedUtf8.constData());
				}
			}
		}
	}

	// Stage 3a: Strict A <-> B Crossfade / Cut trigger (PLAYING -> CROSSFADING)
	if (!isHardLocked() &&
	    durationMs >= kCrossfadeMinDurationMs &&
	    currentMs >= kCrossfadeMinTimeMs &&
	    m_peekNextClipCallback) {
		const QueuedClipInfo nextClip = m_peekNextClipCallback();
		if (nextClip.filePath.empty()) {
			return;
		}

		const QString trName = nextClip.transitionOverride.isEmpty()
					       ? m_config.clipTransition
					       : nextClip.transitionOverride;
		const int trMs = nextClip.transitionDurationMs >= 0
					 ? nextClip.transitionDurationMs
					 : m_config.clipTransitionMs;
		const bool useCut = (trMs <= 0 || isCutClipTransition(trName));
		const int64_t crossfadeLeadMs = useCut
			? 100
			: std::clamp<int64_t>(trMs + 50, 120, 1500);
		if ((durationMs - currentMs) > crossfadeLeadMs) {
			return;
		}

		const int sbIdx = standbyDeckIndex();
		obs_source_t *nextDeck = standbyDeckSource();
		obs_scene_t *nextScene = standbyDeckScene();
		if (!nextDeck || !nextScene || !m_abMixer) {
			return;
		}

		// Ensure Standby Deck has the exact latest target file and per-clip volume gain
		m_deckGainDb[sbIdx] = std::clamp(nextClip.gainDb, -24.0, 12.0);
		applyMediaVolume();
		obs_source_set_muted(nextDeck, false);
		if (!next_preloaded_ || preloaded_file_path_ != nextClip.filePath) {
			QByteArray normalizedUtf8;
			if (!updateClipSourceSettings(nextDeck, nextClip.filePath, normalizedUtf8, true, true)) {
				return;
			}
		}

		// 1. Increment session ID, update Hard Lock timestamp, enter CROSSFADING
		const uint64_t newSession = play_session_id_.fetch_add(1) + 1;
		markSwitchTimestamp();
		m_pendingClipEnd = false;
		m_pendingClipEndSession = 0;
		resetPauseState();
		setPlayState(PlayState::CROSSFADING);

		mt_info("[Playout] Stage 3 Internal CROSSFADING (session=%llu): Deck %c -> Deck %c (rem=%lldms, fade=%dms)",
			static_cast<unsigned long long>(newSession),
			m_activeIsB ? 'B' : 'A',
			m_activeIsB ? 'A' : 'B',
			static_cast<long long>(durationMs - currentMs),
			useCut ? 0 : trMs);

		// 2. Crossfade internally inside m_abMixer without touching OBS global transition or Preview scene!
		attachVolmeterToDeck(nextDeck);
		connectMediaEnded(nextDeck);
		if (useCut) {
			obs_transition_set(m_abMixer, obs_scene_get_source(nextScene));
		} else {
			obs_transition_start(m_abMixer, OBS_TRANSITION_MODE_AUTO,
					     static_cast<uint32_t>(trMs),
					     obs_scene_get_source(nextScene));
		}
		if (obs_source_media_get_state(nextDeck) != OBS_MEDIA_STATE_PLAYING) {
			obs_source_media_restart(nextDeck);
		}

		// 3. Swap Active/Standby flags and clear preload state
		m_activeIsB = !m_activeIsB;
		next_preloaded_ = false;
		preloaded_file_path_.clear();
		preloaded_item_id_.clear();

		// 4. Commit queue advance in Dock UI
		if (m_commitNextClipCallback) {
			m_commitNextClipCallback(nextClip.itemId);
		}
	}
}

void AiClipMixer::onMediaEnded(void *data, calldata_t *cd)
{
	auto *self = static_cast<AiClipMixer *>(data);
	if (!self) {
		return;
	}

	const uint64_t capturedSession = self->play_session_id_.load();
	obs_source_t *emittedSrc = cd ? static_cast<obs_source_t *>(calldata_ptr(cd, "source")) : nullptr;
	auto emittedWeak = std::shared_ptr<obs_weak_source_t>(
		emittedSrc ? obs_source_get_weak_source(emittedSrc) : nullptr,
		[](obs_weak_source_t *weak) {
			if (weak) {
				obs_weak_source_release(weak);
			}
		});

	QPointer<AiClipMixer> safeSelf(self);
	QMetaObject::invokeMethod(
		self,
		[safeSelf, capturedSession, emittedWeak]() {
			if (!safeSelf || safeSelf->m_shuttingDown) {
				return;
			}
			safeSelf->handleMediaEnded(capturedSession, emittedWeak);
		},
		Qt::QueuedConnection);
}

void AiClipMixer::handleMediaEnded(
	uint64_t sessionId, std::shared_ptr<obs_weak_source_t> emittedWeak)
{
	if (m_shuttingDown) {
		return;
	}

	obs_source_t *expectedDeck = activeDeckSource();
	bool matchesActiveDeck = false;
	bool mediaReallyEnded = false;

	if (emittedWeak) {
		obs_source_t *src = obs_weak_source_get_source(emittedWeak.get());
		if (src) {
			matchesActiveDeck = (src == expectedDeck);
			mediaReallyEnded =
				obs_source_media_get_state(src) == OBS_MEDIA_STATE_ENDED;
			obs_source_release(src);
		}
	}

	const uint64_t currentSession = play_session_id_.load();

	if ((m_playState != PlayState::STARTING &&
	     m_playState != PlayState::PLAYING &&
	     m_playState != PlayState::CROSSFADING) ||
	    m_isPaused || sessionId != currentSession ||
	    !mediaReallyEnded ||
	    !matchesActiveDeck) {
		mt_info("[Playout] Ignored ghost media_ended (state=%d, sess=%llu/%llu, lock=%lldms, activeMatch=%s)",
			static_cast<int>(m_playState),
			static_cast<unsigned long long>(sessionId),
			static_cast<unsigned long long>(currentSession),
			static_cast<long long>(msSinceLastSwitch()),
			matchesActiveDeck ? "true" : "false");
		return;
	}

	if (isHardLocked()) {
		if (!m_pendingClipEnd || m_pendingClipEndSession != currentSession) {
			m_pendingClipEnd = true;
			m_pendingClipEndSession = currentSession;
			mt_info("[Playout] Deferred media_ended during hard lock (%lldms / %lldms)",
				static_cast<long long>(msSinceLastSwitch()),
				static_cast<long long>(kHardLockMs));
		}
		return;
	}

	handleActiveClipEnded();
}

void AiClipMixer::handleActiveClipEnded()
{
	m_pendingClipEnd = false;
	m_pendingClipEndSession = 0;

	// Cut fallback for short clips (< 2000ms) or error clips where dissolve cannot run
	if (!m_returnAfterCurrent && m_peekNextClipCallback) {
		const QueuedClipInfo nextClip = m_peekNextClipCallback();
		if (!nextClip.filePath.empty()) {
			obs_source_t *deck = activeDeckSource();
			if (deck) {
				QByteArray normalizedUtf8;
				if (updateClipSourceSettings(deck, nextClip.filePath, normalizedUtf8)) {
					m_deckGainDb[activeDeckIndex()] =
						std::clamp(nextClip.gainDb, -24.0, 12.0);
					applyMediaVolume();
					play_session_id_.fetch_add(1);
					markSwitchTimestamp();
					next_preloaded_ = false;
					preloaded_file_path_.clear();
					preloaded_item_id_.clear();
					setPlayState(PlayState::STARTING);

					mt_info("[Playout] Cut fallback (short/error clip) on Deck %c: %s",
						m_activeIsB ? 'B' : 'A',
						normalizedUtf8.constData());

					obs_source_media_restart(deck);

					if (m_commitNextClipCallback) {
						m_commitNextClipCallback(nextClip.itemId);
					}
					return;
				}
			}
		}
	}

	// Stage 4: End Action (hold_last_frame vs return/preview scene)
	if (!m_returnAfterCurrent && m_config.endAction == QStringLiteral("hold_last_frame")) {
		mt_info("[Playout] End action: hold_last_frame (keeping Program on last frame)");
		if (m_playoutTimer && m_playoutTimer->isActive()) {
			m_playoutTimer->stop();
		}
		disconnectMediaEnded();
		restoreAudioImmediate(false);
		m_isPaused = true;
		m_standbyHoldPending = false;
		setPlayState(PlayState::STANDBY);
		emit pauseStateChanged(true);
		return;
	}

	beginReturnToLive(false, false);
}

void AiClipMixer::beginReturnToLive(bool forceUnmuteIfIdle, bool forceReturnScene)
{
	if (m_shuttingDown) {
		return;
	}

	m_activeReturnTargetScene = resolveTargetReturnScene(forceReturnScene);

	cancelActivateDelayTimer(false);
	play_session_id_.fetch_add(1);
	markSwitchTimestamp();
	m_pendingClipEnd = false;
	m_pendingClipEndSession = 0;
	m_returnRetryCount = 0;
	m_standbyHoldPending = false;
	m_cuedSeekMs = 0;
	resetPauseState();
	setPlayState(PlayState::RETURNING);

	if (m_playoutTimer && m_playoutTimer->isActive()) {
		m_playoutTimer->stop();
	}
	if (m_returnFallbackTimer && m_returnFallbackTimer->isActive()) {
		m_returnFallbackTimer->stop();
	}
	disconnectMediaEnded();

	next_preloaded_ = false;
	preloaded_file_path_.clear();
	preloaded_item_id_.clear();

	mt_info("[Playout] Stage 4 RETURNING (target=%s, return_tr=%s/%dms)",
		m_activeReturnTargetScene.toUtf8().constData(),
		m_config.returnTransition.toUtf8().constData(),
		m_config.returnTransitionMs);

	const bool alreadyOnReturnScene = isCurrentSceneReturnScene();
	m_waitingForReturnScene = isPublicPlayoutSceneOnProgram();

	applyTemporaryTransition(m_config.returnTransition, m_config.returnTransitionMs);
	const bool switched = switchToScene(m_activeReturnTargetScene);

	// Restore audio (immediate on emergency, smooth fade-in on normal return)
	if (forceUnmuteIfIdle) {
		restoreAudioImmediate(true);
	} else if (m_audioControlled && !m_controlledAudioSource.isEmpty()) {
		const QByteArray audioNameUtf8 = m_controlledAudioSource.toUtf8();
		obs_source_t *audioSrc = obs_get_source_by_name(audioNameUtf8.constData());
		if (audioSrc) {
			if (m_config.fullMute) {
				obs_source_set_muted(audioSrc, m_originalBgmMuted);
			}
			const float currentMul = obs_source_get_volume(audioSrc);
			obs_source_release(audioSrc);

			startVolumeFade(m_controlledAudioSource, currentMul, m_originalBgmMul,
					m_config.fadeMs, FadeMode::FadeInRestore);
		} else {
			m_audioControlled = false;
			m_controlledAudioSource.clear();
		}
	}

	if (alreadyOnReturnScene) {
		completeReturnToLive();
		return;
	}

	if (!switched) {
		mt_error("[Playout] Failed to switch to return_scene '%s'; keeping RETURNING without stopping decks",
			 m_config.returnScene.toUtf8().constData());
		restoreSavedTransition();
		emit returnFailed(
			QStringLiteral("복귀 씬('%1') 전환 실패 — [재생 설정]을 확인하거나 수동 전환/긴급 복구를 사용하세요.")
				.arg(m_config.returnScene));
		return;
	}

	const int trDurationMs = obs_frontend_get_transition_duration();
	const int fallbackMs = std::clamp(trDurationMs + 500, kReturnFallbackMinMs, kReturnFallbackMaxMs);
	m_returnFallbackTimer->start(fallbackMs);
}

void AiClipMixer::completeReturnToLive()
{
	if (m_returnFallbackTimer && m_returnFallbackTimer->isActive()) {
		m_returnFallbackTimer->stop();
	}

	restoreSavedTransition();

	if (m_playState != PlayState::RETURNING) {
		return;
	}

	// Stop internal decks only AFTER the return transition has completed (prevents black frame during Fade)
	detachVolmeter();
	for (int i = 0; i < 2; ++i) {
		if (m_deckSource[i]) {
			obs_source_media_stop(m_deckSource[i]);
			obs_source_set_muted(m_deckSource[i], false);
		}
	}

	mt_info("[Playout] Return complete -> IDLE");
	m_returnAfterCurrent = false;
	m_standbyHoldPending = false;
	resetPauseState();
	setPlayState(PlayState::IDLE);
	emit returnedToLive();
}

void AiClipMixer::returnImmediately()
{
	if (m_shuttingDown || !isActive() || m_playState == PlayState::RETURNING) {
		return;
	}

	if (m_playState == PlayState::PREVIEW_STANDBY) {
		CancelPreviewStandby();
		return;
	}

	mt_info("[Playout] Immediate return requested: starting return transition to %s (decks stop after transition)",
		m_config.returnScene.toUtf8().constData());

	beginReturnToLive(false, true);
}

void AiClipMixer::emergencyRecover()
{
	if (m_shuttingDown) {
		return;
	}

	mt_warn("[Playout] Emergency recover triggered");

	for (int i = 0; i < 2; ++i) {
		if (m_deckSource[i]) {
			obs_source_media_stop(m_deckSource[i]);
		}
	}

	if (m_playState == PlayState::RETURNING) {
		restoreAudioImmediate(true);
		completeReturnToLive();
		return;
	}

	beginReturnToLive(true, true);
}

void AiClipMixer::connectMediaEnded(obs_source_t *clipSource)
{
	disconnectMediaEnded();

	if (!clipSource) {
		return;
	}

	signal_handler_t *sh = obs_source_get_signal_handler(clipSource);
	if (sh) {
		signal_handler_connect(sh, "media_ended", &AiClipMixer::onMediaEnded, this);
		m_connectedClipWeak = obs_source_get_weak_source(clipSource);
	}
}

void AiClipMixer::disconnectMediaEnded()
{
	if (!m_connectedClipWeak) {
		return;
	}

	obs_source_t *clip = obs_weak_source_get_source(m_connectedClipWeak);
	if (clip) {
		signal_handler_t *sh = obs_source_get_signal_handler(clip);
		if (sh) {
			signal_handler_disconnect(sh, "media_ended", &AiClipMixer::onMediaEnded, this);
		}
		obs_source_release(clip);
	}

	obs_weak_source_release(m_connectedClipWeak);
	m_connectedClipWeak = nullptr;
}

void AiClipMixer::startVolumeFade(
	const QString &sourceName, float startMul, float targetMul, int durationMs, FadeMode mode)
{
	if (m_fadeTimer->isActive()) {
		m_fadeTimer->stop();
	}

	m_fadeMode = mode;

	if (durationMs <= 0) {
		obs_source_t *audioSrc = obs_get_source_by_name(sourceName.toUtf8().constData());
		if (audioSrc) {
			obs_source_set_volume(audioSrc, targetMul);
			if (mode == FadeMode::FadeOutToMute) {
				obs_source_set_muted(audioSrc, true);
			}
			obs_source_release(audioSrc);
		}

		if (mode == FadeMode::FadeInRestore) {
			m_audioControlled = false;
			m_controlledAudioSource.clear();
		}
		m_fadeMode = FadeMode::None;
		return;
	}

	m_fadeStartMul = startMul;
	m_fadeTargetMul = targetMul;
	m_fadeElapsedMs = 0;
	m_fadeDurationMs = durationMs;
	m_fadeTimer->start();
}

void AiClipMixer::onFadeTimerTick()
{
	if (m_shuttingDown || m_controlledAudioSource.isEmpty()) {
		m_fadeTimer->stop();
		m_fadeMode = FadeMode::None;
		return;
	}

	m_fadeElapsedMs += kFadeTickMs;
	const double t = std::min(1.0, static_cast<double>(m_fadeElapsedMs) / m_fadeDurationMs);

	float nextMul = m_fadeTargetMul;
	if (t < 1.0) {
		if (m_fadeMode == FadeMode::FadeOutToDuck) {
			const double startDb = mulToDb(m_fadeStartMul);
			const double targetDb = mulToDb(m_fadeTargetMul);
			const double currentDb = startDb + (targetDb - startDb) * t;
			nextMul = dbToMul(currentDb);
		} else {
			nextMul = static_cast<float>(m_fadeStartMul + (m_fadeTargetMul - m_fadeStartMul) * t);
		}
	}

	obs_source_t *audioSrc = obs_get_source_by_name(m_controlledAudioSource.toUtf8().constData());
	if (audioSrc) {
		obs_source_set_volume(audioSrc, nextMul);
		if (t >= 1.0 && m_fadeMode == FadeMode::FadeOutToMute) {
			obs_source_set_muted(audioSrc, true);
		}
		obs_source_release(audioSrc);
	}

	if (t >= 1.0) {
		m_fadeTimer->stop();
		if (m_fadeMode == FadeMode::FadeInRestore) {
			m_audioControlled = false;
			m_controlledAudioSource.clear();
		}
		m_fadeMode = FadeMode::None;
	}
}

void AiClipMixer::restoreAudioImmediate(bool forceUnmuteIfIdle)
{
	if (m_fadeTimer && m_fadeTimer->isActive()) {
		m_fadeTimer->stop();
	}
	m_fadeMode = FadeMode::None;

	if (m_audioControlled && !m_controlledAudioSource.isEmpty()) {
		obs_source_t *audioSrc =
			obs_get_source_by_name(m_controlledAudioSource.toUtf8().constData());
		if (audioSrc) {
			obs_source_set_muted(audioSrc, m_originalBgmMuted);
			obs_source_set_volume(audioSrc, m_originalBgmMul);
			obs_source_release(audioSrc);
			mt_info("Restored audio source %s (muted=%s, vol=%.3f)",
				m_controlledAudioSource.toUtf8().constData(),
				m_originalBgmMuted ? "true" : "false",
				m_originalBgmMul);
		}
		m_audioControlled = false;
		m_controlledAudioSource.clear();
		return;
	}

	if (forceUnmuteIfIdle && !isNoneLabel(m_config.bgmSource)) {
		obs_source_t *audioSrc =
			obs_get_source_by_name(m_config.bgmSource.toUtf8().constData());
		if (audioSrc) {
			obs_source_set_muted(audioSrc, false);
			if (obs_source_get_volume(audioSrc) <= 0.0001f) {
				obs_source_set_volume(audioSrc, 1.0f);
			}
			obs_source_release(audioSrc);
			mt_info("Force-unmuted audio source %s",
				m_config.bgmSource.toUtf8().constData());
		}
	}
}

bool AiClipMixer::switchToScene(const QString &sceneName)
{
	const QByteArray sceneUtf8 = sceneName.toUtf8();
	obs_source_t *scene = obs_get_source_by_name(sceneUtf8.constData());
	if (scene) {
		obs_frontend_set_current_scene(scene);
		obs_source_release(scene);
		return true;
	}
	mt_warn("Scene not found: %s", sceneUtf8.constData());
	return false;
}

bool AiClipMixer::switchToSceneSource(obs_source_t *sceneSource)
{
	if (!sceneSource) {
		return false;
	}
	obs_frontend_set_current_scene(sceneSource);
	return true;
}

void AiClipMixer::setPlayState(PlayState newState)
{
	if (m_playState != newState) {
		m_playState = newState;
		updatePaMix();
		emit playStateChanged(m_playState);
	}
}

float AiClipMixer::dbToMul(double db)
{
	if (db <= kMinDb) {
		return 0.0f;
	}
	return static_cast<float>(std::pow(10.0, db / 20.0));
}

double AiClipMixer::mulToDb(float mul)
{
	if (mul <= 0.0f) {
		return kMinDb;
	}
	return std::max(kMinDb, 20.0 * std::log10(static_cast<double>(mul)));
}

} // namespace mediatap
