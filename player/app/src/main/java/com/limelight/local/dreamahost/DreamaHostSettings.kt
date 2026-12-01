package com.limelight.local.dreamahost

import com.limelight.local.stream.PrefsStore

/** Picture size asked of the Mac; it scales its screen into this box keeping the aspect ratio. */
enum class DreamaResolution(val key: String, val maxWidth: Int, val maxHeight: Int) {
    P1080("1080", 1920, 1080),
    P1440("1440", 2560, 1440),

    /** The Mac's own resolution, up to what a 4K decoder takes. */
    MATCH_MAC("match", 3840, 2160),
    ;

    companion object {
        fun of(key: String?): DreamaResolution = entries.firstOrNull { it.key == key } ?: P1080
    }
}

/** Where the 3D depth comes from. */
enum class DreamaDepthSource(val key: String) {
    /** The Mac's depth, with the on-device model as fallback. */
    MAC("mac"),

    /** The on-device model only; the Mac is not asked for depth. */
    DEVICE("device"),
    ;

    companion object {
        fun of(key: String?): DreamaDepthSource = entries.firstOrNull { it.key == key } ?: MAC
    }
}

/** How Mac depth is matched to the picture (「深度对齐」). */
enum class DreamaDepthAlign(val key: String) {
    /**
     * 逐帧 (default): each frame that carries a Mac depth is held until that depth is here, at most about one
     * frame past its usual arrival, and shown with it; the sound is delayed by the hold to stay in sync.
     */
    EXACT("exact"),

    /** 低延迟: frames are shown as they come with the newest Mac depth not after them. */
    LOW_LATENCY("low"),
    ;

    companion object {
        fun of(key: String?): DreamaDepthAlign = entries.firstOrNull { it.key == key } ?: EXACT
    }
}

/** User settings for Dreama Host sessions (settings screen, 「串流」 category). */
data class DreamaHostSettings(
    val resolution: DreamaResolution = DreamaResolution.P1080,
    val fps: Int = 60,
    val bitrateCapMbps: Int = DEFAULT_BITRATE_MBPS,
    val depthAlign: DreamaDepthAlign = DreamaDepthAlign.EXACT,
    val depthSource: DreamaDepthSource = DreamaDepthSource.MAC,
    val muteMac: Boolean = false,
    val statsOverlay: Boolean = false,
) {
    /**
     * START_STREAM for these settings, the decoders this headset has and what the Mac said it can do.
     * Codecs are the intersection of both sides (falling back to ours if the Mac names none we share, so
     * the Mac answers with its own error rather than the headset guessing). Depth and input are only asked
     * for when the Mac offers them. The Mac's aligned mode (START_STREAM bit3) stays in the protocol but is
     * not asked for: frame-exact depth is matched on the headset ([DreamaDepthAlign.EXACT]) from the Mac's
     * default stream.
     */
    fun toStartStreamRequest(
        decoders: DecoderSupport,
        hostCaps: Long,
        depthWidth: Int = DEFAULT_DEPTH_WIDTH,
        depthHeight: Int = DEFAULT_DEPTH_HEIGHT,
        extraScreens: Int = 0,
        extraScreenFps: Int = 30,
        normalExtraResolution: Boolean = false,
    ): StartStreamRequest {
        val hostVideo = (if (DreamaCaps.has(hostCaps, DreamaCaps.HOST_HEVC)) ControlMessage.StartStream.VIDEO_HEVC else 0) or
            (if (DreamaCaps.has(hostCaps, DreamaCaps.HOST_H264)) ControlMessage.StartStream.VIDEO_H264 else 0)
        val hostAudio = (if (DreamaCaps.has(hostCaps, DreamaCaps.HOST_OPUS)) ControlMessage.StartStream.AUDIO_OPUS else 0) or
            (if (DreamaCaps.has(hostCaps, DreamaCaps.HOST_AAC_LC)) ControlMessage.StartStream.AUDIO_AAC_LC else 0) or
            (if (DreamaCaps.has(hostCaps, DreamaCaps.HOST_AAC_ELD)) ControlMessage.StartStream.AUDIO_AAC_ELD else 0)
        val video = (decoders.videoCodecs and hostVideo).takeIf { it != 0 } ?: decoders.videoCodecs
        // No shared audio codec: ask for none rather than for one we cannot play.
        val audio = decoders.audioCodecs and hostAudio
        val wantDepth = depthSource == DreamaDepthSource.MAC && DreamaCaps.has(hostCaps, DreamaCaps.HOST_DEPTH_KIND0)
        val hostMultiScreen = DreamaCaps.has(hostCaps, DreamaCaps.HOST_MULTI_SCREEN)
        val reqExtra = if (hostMultiScreen) extraScreens.coerceIn(0, DreamaProtocol.MAX_EXTRA_SCREENS_WIRE) else 0
        val reqExtraFps = if (reqExtra > 0) (if (extraScreenFps == 60) 60 else 30) else 0
        val reqExtraFlags = if (reqExtra > 0 && normalExtraResolution) {
            ControlMessage.StartStream.EXTRA_FLAG_NORMAL_RES
        } else 0
        return StartStreamRequest(
            videoCodecs = video,
            audioCodecs = audio,
            wantDepth = wantDepth,
            wantInput = DreamaCaps.has(hostCaps, DreamaCaps.HOST_INPUT),
            muteHost = muteMac,
            aligned = false,
            maxWidth = resolution.maxWidth,
            maxHeight = resolution.maxHeight,
            fps = if (fps == 30) 30 else 60,
            maxBitrateKbps = bitrateCapMbps.coerceIn(MIN_BITRATE_MBPS, MAX_BITRATE_MBPS) * 1000L,
            depthWidth = if (wantDepth) depthWidth else 0,
            depthHeight = if (wantDepth) depthHeight else 0,
            extraScreens = reqExtra,
            extraScreenFps = reqExtraFps,
            extraScreenFlags = reqExtraFlags,
        )
    }

    companion object {
        const val DEFAULT_BITRATE_MBPS = 40
        const val MIN_BITRATE_MBPS = 5
        const val MAX_BITRATE_MBPS = 150
        val BITRATE_CHOICES_MBPS = listOf(20, 40, 60, 80)
        const val DEFAULT_DEPTH_WIDTH = 512
        const val DEFAULT_DEPTH_HEIGHT = 288

        const val KEY_RESOLUTION = "dreama_host_resolution"
        const val KEY_FPS = "dreama_host_fps"
        const val KEY_BITRATE = "dreama_host_bitrate_mbps"
        const val KEY_DEPTH_ALIGN = "dreama_host_depth_align"
        const val KEY_DEPTH_SOURCE = "dreama_host_depth_source"
        const val KEY_MUTE_MAC = "dreama_host_mute_mac"
        const val KEY_STATS = "dreama_host_stats_overlay"

        fun read(store: PrefsStore): DreamaHostSettings = DreamaHostSettings(
            resolution = DreamaResolution.of(store.getString(KEY_RESOLUTION, null)),
            fps = if (store.getInt(KEY_FPS, 60) == 30) 30 else 60,
            bitrateCapMbps = store.getInt(KEY_BITRATE, DEFAULT_BITRATE_MBPS)
                .coerceIn(MIN_BITRATE_MBPS, MAX_BITRATE_MBPS),
            depthAlign = DreamaDepthAlign.of(store.getString(KEY_DEPTH_ALIGN, null)),
            depthSource = DreamaDepthSource.of(store.getString(KEY_DEPTH_SOURCE, null)),
            muteMac = store.getBoolean(KEY_MUTE_MAC, false),
            statsOverlay = store.getBoolean(KEY_STATS, false),
        )

        fun write(store: PrefsStore, s: DreamaHostSettings) {
            store.batch { b ->
                b.putString(KEY_RESOLUTION, s.resolution.key)
                b.putInt(KEY_FPS, if (s.fps == 30) 30 else 60)
                b.putInt(KEY_BITRATE, s.bitrateCapMbps.coerceIn(MIN_BITRATE_MBPS, MAX_BITRATE_MBPS))
                b.putString(KEY_DEPTH_ALIGN, s.depthAlign.key)
                b.putString(KEY_DEPTH_SOURCE, s.depthSource.key)
                b.putBoolean(KEY_MUTE_MAC, s.muteMac)
                b.putBoolean(KEY_STATS, s.statsOverlay)
            }
        }

        fun update(store: PrefsStore, transform: (DreamaHostSettings) -> DreamaHostSettings): DreamaHostSettings {
            val next = transform(read(store))
            write(store, next)
            return next
        }
    }
}
