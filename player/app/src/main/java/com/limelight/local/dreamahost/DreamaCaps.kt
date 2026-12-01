package com.limelight.local.dreamahost

/** Capability bits of HELLO.clientCaps and HELLO_ACK.hostCaps (spec "HELLO" / "HELLO_ACK"). */
object DreamaCaps {
    // HELLO.clientCaps
    const val CLIENT_HEVC = 0
    const val CLIENT_H264 = 1
    const val CLIENT_OPUS = 2
    const val CLIENT_AAC_LC = 3
    const val CLIENT_AAC_ELD = 4
    const val CLIENT_DEPTH_KIND0 = 5
    const val CLIENT_INPUT = 7
    const val CLIENT_MULTI_SCREEN = 9
    /** Protocol v1.2: sends per-screen VR direction updates (`SCREEN_ARRANGE`) to the Mac. */
    const val CLIENT_SCREEN_ARRANGE = 10

    // HELLO_ACK.hostCaps
    const val HOST_HEVC = 0
    const val HOST_H264 = 1
    const val HOST_OPUS = 2
    const val HOST_AAC_LC = 3
    const val HOST_AAC_ELD = 4
    const val HOST_DEPTH_KIND0 = 5
    const val HOST_INPUT = 6
    const val HOST_MULTI_DISPLAY = 7
    const val HOST_MULTI_SCREEN = 11
    /** Protocol v1.2: accepts `SCREEN_ARRANGE` and updates macOS display origins to match VR layout. */
    const val HOST_SCREEN_ARRANGE = 12

    fun bit(b: Int): Long = 1L shl b

    fun has(caps: Long, b: Int): Boolean = (caps ushr b) and 1L != 0L
}

/**
 * What this headset can decode, as found in MediaCodecList at runtime. Opus is only offered when a decoder
 * for it exists (it is a platform decoder from API 21 on, but a vendor image may leave it out).
 */
data class DecoderSupport(
    val hevc: Boolean,
    val h264: Boolean,
    val opus: Boolean,
    val aacLc: Boolean,
    val aacEld: Boolean,
) {
    /** HELLO.clientCaps for these decoders. */
    fun clientCaps(
        depth: Boolean = true,
        input: Boolean = true,
        multiScreen: Boolean = true,
        screenArrange: Boolean = multiScreen,
    ): Long {
        var c = 0L
        if (hevc) c = c or DreamaCaps.bit(DreamaCaps.CLIENT_HEVC)
        if (h264) c = c or DreamaCaps.bit(DreamaCaps.CLIENT_H264)
        if (opus) c = c or DreamaCaps.bit(DreamaCaps.CLIENT_OPUS)
        if (aacLc) c = c or DreamaCaps.bit(DreamaCaps.CLIENT_AAC_LC)
        if (aacEld) c = c or DreamaCaps.bit(DreamaCaps.CLIENT_AAC_ELD)
        if (depth) c = c or DreamaCaps.bit(DreamaCaps.CLIENT_DEPTH_KIND0)
        if (input) c = c or DreamaCaps.bit(DreamaCaps.CLIENT_INPUT)
        if (multiScreen) c = c or DreamaCaps.bit(DreamaCaps.CLIENT_MULTI_SCREEN)
        if (multiScreen && screenArrange) c = c or DreamaCaps.bit(DreamaCaps.CLIENT_SCREEN_ARRANGE)
        return c
    }

    /** START_STREAM.videoCodecs bitmap. */
    val videoCodecs: Int
        get() = (if (hevc) ControlMessage.StartStream.VIDEO_HEVC else 0) or
            (if (h264) ControlMessage.StartStream.VIDEO_H264 else 0)

    /** START_STREAM.audioCodecs bitmap. */
    val audioCodecs: Int
        get() = (if (opus) ControlMessage.StartStream.AUDIO_OPUS else 0) or
            (if (aacLc) ControlMessage.StartStream.AUDIO_AAC_LC else 0) or
            (if (aacEld) ControlMessage.StartStream.AUDIO_AAC_ELD else 0)

    companion object {
        /** Every decoder present (tests, and a fallback when the codec list cannot be read). */
        val ALL = DecoderSupport(hevc = true, h264 = true, opus = true, aacLc = true, aacEld = true)
    }
}
