package com.limelight.local

import com.limelight.binding.video.DepthPresets
import com.limelight.binding.video.ScreenReadout
import com.limelight.binding.video.XrShared
import com.limelight.local.danmaku.DanmakuBackingMode
import com.limelight.local.danmaku.DanmakuCurvatureMode
import com.limelight.local.danmaku.DanmakuDensity
import com.limelight.local.danmaku.DanmakuDepthBands
import com.limelight.local.danmaku.DanmakuDepthMath
import com.limelight.local.danmaku.DanmakuPosition
import com.limelight.local.danmaku.DanmakuSettings
import com.limelight.local.danmaku.DanmakuZoneLayout
import com.limelight.local.danmaku.NativeDanmakuResolvedLayout
import com.limelight.local.dreamahost.DreamaDepthAlign
import com.limelight.local.stream.DepthStrength
import com.limelight.preferences.PreferenceConfiguration
import com.limelight.local.subtitle.SubtitleBackgroundMode
import com.limelight.local.subtitle.SubtitleDefaultLang
import com.limelight.local.subtitle.SubtitlePosition
import com.limelight.local.subtitle.SubtitleSettings
import java.util.Locale
import kotlin.math.abs
import kotlin.math.ln
import kotlin.math.max
import kotlin.math.min
import kotlin.math.pow
import kotlin.math.roundToInt
import kotlin.math.tan

/** Session kind gating the shared VR Quick Palette (never forked into a second palette). */
enum class PaletteSessionKind {
    LOCAL_FILE,
    DREAMA_HOST,
}

/** Live depth source status displayed in Dreama Host Tab 0 (3D). */
enum class HostDepthSourceStatus {
    MAC,
    WAITING_MAC,
    CROSSFADE,
    DEVICE,
    DEVICE_LOADING,
    OFF,
}

/** Native stereo input layout (matches XrShared.STEREO_SRC_*). */
enum class StereoSourceFormat(val nativeCode: Int) {
    AUTO(XrShared.STEREO_SRC_AUTO),
    SBS(XrShared.STEREO_SRC_SBS),
    OU(XrShared.STEREO_SRC_OU),
    /** A VR180 equirect, put round the viewer rather than on the screen (ImmersiveFormat.kt) */
    VR180(XrShared.STEREO_SRC_VR180),
    /** A VR360 equirect, likewise */
    VR360(XrShared.STEREO_SRC_VR360);

    /** Round the viewer rather than on the screen */
    val isImmersive: Boolean get() = this == VR180 || this == VR360

    /** The code the flat screen's stereo pass takes: a round picture is not on the screen, so AUTO */
    val flatNativeCode: Int get() = if (isImmersive) AUTO.nativeCode else nativeCode

    companion object {
        fun fromCode(code: Int): StereoSourceFormat =
            entries.firstOrNull { it.nativeCode == code } ?: AUTO
    }
}

/** 3D local depth detail level (Tab 0 Row 3 「层次」). */
enum class DepthLayerLevel(val depthScale: Int) {
    OFF(100),
    SHALLOW(130),
    MEDIUM(160),
    DEEP(200);

    companion object {
        fun fromOrdinal(ord: Int): DepthLayerLevel =
            entries.getOrElse(ord) { OFF }
    }
}

/** Viewing environment options in Palette Tab 1 Row 3 (ux-spec §6.3). */
enum class PaletteEnvironment {
    PASSTHROUGH,
    DIM,
    THEATER,
    VOID;

    companion object {
        fun fromOrdinal(ord: Int): PaletteEnvironment =
            entries.getOrElse(ord) { PASSTHROUGH }
    }
}

/** Danmaku display region (Tab 2 Page 1 Row 1). */
enum class DanmakuArea {
    FULL,
    HALF,
    QUARTER;

    companion object {
        fun fromOrdinal(ord: Int): DanmakuArea = entries.getOrElse(ord) { HALF }
    }
}

/** Danmaku & text subtitle size tiers. */
enum class TextSizeTier {
    SMALL,
    MEDIUM,
    LARGE;

    companion object {
        fun fromOrdinal(ord: Int): TextSizeTier = entries.getOrElse(ord) { MEDIUM }
    }
}

/** Danmaku scrolling speed tiers. */
enum class DanmakuSpeed {
    SLOW,
    NORMAL,
    FAST;

    companion object {
        fun fromOrdinal(ord: Int): DanmakuSpeed = entries.getOrElse(ord) { NORMAL }
    }
}

/** Bitmask flags for blocked danmaku categories (Tab 2 Page 2 Row 2). */
object DanmakuBlockFlags {
    const val SCROLL = 1 shl 0
    const val TOP = 1 shl 1
    const val BOTTOM = 1 shl 2
    const val COLOR = 1 shl 3
    const val ALL_MASK = SCROLL or TOP or BOTTOM or COLOR
}

/** Describes one available subtitle track in the current video. */
data class PaletteSubtitleTrack(
    val id: String,
    val label: String,
    val isBitmap: Boolean = false,
    val groupIndex: Int = -1,
    val trackIndex: Int = -1,
    val isExternal: Boolean = false,
    val isUnsupported: Boolean = false,
    val language: String? = null,
)

/** Describes one available audio track in the current video. */
data class PaletteAudioTrack(
    val id: String,
    val label: String,
    val groupIndex: Int = -1,
    val trackIndex: Int = -1,
    /** Nothing here decodes it: listed and labelled 不支持, never selected in the player. */
    val isUnsupported: Boolean = false,
)

/** Localized strings injected from Android resources (or stubbed cleanly in JVM tests). */
data class PaletteStrings(
    val tab3d: String = "3D",
    val tabScreen: String = "屏幕",
    val tabDanmaku: String = "弹幕",
    val tabSubAudio: String = "字幕音轨",
    val row3dStrength: String = "强度",
    val row3dSource: String = "片源",
    val row3dFloat: String = "漂浮感",
    val row3dLayer: String = "层次",
    val strengthOff: String = "关闭",
    val strengthSoft: String = "柔和",
    val strengthStandard: String = "标准",
    val strengthStrong: String = "强烈",
    val sourceAuto: String = "自动",
    val sourceSbs: String = "左右",
    val sourceOu: String = "上下",
    val floatAuto: String = "自动",
    val floatFlat: String = "贴屏",
    val layerOff: String = "关",
    val layerShallow: String = "浅",
    val layerMedium: String = "中",
    val layerDeep: String = "深",
    val rowScreenSize: String = "大小",
    val rowScreenDist: String = "距离",
    val rowScreenCurve: String = "曲度",
    val rowScreenEnv: String = "环境",
    val sizeSmall: String = "小",
    val sizeMedium: String = "中",
    val sizeLarge: String = "大",
    val sizeGiant: String = "巨幕",
    val curveFlat: String = "平面",
    val curveDisabledInRoom: String = "影院房间里屏幕是平的",
    val curveUnsupportedHeadset: String = "这台头显不支持曲面",
    val envPassthrough: String = "透视",
    val envDim: String = "调暗",
    val envTheater: String = "影院",
    val envVoid: String = "纯黑",
    val rowDanmakuToggle: String = "弹幕",
    val rowDanmakuArea: String = "区域",
    val rowDanmakuOpacity: String = "不透明",
    val danmakuMore: String = "更多：字号 · 速度 · 屏蔽",
    val danmakuBack: String = "返回",
    val toggleOn: String = "开",
    val toggleOff: String = "关",
    val areaFull: String = "全屏",
    val areaHalf: String = "半屏",
    val areaQuarter: String = "1/4",
    val rowDanmakuSize: String = "字号",
    val rowDanmakuSpeed: String = "速度",
    val rowDanmakuBlock: String = "屏蔽",
    val speedSlow: String = "慢",
    val speedNormal: String = "标准",
    val speedFast: String = "快",
    val blockScroll: String = "滚动",
    val blockTop: String = "顶部",
    val blockBottom: String = "底部",
    val blockColor: String = "彩色",
    val danmakuUnsupportedTitle: String = "这个片源不提供弹幕",
    val danmakuUnsupportedSub: String = "插件声明了弹幕能力才有",
    val danmakuFailedTitle: String = "弹幕没加载出来",
    val actionRetry: String = "重试",
    val rowSubtitle: String = "字幕",
    val rowAudio: String = "音轨",
    val rowSubSize: String = "字号",
    val rowSubScale: String = "缩放",
    val rowSubPos: String = "字幕位置",
    val subtitleOff: String = "关闭",
    val subtitleNoneReason: String = "这部片子没有字幕",
    val audioSingleReason: String = "只有一条音轨",
    val toastVideoOnly: String = "只改这部片子",
    val toastNoDanmaku: String = "这个片源没有弹幕",
    val toastDanmakuOn: String = "弹幕 已开",
    val toastDanmakuOff: String = "弹幕 已关",
    val screenSizeDisabledInRoom: String = "影院房间里画面固定在银幕上",
    val screenDistDisabledInRoom: String = "影院房间里距离固定",
    val screenGestureHint: String = "指着画面按住扳机，再推右摇杆：前后调远近 · 左右调大小",
    val depthModelUnavailableReason: String = "深度模型不可用，仅支持原生 3D",
    val danmakuGlUnavailableTitle: String = "弹幕渲染不可用",
    val danmakuGlUnavailableSub: String = "图形资源初始化失败，不影响正常看片",
    val toastDanmakuUnavailable: String = "弹幕图形初始化失败，本次播放暂不可用",
    val subtitleMore: String = "更多：背景 · 偏移 · 深度",
    val rowSubBg: String = "背景",
    val rowSubOffset: String = "偏移",
    val rowSubDepth: String = "深度",
    val subBgNone: String = "无底",
    val subBgSemi: String = "半透明底",
    val subBgBitmapDisabled: String = "图形字幕自带样式",
    val subFailedTitle: String = "字幕没加载出来",
    val subUnsupportedReason: String = "暂不支持该图形字幕",
    val subUnsupportedGenericReason: String = "暂不支持该字幕格式",
    val subGlUnavailableReason: String = "字幕渲染不可用",
    val toastSubtitleUnavailable: String = "字幕图形初始化失败，本次播放暂不可用",
    val danmakuEmptyNotice: String = "这一段没有弹幕",
    val subStoragePermHint: String = "同名字幕文件需要「所有文件访问」权限",
    val danmakuStoragePermHint: String = "同名弹幕文件需要「所有文件访问」权限",
    val actionOpenStoragePerm: String = "去授权",
    // G5a §6.13 cross-screen danmaku zone strings
    val rowDanmakuPos: String = "位置",
    val dmPosCross: String = "跨屏",
    val dmPosAbove: String = "上方",
    val dmPosBelow: String = "下方",
    val dmPosSurround: String = "环绕",
    val dmPosInside: String = "屏内",
    val danmakuMoreZone: String = "更多：弹幕区 · 字号 · 屏蔽",
    val danmakuMoreLook: String = "字号 · 速度",
    val rowDmWidth: String = "宽度",
    val rowDmGap: String = "离画面",
    val rowDmRows: String = "行数",
    val rowDmDepth: String = "深度",
    val dmRowsFmt: String = "%1\$d 行",
    val dmGapOverlapFmt: String = "压住 %1\$s°",
    val dmWidthInsideDisabled: String = "屏内时和屏幕一样宽",
    val dmWidthSurroundDisabled: String = "环绕固定 150° 水平视角",
    val dmGapSurroundDisabled: String = "环绕自动位于画面下方",
    val dmDepthCrossHint: String = "在画面前面 · 去 3D 页调",
    val dmDepthInsideHint: String = "屏内最多浮 10%",
    val dmUnsupportedBanner: String = "这个片源没有弹幕 · 下面的设置对所有片子生效",
    val dmClampNoCyl: String = "不支持曲面",
    val dmClampRoom: String = "影院墙宽限制",
    val dmClampScreenBig: String = "屏幕太大",
    val dmBelowFallbackBanner: String = "下方空间不足，暂时放在上方",
    val dmAboveFallbackBanner: String = "上方空间不足，暂时放在下方",
    val subDepthDecoupled: String = "贴着画面 · 自动避开前景 +0.10°",
    val subPosBelow: String = "屏幕下方",
    val subPosInside: String = "画面内",
    val subDepthBelowFlat: String = "贴屏（无额外出屏）",
    val toastFloatReadout: String = "漂浮感 %1\$d%% · 中层 %2\$s m · 画面 %3\$s m",
    val toastFloatReadoutInside: String = "漂浮感 %1\$d%% · 屏内上限 · 中层 %2\$s m",
    val toastFloatReadoutClose: String = "漂浮感 %1\$d%% · 屏幕太近 · 中层 %2\$s m",
    val toastFloatFlat: String = "漂浮感 贴屏 · 与画面同深",
    val toastLayerReadout: String = "层次 %1\$s · 远 %2\$s m · 中 %3\$s m · 近 %4\$s m",
    val rowSubHeight: String = "画面内高度",
    val subtitleMoreInside: String = "更多：背景 · 偏移 · 高度",
    // Plugin playback: 清晰度 row and the three-page 字幕音轨 tab (see SubtitleTabLayout)
    val rowQuality: String = "清晰度",
    val qualitySingleReason: String = "只有一种清晰度",
    val qualityNoneReason: String = "片源没有提供清晰度选项",
    val qualityLoadingReason: String = "读取中…",
    val qualityDefaultLabel: String = "片源默认",
    val qualitySwitchingSuffix: String = "切换中",
    val qualityLockedFallback: String = "暂不可选",
    val subtitleMoreStyle: String = "更多：字号 · 位置 · 背景",
    val subtitleMoreOffsetDepth: String = "偏移 · 深度",
    val subtitleMoreOffsetHeight: String = "偏移 · 高度",
    val toastQualitySwitching: String = "正在切换到 %1\$s…",
    val toastQualitySwitched: String = "已切换到 %1\$s",
    val toastQualityFailed: String = "没能切换到 %1\$s，继续播放 %2\$s",
    val toastQualityRolledBack: String = "没能切换到 %1\$s，已回到 %2\$s",
    val toastQualityFailedGeneric: String = "没能切换到 %1\$s，清晰度没有变",
    val qualityNotOfferedReason: String = "片源没有给出这个清晰度。",
    val toastQualityUnavailableNow: String = "现在不能切换清晰度",
    val qualityPendingSuffix: String = "即将切换",
    val audioUnsupportedNotice: String = "这条音轨无法解码，仍在播放原来的音轨",
    val audioUnsupportedSkipped: String = "跳过了无法解码的音轨",
    // The 巨幕 preset's chip on the 屏幕 page's 距离 row
    val screenGiant: String = "巨幕",
    // The 屏幕 tab's second page: 「手模式」, a hand drawn at each grip or the controller
    // model, reached from the link beside the gesture hint on its first page
    val screenMoreHandMode: String = "手模式",
    val rowHandMode: String = "手模式",
    val handModeHint: String = "开：手代替手柄 · 关：显示手柄",
    // In place of the hint while the 显示 panel has the controller model off
    val handModeModelOffHint: String = "手柄模型已在显示面板关闭，点开或关恢复显示",
    // Passthrough window ("透视键盘区") on 屏幕 tab
    val rowPtWindow: String = "透视键盘区",
    val ptWindowMark: String = "划定区域",
    val ptWindowRemark: String = "重新划定",
    val ptWindowDone: String = "完成划定",
    val ptWindowHint: String = "轻放桌面扣扳机定对角 · 握持移动 · 拖四角缩放 · 摇杆上下调高",
    val ptWindowEditingHint: String = "轻放桌面定对角 · 握持移动 · 摇杆上下调高 · 按 B 完成",
    val ptWindowFirstToast: String = "已开启透视键盘区：轻放桌面扣扳机定对角，摇杆上下调高，按 B 完成",
    val ptWindowEditToast: String = "轻放桌面扣扳机定对角，握持移动，摇杆上下调高，按 B 完成",
)

/** Localized strings specific to Dreama Host streaming tabs (injected on [PaletteController.hostStrings]). */
data class DreamaHostPaletteStrings(
    val tabPicture: String = "画面",
    val tabStream: String = "串流",
    val row3dConvergence: String = "会聚",
    val row3dDepthSource: String = "深度来源",
    val rowRoomStyle: String = "影院房间",
    val roomHomeTheater: String = "家庭影院",
    val roomGrandCinema: String = "巨幕影厅",
    val roomSynthwave: String = "霓虹空间",
    val hostScreenGestureHint: String = "指着画面按住握把，再推右摇杆：前后调远近 · 左右调大小",
    val rowBrightness: String = "亮度",
    val rowContrast: String = "对比度",
    val rowGamma: String = "伽马",
    val rowSaturation: String = "饱和度",
    val pictureDefault: String = "原样",
    val rowDepthAlign: String = "深度对齐",
    val alignExact: String = "逐帧",
    val alignLowLatency: String = "低延迟",
    val rowStatsOverlay: String = "统计信息",
    val rowConnection: String = "连接状态",
    val actionDisconnect: String = "断开连接",
    val actionDisconnectSub: String = "返回投屏页",
    val depthSrcMac: String = "Mac 深度",
    val depthSrcWaitingMac: String = "等待 Mac 深度…",
    val depthSrcCrossfade: String = "Mac 深度 · 切换中",
    val depthSrcDevice: String = "本机模型",
    val depthSrcLoading: String = "本机模型加载中…",
    val depthSrcOff: String = "已关闭",
    // Multi-screen virtual displays ("多屏")
    val rowMultiScreen: String = "多屏",
    val rowExtraScreenFps: String = "副屏帧率",
    val multiScreenCountFmt: String = "%1\$d 屏",
    val multiScreenFps30: String = "30 fps",
    val multiScreenFps60: String = "60 fps",
    val multiScreenApplying: String = "正在添加屏幕…",
    val multiScreenUpdating: String = "正在调整屏幕…",
    val multiScreenSoftHint: String = "屏幕较多时可能影响流畅度",
    val multiScreenLimitHintFmt: String = "当前最多支持 %1\$d 屏（受 Mac 与头显上限限制）",
    val multiScreenUnsupportedMac: String = "当前 Mac 端暂不支持多屏",
    val multiScreenDisabledOnMac: String = "Mac 端未开启允许创建虚拟屏幕",
    val multiScreenVirtualUnavailable: String = "当前 Mac 无法创建虚拟屏幕",
    val multiScreenHeadsetLimit: String = "当前头显画面资源不足，暂不可添加更多屏幕",
    val multiScreenRearrange: String = "重新排列",
    val multiScreenRearrangeConfirm: String = "确认重新排列",
    val multiScreenRearrangeCancel: String = "取消",
    val multiScreenRearrangedToast: String = "已重新排列所有副屏",
)

/** Per-video persisted overrides (3D strength/source, subtitle/audio track & subtitle time offset). */
data class VideoPaletteOverrides(
    val strength: DepthStrength? = null,
    val sourceFormat: StereoSourceFormat? = null,
    val subtitleId: String? = null,
    val audioId: String? = null,
    val strengthNoticeShown: Boolean = false,
    val subtitleOffsetMs: Long = 0L,
    /** How a 180° / 360° picture's eyes are packed, when the viewer chose it (null = 自动) */
    val immersiveLayout: ImmersiveLayout? = null,
)

/** Global persisted palette settings (shared across videos & synced with 2D Settings). */
data class GlobalPaletteSettings(
    val defaultStrength: DepthStrength = DepthStrength.STANDARD,
    val floatAuto: Boolean = true,
    val floatAutoOffsetSteps: Int = 0, // legacy compat
    val floatFixedSteps: Int = 0,      // legacy compat
    val depthLayer: DepthLayerLevel = DepthLayerLevel.OFF,
    val screenFovDeg: Float = 50f,
    val screenDistM: Float = 3.0f,
    val screenCurvaturePct: Int = 0,
    // The 巨幕 preset (the 距离 row's chip): the screen far, wide, raised and facing the viewer,
    // and the size / distance it replaced, put back when it is switched off. Any other change to
    // the size or the distance switches it off where the screen is.
    val screenGiant: Boolean = false,
    val giantPrevFovDeg: Float = 50f,
    val giantPrevDistM: Float = 3.0f,
    // The screen's nominal flat width (ScreenReadout.nominalWidthFor): set by the size row, the
    // stick's size axis, a corner resize (both through syncExternalScreen), the 巨幕 preset and
    // the resets; kept by a distance change, which shows
    // it at fovForNominalWidth (held to 12..110 deg), so a distance round trip changes nothing.
    // Checked against the stored size and distance once, when read from a save
    // (PaletteStore.readGlobal); from then on taken as it is (ScreenReadout.keptNominalWidth: 0
    // for none, the width shown). And the one the preset replaced.
    val screenNominalWidthM: Float = 0f,
    val giantPrevNominalWidthM: Float = 0f,
    // The 3D tab's 显示方式 with the picture round the viewer: 兼容 (true) draws the sphere in the
    // player's own pass instead of handing it to the headset's compositor, for a headset that
    // takes the sphere and shows nothing. Kept for the device, for every round film.
    val immersiveOwnPass: Boolean = false,
    // The 舒适 tab with the picture round the viewer (ImmersiveComfort.kt): what the viewer set for
    // their own eyes, kept for every round film
    val immersiveComfort: ImmersiveComfortSettings = ImmersiveComfortSettings(),
    val environment: PaletteEnvironment = PaletteEnvironment.PASSTHROUGH,
    val danmakuOn: Boolean = true,
    val danmakuArea: DanmakuArea = DanmakuArea.HALF,
    val danmakuOpacityPct: Int = 80,
    val danmakuSize: TextSizeTier = TextSizeTier.MEDIUM,
    val danmakuSpeed: DanmakuSpeed = DanmakuSpeed.NORMAL,
    val danmakuBlockMask: Int = 0,
    val danmakuDensity: DanmakuDensity = DanmakuDensity.MEDIUM,
    val danmakuMergeDuplicates: Boolean = true,
    val danmakuCurvatureMode: DanmakuCurvatureMode = DanmakuCurvatureMode.FOLLOW_SCREEN,
    val danmakuCustomCurvaturePct: Int = 0,
    val subtitleTextSize: TextSizeTier = TextSizeTier.MEDIUM,
    val subtitleBitmapScalePct: Int = 100,
    val subtitlePosDeg: Float = 2.0f,
    val subtitlePosition: SubtitlePosition = SubtitlePosition.BELOW,
    val paletteOnRightHand: Boolean = false,
    val subtitleBackground: SubtitleBackgroundMode = SubtitleBackgroundMode.NONE,
    val subtitleCurvatureMode: DanmakuCurvatureMode = DanmakuCurvatureMode.FOLLOW_SCREEN,
    val subtitleCustomCurvaturePct: Int = 0,
    val subtitleDefaultLang: SubtitleDefaultLang = SubtitleDefaultLang.SYSTEM,
    // G5a §6.13 / F3 cross-screen & strip danmaku zone fields (default ABOVE, S+20 deg, 3 rows)
    val floatPct: Int = DanmakuSettings.DEFAULT_FLOAT_PCT, // 0..50 step 5
    val danmakuPosition: DanmakuPosition = DanmakuPosition.ABOVE,
    val dmCrossOverhangDeg: Float = DanmakuSettings.DEFAULT_CROSS_OVERHANG_DEG,
    val dmAboveOverhangDeg: Float = DanmakuSettings.DEFAULT_STRIP_OVERHANG_DEG,
    val dmAboveGapDeg: Float = DanmakuSettings.DEFAULT_STRIP_GAP_DEG,
    val dmAboveRows: Int = DanmakuSettings.DEFAULT_STRIP_ROWS,
    val dmBelowOverhangDeg: Float = DanmakuSettings.DEFAULT_STRIP_OVERHANG_DEG,
    val dmBelowGapDeg: Float = DanmakuSettings.DEFAULT_STRIP_GAP_DEG,
    val dmBelowRows: Int = DanmakuSettings.DEFAULT_STRIP_ROWS,
    val dmSurroundManual: Boolean = false,
    val dmSurroundAzOffsetDeg: Float = 0.0f,
    val dmSurroundElevDeg: Float = DanmakuDepthMath.SURROUND_DEFAULT_CENTER_DEG,
    val dmSurroundRadiusM: Float = DanmakuDepthMath.SURROUND_RADIUS_MAX_M,
    val danmakuBackingMode: DanmakuBackingMode = DanmakuBackingMode.AUTO,
    val danmakuShadowOn: Boolean = false,
    val debugLiftInsideCap: Boolean = false,
    // The near-screen state saved with the screen's placement (PaletteStore.readSavedScreenNear;
    // null where none was): what the automatic band's near-screen fallback starts from until
    // native publishes its own. The renderer's to save, never saved from here.
    val screenNearSaved: Boolean? = null,
) {
    fun activeDanmakuOverhangDeg(): Float = when (danmakuPosition) {
        DanmakuPosition.CROSS -> dmCrossOverhangDeg
        DanmakuPosition.ABOVE -> dmAboveOverhangDeg
        DanmakuPosition.BELOW -> dmBelowOverhangDeg
        DanmakuPosition.INSIDE, DanmakuPosition.SURROUND -> 0.0f
    }

    fun activeDanmakuGapDeg(): Float = when (danmakuPosition) {
        DanmakuPosition.ABOVE -> dmAboveGapDeg
        DanmakuPosition.BELOW -> dmBelowGapDeg
        else -> 0.0f
    }

    fun activeDanmakuRows(): Int = when (danmakuPosition) {
        DanmakuPosition.ABOVE, DanmakuPosition.SURROUND -> dmAboveRows
        DanmakuPosition.BELOW -> dmBelowRows
        else -> DanmakuSettings.DEFAULT_STRIP_ROWS
    }

    fun withActiveDanmakuOverhang(overhangDeg: Float): GlobalPaletteSettings = when (danmakuPosition) {
        DanmakuPosition.CROSS -> copy(
            dmCrossOverhangDeg = overhangDeg.coerceIn(
                DanmakuDepthMath.CROSS_MIN_OVERHANG_DEG,
                DanmakuDepthMath.CROSS_MAX_OVERHANG_DEG,
            ),
        )
        DanmakuPosition.ABOVE -> copy(
            dmAboveOverhangDeg = overhangDeg.coerceIn(
                DanmakuDepthMath.STRIP_MIN_OVERHANG_DEG,
                DanmakuDepthMath.CROSS_MAX_OVERHANG_DEG,
            ),
        )
        DanmakuPosition.BELOW -> copy(
            dmBelowOverhangDeg = overhangDeg.coerceIn(
                DanmakuDepthMath.STRIP_MIN_OVERHANG_DEG,
                DanmakuDepthMath.CROSS_MAX_OVERHANG_DEG,
            ),
        )
        DanmakuPosition.INSIDE, DanmakuPosition.SURROUND -> this
    }

    fun withActiveDanmakuGap(gapDeg: Float): GlobalPaletteSettings = when (danmakuPosition) {
        DanmakuPosition.ABOVE -> copy(dmAboveGapDeg = gapDeg.coerceIn(DanmakuDepthMath.STRIP_MIN_GAP_DEG, DanmakuDepthMath.STRIP_MAX_GAP_DEG))
        DanmakuPosition.BELOW -> copy(dmBelowGapDeg = gapDeg.coerceIn(DanmakuDepthMath.STRIP_MIN_GAP_DEG, DanmakuDepthMath.STRIP_MAX_GAP_DEG))
        else -> this
    }

    fun withActiveDanmakuRows(rows: Int): GlobalPaletteSettings = when (danmakuPosition) {
        DanmakuPosition.ABOVE, DanmakuPosition.SURROUND -> copy(dmAboveRows = rows.coerceIn(1, 5))
        DanmakuPosition.BELOW -> copy(dmBelowRows = rows.coerceIn(1, 5))
        else -> this
    }
}

/** Hover target inside the 1024x768 palette coordinate space. */
sealed class PaletteHover {
    data object None : PaletteHover()
    data class Tab(val index: Int) : PaletteHover()
    data object Pin : PaletteHover()
    data object SubtitleMoreFooter : PaletteHover()
    data object StoragePermAction : PaletteHover()
    /** The 「手模式 ›」 link at the right of the 屏幕 tab's first page footer. */
    data object ScreenMoreFooter : PaletteHover()
    /** The 「透视键盘区 ›」 link on the 屏幕 tab's first page footer (hidden without ALPHA_BLEND). */
    data object ScreenPtWinFooter : PaletteHover()
    /** The 「多屏 ›」 link on the Dreama Host 屏幕 tab's first page footer. */
    data object ScreenMultiScreenFooter : PaletteHover()
    data class Row(
        val index: Int,
        val chipIndex: Int = -1,
        val onReset: Boolean = false,
        val onSlider: Boolean = false,
        val onFloatAutoChip: Boolean = false,
        val stepperDir: Int = 0,
        val onRetry: Boolean = false,
        val splitSide: Int = 0, // -1 = left half (Back), +1 = right half (Look) on Danmaku Page 1 Row 3
    ) : PaletteHover()
}

/** Side effects produced by a single palette interaction step. */
data class PaletteActionResult(
    val changed: Boolean = false,
    val stereoChanged: Boolean = false,
    val sourceFormatChanged: Boolean = false,
    val screenChanged: Boolean = false,
    // With screenChanged: the 巨幕 preset went on or off, sent as setLocalScreenGiant (it moves
    // the screen as well as sizing it) rather than as plain dimensions
    val screenGiantChanged: Boolean = false,
    // A 舒适 value changed: sent to the renderer (XrRenderer.setImmersiveComfort) at once
    val immersiveComfortChanged: Boolean = false,
    val environmentChanged: Boolean = false,
    val danmakuChanged: Boolean = false,
    val danmakuRetryRequested: Boolean = false,
    val floatOrLayerChanged: Boolean = false,
    val subtitleTrackChanged: Boolean = false,
    val audioTrackChanged: Boolean = false,
    val subtitleStyleChanged: Boolean = false,
    val subtitleRetryRequested: Boolean = false,
    val openAllFilesSettingsRequested: Boolean = false,
    val hapticKind: Int = XrShared.PALETTE_HAPTIC_NONE,
    val clickSound: Boolean = false,
    val toastMessage: String? = null,
    val saveVideoOverrides: Boolean = false,
    val saveGlobalSettings: Boolean = false,
    /** Quality id the viewer chose on the 清晰度 row (the playing id cancels a pending switch). */
    val qualityRequestId: String? = null,
    /**
     * The 「手模式」 row was switched: the model is now drawn, as hands when
     * [PaletteController.controllerHands], else as the controller. Applied live and saved.
     */
    val handModeChanged: Boolean = false,
    /** Dreama Host 舒适 tab: picture comfort grade (brightness/contrast/gamma/saturation) changed. */
    val pictureChanged: Boolean = false,
    /** Dreama Host 串流 tab: 深度对齐 (逐帧 / 低延迟) changed. */
    val depthAlignChanged: Boolean = false,
    /** Dreama Host 串流 tab: 统计信息 overlay toggled. */
    val statsOverlayChanged: Boolean = false,
    /** Dreama Host 串流 tab: user tapped 断开连接. */
    val disconnectRequested: Boolean = false,
    /** Passthrough window ("透视键盘区") toggle changed. */
    val ptWindowToggleChanged: Boolean = false,
    /** Passthrough window edit command (XrShared.PT_WIN_EDIT_CMD_*). */
    val ptWindowEditCommand: Int = XrShared.PT_WIN_EDIT_CMD_NONE,
    /** Dreama Host 「多屏」 screen count changed (triggers graceful stream restart). */
    val multiScreenChanged: Boolean = false,
    /** Dreama Host 「副屏帧率」 (30 / 60) changed (triggers graceful stream restart when multi-screen is active). */
    val extraScreenFpsChanged: Boolean = false,
    /** Dreama Host 「重新排列」 confirmed on the 多屏 page: return all extra screens to the auto arc. */
    val multiScreenRearrangeRequested: Boolean = false,
)

/**
 * Pure Kotlin state machine & 1024x768 layout hit-tester for the VR Quick Palette
 * (ux-spec.md §6.3-§6.4 & mockups/vr-palette.html). Zero Android graphics deps so every
 * tab, row, detent, reset, disabled state, per-video isolation rule, and pixel hitbox is
 * deterministically verified under JVM unit tests.
 */
class PaletteController @JvmOverloads constructor(
    initialGlobal: GlobalPaletteSettings = GlobalPaletteSettings(),
    initialVideo: VideoPaletteOverrides = VideoPaletteOverrides(),
    val strings: PaletteStrings = PaletteStrings(),
    var cylinderSupported: Boolean = true,
    var danmakuSupported: Boolean = false,
    var danmakuLoadFailed: Boolean = false,
    var depthModelUnavailable: Boolean = false,
    var danmakuGlUnavailable: Boolean = false,
    val sessionKind: PaletteSessionKind = PaletteSessionKind.LOCAL_FILE,
    alphaBlendSupported: Boolean = true,
) {
    /** Whether the OpenXR runtime offers XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND. */
    var alphaBlendSupported: Boolean = alphaBlendSupported
        set(value) {
            field = value
            if (!value && screenPage == SCREEN_PAGE_PT_WINDOW) {
                screenPage = 0
            }
        }

    /** Passthrough window ("透视键盘区") UI state synced with native renderer & session store. */
    var ptWindowEnabled: Boolean = false
        private set
    var ptWindowHasRegion: Boolean = false
        private set
    var ptWindowEditing: Boolean = false
        private set

    fun syncPassthroughWindow(enabled: Boolean, hasRegion: Boolean, editing: Boolean) {
        ptWindowEnabled = enabled
        ptWindowHasRegion = hasRegion
        ptWindowEditing = editing
    }

    /** True when the passthrough window controls are offered (requires ALPHA_BLEND, flat screen). */
    val canShowPtWindow: Boolean
        get() = alphaBlendSupported && !immersiveActive

    fun isPtWindowPage(page: Int): Boolean = canShowPtWindow && page == SCREEN_PAGE_PT_WINDOW

    val onPtWindowPage: Boolean
        get() = activeTab == XrShared.PALETTE_TAB_SCREEN && isPtWindowPage(activePage)
    /** True when this palette drives a live Dreama Host Mac desktop stream. */
    val isDreamaHost: Boolean
        get() = sessionKind == PaletteSessionKind.DREAMA_HOST

    /** True when the Dreama Host 「多屏」 page and footer link are offered (flat desktop mode). */
    val canShowMultiScreen: Boolean
        get() = isDreamaHost && !immersiveActive

    fun isMultiScreenPage(page: Int): Boolean = canShowMultiScreen && page == SCREEN_PAGE_MULTI_SCREEN

    val onMultiScreenPage: Boolean
        get() = activeTab == XrShared.PALETTE_TAB_SCREEN && isMultiScreenPage(activePage)

    /** Dynamic X bounds of the 「多屏 ›」 footer pill on 屏幕 tab page 0. */
    fun screenMultiBtnX0(): Float = if (canShowPtWindow) SCREEN_MULTI_BTN_X0 else SCREEN_MULTI_BTN_NO_PT_X0
    fun screenMultiBtnX1(): Float = if (canShowPtWindow) SCREEN_MULTI_BTN_X1 else SCREEN_MULTI_BTN_NO_PT_X1

    /** Localized strings for Dreama Host streaming rows/tabs (mirrors [immersiveStrings]). */
    var hostStrings: DreamaHostPaletteStrings = DreamaHostPaletteStrings()

    // Dreama Host multi-screen state (unused in LOCAL_FILE sessions)
    var hostMultiScreenCount: Int = DreamaHostPaletteStore.DEFAULT_MULTI_SCREEN_COUNT
        private set
    var hostExtraScreenFps: Int = DreamaHostPaletteStore.DEFAULT_EXTRA_SCREEN_FPS
        private set
    var hostMultiScreenSupportedByMac: Boolean = false
        private set
    var hostMacMaxExtraScreens: Int = 0
        private set
    var hostHeadsetMaxExtraScreens: Int = XrShared.XR_MAX_EXTRA_SCREENS
        private set
    var hostMultiScreenApplying: Boolean = false
        private set
    var hostMultiScreenAdding: Boolean = true
        private set
    var hostMultiScreenDisabledReasonOverride: String? = null
        private set
    /** Number of extra screens that currently have user-placed overrides stored. */
    var hostMultiScreenPlacedCount: Int = 0
        private set
    /** True while the 「重新排列」 button on the 多屏 page is awaiting inline confirmation. */
    var hostMultiScreenConfirmRearrange: Boolean = false
        private set

    /** Effective runtime upper bound on total screens = min(Mac max, headset swapchain budget max). */
    val hostMultiScreenMaxTotal: Int
        get() = DreamaHostPaletteStore.effectiveMaxTotalScreens(
            macSupportsMultiScreen = hostMultiScreenSupportedByMac,
            macMaxExtraScreens = hostMacMaxExtraScreens,
            headsetMaxExtraScreens = hostHeadsetMaxExtraScreens,
        )

    /** Currently selected total screen count clamped to the live runtime max. */
    val hostMultiScreenDisplayCount: Int
        get() = hostMultiScreenCount.coerceIn(1, hostMultiScreenMaxTotal)

    /** Why 「多屏」 is greyed out right now, or null when adjustable. */
    val hostMultiScreenDisabledMessage: String?
        get() = when {
            !hostMultiScreenSupportedByMac ->
                hostMultiScreenDisabledReasonOverride ?: hostStrings.multiScreenUnsupportedMac
            hostMacMaxExtraScreens <= 0 ->
                hostMultiScreenDisabledReasonOverride ?: hostStrings.multiScreenDisabledOnMac
            hostHeadsetMaxExtraScreens <= 0 -> hostStrings.multiScreenHeadsetLimit
            else -> null
        }

    /** Soft smoothness hint shown whenever the user selects more than 3 total screens. */
    val hostMultiScreenShowSoftHint: Boolean
        get() = hostMultiScreenDisabledMessage == null &&
            hostMultiScreenDisplayCount > DreamaHostPaletteStore.SOFT_HINT_SCREEN_THRESHOLD

    fun syncHostMultiScreenCaps(
        macSupported: Boolean,
        macMaxExtra: Int,
        headsetMaxExtra: Int,
        disabledReason: String? = null,
    ) {
        hostMultiScreenSupportedByMac = macSupported
        hostMacMaxExtraScreens = macMaxExtra.coerceAtLeast(0)
        hostHeadsetMaxExtraScreens = headsetMaxExtra.coerceAtLeast(0)
        hostMultiScreenDisabledReasonOverride = disabledReason
    }

    /** True when 「重新排列」 can reset at least one active or stored extra screen placement. */
    val hostMultiScreenCanRearrange: Boolean
        get() = canShowMultiScreen && hostMultiScreenDisabledMessage == null &&
            (hostMultiScreenDisplayCount > 1 || hostMultiScreenPlacedCount > 0)

    fun syncHostMultiScreenPlacedCount(count: Int) {
        hostMultiScreenPlacedCount = count.coerceAtLeast(0)
        if (!hostMultiScreenCanRearrange) {
            hostMultiScreenConfirmRearrange = false
        }
    }

    fun setHostMultiScreenApplying(applying: Boolean, adding: Boolean = true) {
        hostMultiScreenApplying = applying
        hostMultiScreenAdding = adding
    }

    fun formatMultiScreenCount(): String =
        String.format(Locale.CHINA, hostStrings.multiScreenCountFmt, hostMultiScreenDisplayCount)

    fun formatMultiScreenLimitHint(): String =
        String.format(Locale.CHINA, hostStrings.multiScreenLimitHintFmt, hostMultiScreenMaxTotal)

    /** Sets desired total screen count (clamped to runtime 1..min(Mac, headset)) and persists it. */
    fun setHostMultiScreenCount(count: Int): PaletteActionResult {
        if (!canShowMultiScreen || hostMultiScreenDisabledMessage != null) {
            return PaletteActionResult()
        }
        val maxTotal = hostMultiScreenMaxTotal
        val cur = hostMultiScreenDisplayCount
        val target = count.coerceIn(1, maxTotal)
        if (target == cur && hostMultiScreenCount == target) {
            return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
        }
        hostMultiScreenAdding = target > cur
        hostMultiScreenCount = target
        hostMultiScreenConfirmRearrange = false
        return PaletteActionResult(
            changed = true,
            multiScreenChanged = true,
            saveGlobalSettings = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
        )
    }

    fun stepHostMultiScreenCount(steps: Int): PaletteActionResult {
        if (steps == 0) return PaletteActionResult()
        if (!canShowMultiScreen || hostMultiScreenDisabledMessage != null) {
            return PaletteActionResult()
        }
        val maxTotal = hostMultiScreenMaxTotal
        val cur = hostMultiScreenDisplayCount
        val target = (cur + steps).coerceIn(1, maxTotal)
        if (target == cur) {
            return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
        }
        return setHostMultiScreenCount(target)
    }

    fun setHostExtraScreenFps(fps: Int): PaletteActionResult {
        if (!canShowMultiScreen || hostMultiScreenDisabledMessage != null) {
            return PaletteActionResult()
        }
        val target = DreamaHostPaletteStore.sanitizeExtraScreenFps(fps)
        if (target == hostExtraScreenFps) {
            return PaletteActionResult()
        }
        hostExtraScreenFps = target
        hostMultiScreenConfirmRearrange = false
        return PaletteActionResult(
            changed = true,
            extraScreenFpsChanged = true,
            saveGlobalSettings = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
        )
    }

    /**
     * Handles clicking Row 2 (「重新排列」) on the Dreama Host 多屏 page:
     * first tap arms inline confirmation (「确认重新排列」 | 「取消」);
     * tapping the left half confirms and resets all extra screens back to the auto arc,
     * tapping the right half cancels without changing anything.
     */
    fun triggerHostMultiScreenRearrange(splitSide: Int = 0): PaletteActionResult {
        if (!hostMultiScreenCanRearrange) {
            hostMultiScreenConfirmRearrange = false
            return PaletteActionResult()
        }
        if (!hostMultiScreenConfirmRearrange) {
            hostMultiScreenConfirmRearrange = true
            return PaletteActionResult(
                changed = true,
                hapticKind = XrShared.PALETTE_HAPTIC_TICK,
                clickSound = true,
            )
        }
        hostMultiScreenConfirmRearrange = false
        if (splitSide > 0) {
            // Right half = 「取消」
            return PaletteActionResult(
                changed = true,
                hapticKind = XrShared.PALETTE_HAPTIC_TICK,
                clickSound = true,
            )
        }
        // Left half (or direct call with splitSide <= 0) = 「确认重新排列」
        hostMultiScreenPlacedCount = 0
        return PaletteActionResult(
            changed = true,
            multiScreenRearrangeRequested = true,
            toastMessage = hostStrings.multiScreenRearrangedToast,
            hapticKind = XrShared.PALETTE_HAPTIC_CLICK,
            clickSound = true,
        )
    }

    // Dreama Host live state (unused in LOCAL_FILE sessions)
    var hostRoomEnvId: Int = PreferenceConfiguration.VR_ENV_HOME_THEATER
        private set
    /**
     * User's chosen Dreama Host room ID to persist. Runtime fallbacks via [applyFallbackRoom]
     * update only the shown [hostRoomEnvId] and never overwrite [persistedHostRoomEnvId].
     */
    var persistedHostRoomEnvId: Int = PreferenceConfiguration.VR_ENV_HOME_THEATER
        private set
    var hostConvergencePct: Int = DreamaHostPaletteStore.DEFAULT_CONVERGENCE_PCT
        private set
    var hostDefaultConvergencePct: Int = DreamaHostPaletteStore.DEFAULT_CONVERGENCE_PCT
        private set
    var hostPictureBrightness: Int = XrShared.PICTURE_BRIGHTNESS_DEFAULT
        private set
    var hostPictureContrast: Int = XrShared.PICTURE_CONTRAST_DEFAULT
        private set
    var hostPictureGamma: Int = XrShared.PICTURE_GAMMA_DEFAULT
        private set
    var hostPictureSaturation: Int = XrShared.PICTURE_SATURATION_DEFAULT
        private set
    var hostDepthAlign: DreamaDepthAlign = DreamaDepthAlign.EXACT
        private set
    var hostStatsOverlay: Boolean = false
        private set
    var hostDepthSourceStatus: HostDepthSourceStatus = HostDepthSourceStatus.MAC
        private set
    var hostDepthSourceDetail: String = ""
        private set
    var hostConnectionSummary: String = ""
        private set
    var hostConnectionQuality: HostConnectionQuality = HostConnectionQuality.GOOD
        private set
    var global: GlobalPaletteSettings = initialGlobal
        private set
    /**
     * User's chosen environment to persist. Runtime fallbacks (e.g. room load failure -> DIM)
     * change only the shown [global].environment and never overwrite [persistedEnvironment].
     */
    var persistedEnvironment: PaletteEnvironment = initialGlobal.environment
        private set
    var video: VideoPaletteOverrides = initialVideo
        private set

    /** Snapshot of [global] with [persistedEnvironment] restored for durable saving. */
    fun persistedGlobal(): GlobalPaletteSettings =
        if (global.environment == persistedEnvironment) global
        else global.copy(environment = persistedEnvironment)

    var activeTab: Int = XrShared.PALETTE_TAB_3D
        private set
    var danmakuPage: Int = 0
        private set
    var subtitlePage: Int = 0
        private set
    // The 舒适 tab's page (the 屏幕 tab's place round the viewer): 0 the eyes, 1 the posture
    var comfortPage: Int = 0
        private set
    /** 屏幕 tab: page 0 = 大小 / 距离 / 曲度 / 环境, page 1 = 「手模式」 (and ‹ 返回). */
    var screenPage: Int = 0
        private set
    /**
     * How the renderer draws the controllers, kept in step with it by [syncControllerLook]:
     * whether the model is drawn at all (the 显示 panel's 手柄模型 row) and whether it is drawn
     * as hands rather than the controller (the settings' 手柄外观).
     */
    var controllerModelOn: Boolean = true
        private set
    var controllerHands: Boolean = true
        private set
    /**
     * Whether [page] of the 屏幕 tab is its 「手模式」 page; round the viewer the tab is 舒适, whose
     * 「手模式」 page comes after its two pages of sliders.
     */
    fun isHandModePage(page: Int): Boolean =
        page == if (immersiveActive) COMFORT_PAGE_HAND_MODE else SCREEN_PAGE_HAND_MODE
    /** The 屏幕 tab (round the viewer the 舒适 tab) is showing its 「手模式」 page. */
    val onHandModePage: Boolean
        get() = activeTab == XrShared.PALETTE_TAB_SCREEN && isHandModePage(activePage)
    /** 「手模式」 reads 开 only when hands are what is drawn: the look is hands and the model is on. */
    val handModeOn: Boolean
        get() = controllerHands && controllerModelOn
    /**
     * The 「手模式」 chip shown chosen: 开 (0) for hands, 关 (1) for the controller, and neither
     * (-1) while the 显示 panel has the model off, when nothing is drawn at all.
     */
    val handModeChip: Int
        get() = when {
            !controllerModelOn -> -1
            controllerHands -> 0
            else -> 1
        }
    var subtitleLoadFailed: Boolean = false
    var subtitleGlUnavailable: Boolean = false
        set(value) {
            field = value
            if (value) {
                subtitlePage = 0
                subtitleLoadFailed = false
            }
        }
    var danmakuWindowEmpty: Boolean = false
    /** T6: true when local video on Android 11+ lacks All Files Access for non-media sibling files. */
    var localSidecarPermissionNeeded: Boolean = false
    /** T6: true ONLY when `MANAGE_EXTERNAL_STORAGE` is declared in AndroidManifest.xml. */
    var canOpenAllFilesSettings: Boolean = false
    /** G5a §6.13 / F3: current effective display aspect ratio, screen center elevation, measured depth, and active direct-drag axis. */
    var videoAspect: Float = 16f / 9f
    var screenCenterElevDeg: Float = 0.0f
    var screenPitchDeg: Float? = null
    var contentPhiDeg: Float = 0.0f
    var dmZoneDragAxis: Int = XrShared.DMZONE_AXIS_NONE
    var belowSubtitleReserveDeg: Float = 0.0f
    var nativeDanmakuLayout: NativeDanmakuResolvedLayout? = null
    var isOpen: Boolean = false
        private set

    val activePage: Int
        get() = when (activeTab) {
            XrShared.PALETTE_TAB_DANMAKU -> if (isDreamaHost) 0 else danmakuPage
            XrShared.PALETTE_TAB_SUBTITLE -> if (isDreamaHost) 0 else subtitlePage
            XrShared.PALETTE_TAB_SCREEN -> if (immersiveActive) comfortPage else screenPage
            else -> 0
        }
    var isPinned: Boolean = false
        private set
    var isHandTrackingMode: Boolean = false
        private set
    var isDimFallback: Boolean = false
        private set
    var hover: PaletteHover = PaletteHover.None
        private set

    var subtitleTracks: List<PaletteSubtitleTrack> = emptyList()
        private set
    var audioTracks: List<PaletteAudioTrack> = emptyList()
        private set
    var defaultSourceFormat: StereoSourceFormat = StereoSourceFormat.AUTO
        private set
    /** What 自动 picks for this video's picture: the 片源, and a round picture's packing */
    var sourceShape: SourceShapeDefaults = SourceShapeDefaults()
        private set
    var immersiveStrings: ImmersiveStrings = ImmersiveStrings()
    var defaultSubtitleId: String? = null
        private set
    var defaultAudioId: String? = null
        private set
    private var subtitleDefaultCaptured: Boolean = false
    private var audioDefaultCaptured: Boolean = false
    // S4: Latch so LIMIT haptic fires once on entering danmaku width cap, or the distance's own
    // 0.5 / 40 m end, during a drag
    private var dmWidthCapLimitLatched: Boolean = false
    private var screenDistEndLimitLatched: Boolean = false
    // R4: Relative size-slider drag anchor so touching a clamped 30..90 deg size slider after
    // a distance push (12..30 or 90..110 deg) moves smoothly from the real FOV with zero jump.
    private var sizeSliderDragActive: Boolean = false
    private var sizeSliderStartFov: Float = ScreenReadout.FOV_DEFAULT_DEG
    private var sizeSliderStartFrac: Float = 0.0f
    // The slider track the trigger went down on (tab, page, row), or row -1: a held trigger
    // drags only a track it was pressed on, never one it reached from a chip or a label
    private var sliderDragTab: Int = -1
    private var sliderDragPage: Int = -1
    private var sliderDragRow: Int = -1

    /** Effective 3D strength (OFF when AI depth model failed in AUTO mode so UI matches actual flat output). */
    val effectiveStrength: DepthStrength
        get() = if (effectiveSourceFormat.isImmersive ||
            depthModelUnavailable && effectiveSourceFormat == StereoSourceFormat.AUTO
        ) {
            DepthStrength.OFF
        } else {
            video.strength ?: global.defaultStrength
        }

    /** Why 3D strength row is disabled right now, or null if adjustable. */
    val strengthDisabledMessage: String?
        get() = if (effectiveSourceFormat.isImmersive) {
            immersiveStrings.strengthReason
        } else if (depthModelUnavailable && effectiveSourceFormat == StereoSourceFormat.AUTO) {
            strings.depthModelUnavailableReason
        } else {
            null
        }

    /** The picture is round the viewer (a 180° / 360° 片源) rather than on the screen */
    val immersiveActive: Boolean
        get() = effectiveSourceFormat.isImmersive

    /** The packing 自动 gives the current round 片源 */
    val defaultImmersiveLayout: ImmersiveLayout
        get() = sourceShape.layoutFor(effectiveSourceFormat)

    /** The round picture's packing: the viewer's choice for this video, else 自动's */
    val effectiveImmersiveLayout: ImmersiveLayout
        get() = video.immersiveLayout ?: defaultImmersiveLayout

    /** What the renderer is asked to show: round, and how, or the flat screen */
    fun immersiveMode(): ImmersiveMode =
        if (immersiveActive) ImmersiveMode.of(effectiveSourceFormat, effectiveImmersiveLayout)
        else ImmersiveMode.FLAT

    /** Effective stereo source format (explicit per-video override, else plugin/container hint, else AUTO). */
    val effectiveSourceFormat: StereoSourceFormat
        get() = video.sourceFormat ?: defaultSourceFormat

    /** Selected subtitle index: 0 = OFF, 1..N = subtitleTracks[i - 1]. */
    val selectedSubtitleIndex: Int
        get() {
            if (subtitleTracks.isEmpty()) return 0
            val wanted = video.subtitleId ?: defaultSubtitleId ?: return 0
            if (wanted == SUBTITLE_OFF_ID) return 0
            val idx = subtitleTracks.indexOfFirst { it.id == wanted }
            if (idx >= 0) return idx + 1
            val normalizedWanted = PaletteTrackManager.normalizeLegacyTrackId(wanted)
            if (normalizedWanted != wanted) {
                val nIdx = subtitleTracks.indexOfFirst { it.id == normalizedWanted }
                if (nIdx >= 0) return nIdx + 1
            }
            return 0
        }

    val selectedSubtitleTrack: PaletteSubtitleTrack?
        get() {
            val idx = selectedSubtitleIndex
            return if (idx in 1..subtitleTracks.size) subtitleTracks[idx - 1] else null
        }

    val selectedSubtitleIsBitmap: Boolean
        get() = selectedSubtitleTrack?.isBitmap == true

    val selectedSubtitleIsUnsupported: Boolean
        get() = selectedSubtitleTrack?.isUnsupported == true

    /** S8 & S10: precise subtitle disabled reason distinguishing GL fail, graphic, and generic unsupported. */
    val subtitleUnsupportedMessage: String?
        get() = when {
            subtitleGlUnavailable -> strings.subGlUnavailableReason
            selectedSubtitleIsUnsupported && selectedSubtitleIsBitmap -> strings.subUnsupportedReason
            selectedSubtitleIsUnsupported -> strings.subUnsupportedGenericReason
            else -> null
        }

    /** G5a §6.13: Danmaku style & zone controls stay LIVE even when the current video has no danmaku source! */
    val danmakuControlsEnabled: Boolean
        get() = !danmakuGlUnavailable && !danmakuLoadFailed && (!danmakuSupported || global.danmakuOn)

    /** Resolves current danmaku zone geometry matching native `xr_overlay.c` (preferring native's live layout). */
    fun computeCurrentZoneLayout(): DanmakuZoneLayout {
        val dm = DanmakuSettings.fromGlobalPalette(global)
        val nativeLay = nativeDanmakuLayout
        if (nativeLay != null && (nativeLay.liveDrag || nativeLay.matches(dm))) {
            return nativeLay.layout
        }
        val aspect = videoAspect.coerceIn(0.5f, 4.0f)
        val roomOn = global.environment == PaletteEnvironment.THEATER
        val curve = global.screenCurvaturePct / 100.0f
        val effCurved = cylinderSupported && !roomOn && curve > DanmakuDepthMath.SCREEN_CURVE_EPS
        val screenRadiusM = if (effCurved) {
            DanmakuDepthMath.screenCurvatureRadius(global.screenDistM, curve)
        } else {
            0.0f
        }
        // As native draws the picture (overlayPictureVFovDeg), curved too: the engine reads the same
        val vFov = DanmakuDepthMath.pictureVFovDeg(global.screenFovDeg, aspect, effCurved, screenRadiusM, global.screenDistM)
        return DanmakuDepthMath.resolveZoneLayout(
            requestedPos = global.danmakuPosition,
            screenFovDeg = global.screenFovDeg,
            screenVFovDeg = vFov,
            screenCenterElevDeg = screenCenterElevDeg,
            cylinderSupported = cylinderSupported,
            roomOn = roomOn,
            area = global.danmakuArea,
            fontDeg = dm.fontAngularDeg(),
            requestedOverhangDeg = global.activeDanmakuOverhangDeg(),
            requestedGapDeg = global.activeDanmakuGapDeg(),
            requestedRows = global.activeDanmakuRows(),
            screenPitchDeg = screenPitchDeg,
            screenDistM = global.screenDistM,
            belowTopOffsetDeg = belowSubtitleReserveDeg,
            surroundManual = global.dmSurroundManual,
            surroundAzOffsetDeg = global.dmSurroundAzOffsetDeg,
            surroundElevDeg = global.dmSurroundElevDeg,
            surroundRadiusM = global.dmSurroundRadiusM,
            screenCurved = effCurved,
            screenRadiusM = screenRadiusM,
            screenNear = nativeLay?.screenNear
                ?: DanmakuDepthMath.surroundNearStart(global.screenNearSaved, global.screenDistM),
        )
    }

    /** Resolves current Far / Mid / Near depth bands matching native `xr_overlay.c` bit-for-bit. */
    fun computeCurrentDepthBands(): DanmakuDepthBands {
        val stereoOn = effectiveStrength != DepthStrength.OFF || effectiveSourceFormat != StereoSourceFormat.AUTO
        val effContent = DanmakuDepthMath.resolveContentPhi(stereoOn, effectiveSourceFormat, contentPhiDeg)
        return DanmakuDepthMath.computeDepthBands(
            contentPhiDeg = effContent,
            settings = DanmakuSettings.fromGlobalPalette(global),
            screenDistM = global.screenDistM,
            screenNear = nativeDanmakuLayout?.screenNear
                ?: DanmakuDepthMath.surroundNearStart(global.screenNearSaved, global.screenDistM),
        )
    }

    /** True when BELOW was requested and temporarily fell back to ABOVE (§6.13 / F3). */
    val showDanmakuBelowFallbackBanner: Boolean
        get() = global.danmakuPosition == DanmakuPosition.BELOW &&
            (computeCurrentZoneLayout().clampMask and XrShared.DANMAKU_CLAMP_FALLBACK_ABOVE) != 0

    /** True when ABOVE was requested (e.g. screen placed high) and temporarily fell back to BELOW (F3). */
    val showDanmakuAboveFallbackBanner: Boolean
        get() = global.danmakuPosition == DanmakuPosition.ABOVE &&
            (computeCurrentZoneLayout().clampMask and XrShared.DANMAKU_CLAMP_FALLBACK_BELOW) != 0

    /** Which Page 1 row on Danmaku tab should highlight during live direct zone drag (§6.13). */
    val dmZoneChangingRow: Int
        get() {
            if (activeTab != XrShared.PALETTE_TAB_DANMAKU || danmakuPage != 1) return -1
            val isStrip = global.danmakuPosition == DanmakuPosition.ABOVE || global.danmakuPosition == DanmakuPosition.BELOW
            return when (dmZoneDragAxis) {
                XrShared.DMZONE_AXIS_WIDTH -> if (global.danmakuPosition != DanmakuPosition.INSIDE && global.danmakuPosition != DanmakuPosition.SURROUND) 0 else -1
                XrShared.DMZONE_AXIS_GAP -> if (isStrip) 1 else -1
                XrShared.DMZONE_AXIS_ROWS -> if (isStrip) 2 else -1
                else -> -1
            }
        }

    /** Syncs live direct zone drag values from native `IN_DMZONE_*` onto the palette UI. */
    @JvmOverloads
    fun syncDirectZoneDrag(
        active: Boolean,
        axis: Int,
        overhangDeg: Float,
        gapDeg: Float,
        rows: Int,
        clampMask: Int = 0,
    ) {
        dmZoneDragAxis = if (active) axis else XrShared.DMZONE_AXIS_NONE
        if (active) {
            val isStrip = global.danmakuPosition == DanmakuPosition.ABOVE || global.danmakuPosition == DanmakuPosition.BELOW
            // A5/S7/F3: Never overwrite saved gap/rows during either ABOVE <-> BELOW temporary fallback
            val fallbackActive = (clampMask and (XrShared.DANMAKU_CLAMP_FALLBACK_ABOVE or XrShared.DANMAKU_CLAMP_FALLBACK_BELOW)) != 0
            var updated = global.withActiveDanmakuOverhang(overhangDeg)
            if (isStrip && !fallbackActive) {
                updated = updated.withActiveDanmakuGap(gapDeg).withActiveDanmakuRows(rows)
            }
            global = updated
        }
    }

    /** Syncs committed or undone direct zone drag values from native `IN_DMZONE_*`. */
    @JvmOverloads
    fun applyDirectZoneResult(
        overhangDeg: Float,
        gapDeg: Float,
        rows: Int,
        clampMask: Int = 0,
    ) {
        dmZoneDragAxis = XrShared.DMZONE_AXIS_NONE
        val isStrip = global.danmakuPosition == DanmakuPosition.ABOVE || global.danmakuPosition == DanmakuPosition.BELOW
        val fallbackActive = (clampMask and (XrShared.DANMAKU_CLAMP_FALLBACK_ABOVE or XrShared.DANMAKU_CLAMP_FALLBACK_BELOW)) != 0
        var updated = global.withActiveDanmakuOverhang(overhangDeg)
        if (isStrip && !fallbackActive) {
            updated = updated.withActiveDanmakuGap(gapDeg).withActiveDanmakuRows(rows)
        }
        global = updated
    }

    /** Syncs live surround sphere-drag placement from native `IN_DMZONE_SURROUND_*`. */
    fun syncSurroundSphereDrag(
        active: Boolean,
        axis: Int,
        manual: Boolean,
        azOffsetDeg: Float,
        elevDeg: Float,
        radiusM: Float,
    ) {
        dmZoneDragAxis = if (active) axis else XrShared.DMZONE_AXIS_NONE
        if (active) {
            global = global.copy(
                dmSurroundManual = manual,
                dmSurroundAzOffsetDeg = DanmakuDepthMath.wrapAngleDeg180(azOffsetDeg),
                dmSurroundElevDeg = elevDeg.coerceIn(
                    DanmakuDepthMath.SURROUND_DRAG_MIN_ELEV_DEG,
                    DanmakuDepthMath.SURROUND_DRAG_MAX_ELEV_DEG,
                ),
                dmSurroundRadiusM = radiusM.coerceIn(
                    DanmakuDepthMath.SURROUND_DRAG_MIN_RADIUS_M,
                    DanmakuDepthMath.SURROUND_DRAG_MAX_RADIUS_M,
                ),
            )
        }
    }

    /** Commits or restores surround sphere-drag placement on release or B-undo. */
    fun applySurroundSphereResult(
        manual: Boolean,
        azOffsetDeg: Float,
        elevDeg: Float,
        radiusM: Float,
    ) {
        dmZoneDragAxis = XrShared.DMZONE_AXIS_NONE
        global = global.copy(
            dmSurroundManual = manual,
            dmSurroundAzOffsetDeg = if (manual) DanmakuDepthMath.wrapAngleDeg180(azOffsetDeg) else 0.0f,
            dmSurroundElevDeg = elevDeg.coerceIn(
                DanmakuDepthMath.SURROUND_DRAG_MIN_ELEV_DEG,
                DanmakuDepthMath.SURROUND_DRAG_MAX_ELEV_DEG,
            ),
            dmSurroundRadiusM = radiusM.coerceIn(
                DanmakuDepthMath.SURROUND_DRAG_MIN_RADIUS_M,
                DanmakuDepthMath.SURROUND_DRAG_MAX_RADIUS_M,
            ),
        )
    }

    /** Returns manually placed surround band back to automatic placement (on recenter or reset). */
    fun resetSurroundToAuto() {
        dmZoneDragAxis = XrShared.DMZONE_AXIS_NONE
        global = global.copy(
            dmSurroundManual = false,
            dmSurroundAzOffsetDeg = 0.0f,
            dmSurroundElevDeg = DanmakuDepthMath.SURROUND_DEFAULT_CENTER_DEG,
            dmSurroundRadiusM = DanmakuDepthMath.SURROUND_RADIUS_MAX_M,
        )
    }

    /** D2: true when danmaku is enabled & healthy but the current 60s window returned 0 items. */
    val showDanmakuEmptyNotice: Boolean
        get() = danmakuSupported && !danmakuGlUnavailable && !danmakuLoadFailed &&
            global.danmakuOn && danmakuWindowEmpty

    /** T6: 1-line Android 11+ permission hint on Danmaku tab when local video lacks All Files Access. */
    val showDanmakuStoragePermHint: Boolean
        get() = !danmakuSupported && !danmakuGlUnavailable && localSidecarPermissionNeeded

    /** T6: 1-line Android 11+ permission hint on Subtitle tab when local video has no external sidecars. */
    val showSubtitleStoragePermHint: Boolean
        get() = !subtitleGlUnavailable && localSidecarPermissionNeeded && subtitleTracks.none { it.isExternal }

    val canShowSubtitleMoreFooter: Boolean
        get() = !isDreamaHost && !qualityLayout && activeTab == XrShared.PALETTE_TAB_SUBTITLE && subtitlePage == 0 &&
            subtitleTracks.isNotEmpty() && selectedSubtitleIndex > 0 &&
            !subtitleLoadFailed && !selectedSubtitleIsUnsupported && !subtitleGlUnavailable

    /** T6: whether the bottom storage permission hint footer is currently visible on the active tab/page. */
    val activeStoragePermHintVisible: Boolean
        get() = if (isDreamaHost) false else when (activeTab) {
            XrShared.PALETTE_TAB_DANMAKU -> showDanmakuStoragePermHint
            XrShared.PALETTE_TAB_SUBTITLE -> !qualityLayout && showSubtitleStoragePermHint && (subtitlePage == 1 || !canShowSubtitleMoreFooter)
            else -> false
        }

    /** T6: clickable "去授权" action is ONLY enabled when `MANAGE_EXTERNAL_STORAGE` is declared in manifest. */
    val canClickStoragePermAction: Boolean
        get() = activeStoragePermHintVisible && canOpenAllFilesSettings

    /**
     * Selected audio index: 0..N-1 in audioTracks (or -1 if empty). Always the track that
     * plays: an unsupported one is never handed to the player, so one chosen in an earlier
     * session (or before its decoder went) shows the default instead.
     */
    val selectedAudioIndex: Int
        get() {
            if (audioTracks.isEmpty()) return -1
            for (wanted in listOfNotNull(video.audioId, defaultAudioId)) {
                val idx = audioTracks.indexOfFirst { it.id == wanted }
                if (idx >= 0 && !audioTracks[idx].isUnsupported) return idx
                val normalizedWanted = PaletteTrackManager.normalizeLegacyTrackId(wanted)
                if (normalizedWanted != wanted) {
                    val nIdx = audioTracks.indexOfFirst { it.id == normalizedWanted }
                    if (nIdx >= 0 && !audioTracks[nIdx].isUnsupported) return nIdx
                }
            }
            return audioTracks.indexOfFirst { !it.isUnsupported }.coerceAtLeast(0)
        }

    val selectedAudioTrack: PaletteAudioTrack?
        get() = audioTracks.getOrNull(selectedAudioIndex)

    /** Why screen size is disabled right now (3D theater room fixes screen to wall), or null if enabled. */
    val screenSizeDisabledMessage: String?
        get() = if (immersiveActive) immersiveStrings.screenReason
            else if (global.environment == PaletteEnvironment.THEATER) strings.screenSizeDisabledInRoom else null

    /** Why screen distance is disabled right now (3D theater room fixes screen to wall), or null if enabled. */
    val screenDistDisabledMessage: String?
        get() = if (immersiveActive) immersiveStrings.screenReason
            else if (global.environment == PaletteEnvironment.THEATER) strings.screenDistDisabledInRoom else null

    /** Why curvature is disabled right now, or null if enabled. */
    val curvatureDisabledMessage: String?
        get() = when {
            immersiveActive -> immersiveStrings.screenReason
            global.environment == PaletteEnvironment.THEATER -> strings.curveDisabledInRoom
            !cylinderSupported -> strings.curveUnsupportedHeadset
            else -> null
        }

    /** Why the environment row is disabled right now (a round picture puts the room away), or null. */
    val environmentDisabledMessage: String?
        get() = if (immersiveActive) immersiveStrings.environmentReason else null

    // ---- 舒适 tab: the 屏幕 tab's place while the picture is round the viewer (ImmersiveComfort.kt) ----

    /** Whether the picture shows each eye its own: the 舒适 tab's eye rows are for those only */
    val comfortStereo: Boolean
        get() = effectiveImmersiveLayout != ImmersiveLayout.MONO

    /** Why a 舒适 slider cannot be used now (a 单眼 picture's eye rows), or null */
    fun comfortDisabledMessage(r: ImmersiveComfortRow): String? =
        if (r.stereoOnly && !comfortStereo) immersiveStrings.comfort.monoReason else null

    /** The readout beside a 舒适 slider */
    fun formatComfortValue(r: ImmersiveComfortRow): String =
        ImmersiveComfortFormat.format(r, global.immersiveComfort.steps(r), immersiveStrings.comfort)

    private fun comfortRowAdjustable(page: Int, row: Int): Boolean {
        val r = ImmersiveComfortRow.at(page, row) ?: return false
        return comfortDisabledMessage(r) == null
    }

    private fun comfortResetVisible(page: Int, row: Int): Boolean {
        val r = ImmersiveComfortRow.at(page, row) ?: return false
        return comfortDisabledMessage(r) == null && global.immersiveComfort.steps(r) != r.defaultSteps
    }

    private fun comfortNormalized(page: Int, row: Int): Float {
        val r = ImmersiveComfortRow.at(page, row) ?: return 0f
        return r.fraction(global.immersiveComfort.steps(r))
    }

    // Each change goes to the renderer at once (the picture moves under the slider) and is saved
    private fun setComfortSteps(r: ImmersiveComfortRow, steps: Int, reset: Boolean): PaletteActionResult {
        val cur = global.immersiveComfort
        val next = r.clamp(steps)
        if (next == cur.steps(r)) return PaletteActionResult()
        global = global.copy(immersiveComfort = cur.with(r, next))
        return PaletteActionResult(
            changed = true,
            immersiveComfortChanged = true,
            hapticKind = if (!reset && next == r.defaultSteps) XrShared.PALETTE_HAPTIC_DETENT
                else XrShared.PALETTE_HAPTIC_TICK,
            clickSound = reset,
            saveGlobalSettings = true,
        )
    }

    private fun stepComfort(page: Int, row: Int, steps: Int): PaletteActionResult {
        val r = ImmersiveComfortRow.at(page, row) ?: return PaletteActionResult()
        val cur = global.immersiveComfort.steps(r)
        val next = r.clamp(cur + steps)
        if (next == cur) return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
        return setComfortSteps(r, next, reset = false)
    }

    private fun setComfortAt(page: Int, row: Int, fraction: Float): PaletteActionResult {
        val r = ImmersiveComfortRow.at(page, row) ?: return PaletteActionResult()
        return setComfortSteps(r, r.stepsAt(fraction), reset = false)
    }

    private fun resetComfort(page: Int, row: Int): PaletteActionResult {
        val r = ImmersiveComfortRow.at(page, row) ?: return PaletteActionResult()
        return setComfortSteps(r, r.defaultSteps, reset = true)
    }

    // ---- 清晰度 row (plugin playback only; see SubtitleTabLayout) ----

    /** True for plugin playback: the 字幕音轨 tab uses the three-page layout with a 清晰度 row. */
    var qualityLayout: Boolean = false
        private set

    val quality: PaletteQualityState = PaletteQualityState()

    /** Call once right after construction; the layout never changes for the life of the controller. */
    fun setQualityRowEnabled(enabled: Boolean) {
        qualityLayout = enabled
        if (subtitlePage >= SubtitleTabLayout.pageCount(enabled)) subtitlePage = 0
    }

    /** The plugin answered: [options] in its order, [activeId] playing, [defaultId] its own default for this item. */
    fun setQualityOptions(options: List<PaletteQualityOption>, activeId: String?, defaultId: String?) {
        quality.set(options, activeId, defaultId)
    }

    /** A new item or reload is loading: the row shows 「读取中…」. */
    fun clearQualityOptions() {
        quality.clear()
    }

    /** The item failed to load and its qualities are unknown: the row shows 「现在不能切换清晰度」. */
    fun setQualityUnavailable() {
        quality.setUnavailable()
    }

    /** The player started fetching [id]: its pending suffix turns from 「即将切换」 to 「切换中」. */
    fun onQualityApplying(id: String) {
        quality.markApplying(id)
    }

    /**
     * Shows the 清晰度 row (字幕音轨 tab, page 0) with the stepper on the playing quality,
     * for the error strip's 「切换其他清晰度」 button.
     */
    fun showQualityRow(): PaletteActionResult {
        if (!qualityLayout) return PaletteActionResult()
        if (activeTab == XrShared.PALETTE_TAB_DANMAKU) danmakuPage = 0
        screenPage = 0
        comfortPage = 0
        activeTab = XrShared.PALETTE_TAB_SUBTITLE
        subtitlePage = 0
        quality.resetCursor()
        return PaletteActionResult(changed = true)
    }

    /** A switch to [requestedId] ended with [activeId] playing; see [PaletteQualityState.settle]. */
    fun onQualitySettled(requestedId: String?, activeId: String?, options: List<PaletteQualityOption>?) {
        quality.settle(requestedId, activeId, options)
    }

    /** Value text of the stepper (the label only; the suffix is drawn separately). */
    val qualityValueLabel: String
        get() = quality.shownOption?.label ?: strings.qualityDefaultLabel

    /** Dim suffix after the label: the lock reason, 「即将切换」 / 「切换中」, or null. */
    val qualityValueSuffix: String?
        get() {
            val o = quality.shownOption ?: return null
            return o.lockedReason ?: when {
                quality.shownIsApplying -> strings.qualitySwitchingSuffix
                quality.shownIsPending -> strings.qualityPendingSuffix
                else -> null
            }
        }

    /** A switch is pending on the 清晰度 row: it is drawn like a row being changed. */
    val qualityRowPending: Boolean
        get() = quality.isSwitching

    /** Reason text when the row is greyed out, or null when it is a stepper. */
    val qualityDisabledReason: String?
        get() = when (quality.mode) {
            QualityRowMode.LOADING -> strings.qualityLoadingReason
            QualityRowMode.NONE -> strings.qualityNoneReason
            QualityRowMode.SINGLE -> strings.qualitySingleReason
            QualityRowMode.UNAVAILABLE -> strings.toastQualityUnavailableNow
            QualityRowMode.STEPPER -> null
        }

    private fun stepQuality(steps: Int): PaletteActionResult = qualityResult(quality.step(steps))

    private fun resetQuality(): PaletteActionResult = qualityResult(quality.reset())

    private fun qualityResult(step: PaletteQualityState.Step): PaletteActionResult = when (step) {
        PaletteQualityState.Step.None -> PaletteActionResult()
        PaletteQualityState.Step.Limit -> PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
        PaletteQualityState.Step.Cursor -> PaletteActionResult(
            changed = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
        )
        is PaletteQualityState.Step.Request -> PaletteActionResult(
            changed = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
            qualityRequestId = step.id,
        )
    }

    /** Slot of the visible subtitle-tab [page]/[row] (see [SubtitleTabLayout]). */
    private fun subSlot(page: Int, row: Int): Int = SubtitleTabLayout.slot(qualityLayout, page, row)

    private val subtitleStyleOk: Boolean
        get() = subtitleTracks.isNotEmpty() && selectedSubtitleIndex > 0 &&
            !subtitleLoadFailed && !selectedSubtitleIsUnsupported && !subtitleGlUnavailable

    /** True when the subtitle tab's page-0 row [row] shows 字幕没加载出来 with 重试. */
    private fun isSubtitleFailedRow(row: Int): Boolean =
        activeTab == XrShared.PALETTE_TAB_SUBTITLE && subtitlePage == 0 &&
            row == SubtitleTabLayout.failedRow(qualityLayout) &&
            !subtitleGlUnavailable && subtitleLoadFailed && selectedSubtitleIndex > 0

    /**
     * True for the 「手模式」 page's last row, "‹ 返回" to the first page of the 屏幕 tab (round
     * the viewer the 舒适 tab).
     */
    private fun isScreenBackRow(row: Int): Boolean =
        (onHandModePage || onPtWindowPage || onMultiScreenPage) && row == 3

    /** Page a click on subtitle-tab nav row [row] leads to, or -1 when the row is not a live nav row. */
    private fun subtitleNavTarget(row: Int, splitSide: Int): Int {
        if (activeTab != XrShared.PALETTE_TAB_SUBTITLE) return -1
        return when (subSlot(subtitlePage, row)) {
            SubtitleTabLayout.LEGACY_BACK -> 0
            SubtitleTabLayout.NAV_MORE -> if (subtitleStyleOk) 1 else -1
            SubtitleTabLayout.NAV_SPLIT -> if (splitSide > 0) 2 else 0
            SubtitleTabLayout.NAV_BACK -> 1
            else -> -1
        }
    }

    private fun setSubtitlePageResettingCursor(page: Int) {
        subtitlePage = page
        quality.resetCursor()
    }

    /**
     * Updates available ExoPlayer subtitle & audio tracks.
     * Captures the natural default track ID ONCE per media item (the first non-empty track list
     * observed before any user override is applied), so subsequent `onTracksChanged` callbacks
     * triggered by switching tracks NEVER overwrite the default or hide the reset button.
     */
    @JvmOverloads
    fun setTracks(
        subtitles: List<PaletteSubtitleTrack>,
        audios: List<PaletteAudioTrack>,
        defaultSubId: String? = subtitles.firstOrNull()?.id,
        defaultAudId: String? = audios.firstOrNull()?.id,
        forceResetDefaults: Boolean = false,
    ) {
        if (forceResetDefaults) {
            subtitleDefaultCaptured = false
            audioDefaultCaptured = false
            defaultSubtitleId = null
            defaultAudioId = null
        }
        val hadExternalBefore = subtitleTracks.any { it.isExternal }
        val hasExternalNow = subtitles.any { it.isExternal }
        subtitleTracks = subtitles
        audioTracks = audios
        if (!subtitleDefaultCaptured && subtitles.isNotEmpty()) {
            defaultSubtitleId = defaultSubId ?: SUBTITLE_OFF_ID
            subtitleDefaultCaptured = true
        } else if (subtitleDefaultCaptured
            && defaultSubtitleId == SUBTITLE_OFF_ID
            && !hadExternalBefore && hasExternalNow
            && defaultSubId != null && defaultSubId != SUBTITLE_OFF_ID
        ) {
            defaultSubtitleId = defaultSubId
        }
        if (!audioDefaultCaptured && audios.isNotEmpty()) {
            defaultAudioId = defaultAudId ?: audios.first().id
            audioDefaultCaptured = true
        }
        if (selectedSubtitleIndex <= 0 || selectedSubtitleIsUnsupported) {
            subtitlePage = 0
        }
    }

    /**
     * Records a plugin/container stereo hint as this video's default source format WITHOUT
     * writing it into [video] overrides, so explicit user selection of AUTO persists and
     * row reset restores the plugin hint.
     */
    fun seedDefaultSourceFormat(format: StereoSourceFormat) {
        defaultSourceFormat = format
    }

    /**
     * As [seedDefaultSourceFormat], from all that is known about the picture so far
     * ([SourceShape.resolve]); seeded again as more is learnt (the container's own metadata once
     * the tracks are read). The viewer's choices for the video stay on top.
     */
    fun seedSourceShape(defaults: SourceShapeDefaults) {
        sourceShape = defaults
        defaultSourceFormat = defaults.format
    }

    /**
     * Syncs screen size & distance saved externally by G1 trigger+stick adjustment (C2: 12..110 deg,
     * 0.5..40 m), with the nominal width saved with them (0 for none: the width they show).
     * Moved off the 巨幕 preset's size or distance, the chip goes off where it is.
     */
    @JvmOverloads
    fun syncExternalScreen(fovDeg: Float, distM: Float, nominalWidthM: Float = 0f) {
        val fov = ScreenReadout.clampDistFov(fovDeg)
        val dist = ScreenReadout.clampDist(distM)
        val moved = abs(fov - global.screenFovDeg) >= 0.05f || abs(dist - global.screenDistM) >= 0.005f
        global = global.copy(
            screenFovDeg = fov,
            screenDistM = dist,
            // The native side's own (it sets W on every path that changes the size), not checked
            // against these numbers, which a save in place reads off the head
            screenNominalWidthM = ScreenReadout.keptNominalWidth(nominalWidthM, fov, dist),
            screenGiant = global.screenGiant && !moved,
        )
    }

    /** The screen's nominal width as it stands (the kept one, else the width shown). */
    val screenNominalWidthM: Float
        get() = ScreenReadout.keptNominalWidth(global.screenNominalWidthM, global.screenFovDeg, global.screenDistM)

    /** Syncs palette native open/pinned/hand/dim-fallback state from IN_PALETTE_* slots. */
    fun syncNativeVisualState(
        open: Boolean,
        pinned: Boolean,
        handTrackingMode: Boolean,
        dimFallback: Boolean,
    ) {
        isOpen = open
        if (!open) {
            hostMultiScreenConfirmRearrange = false
        }
        isPinned = pinned
        isHandTrackingMode = handTrackingMode
        isDimFallback = dimFallback
    }

    // ---- Dreama Host session state & helpers ----

    /** Seeds Dreama Host persisted UI + streaming settings right after constructing the controller. */
    fun seedDreamaHostState(
        ui: DreamaHostUiState,
        depthAlign: DreamaDepthAlign,
        statsOverlay: Boolean,
        defaultConvPct: Int = DreamaHostPaletteStore.DEFAULT_CONVERGENCE_PCT,
    ) {
        global = ui.toGlobalPaletteSettings()
        persistedEnvironment = global.environment
        video = VideoPaletteOverrides()
        hostRoomEnvId = if (PreferenceConfiguration.isRoomEnvironment(ui.roomEnvId)) {
            ui.roomEnvId
        } else {
            PreferenceConfiguration.VR_ENV_HOME_THEATER
        }
        persistedHostRoomEnvId = hostRoomEnvId
        hostDefaultConvergencePct = defaultConvPct.coerceIn(10, 90)
        hostConvergencePct = ui.convergencePct.coerceIn(10, 90)
        hostPictureBrightness = PreferenceConfiguration.clampPicture(
            XrShared.PICTURE_BRIGHTNESS, ui.pictureBrightness,
        )
        hostPictureContrast = PreferenceConfiguration.clampPicture(
            XrShared.PICTURE_CONTRAST, ui.pictureContrast,
        )
        hostPictureGamma = PreferenceConfiguration.clampPicture(
            XrShared.PICTURE_GAMMA, ui.pictureGamma,
        )
        hostPictureSaturation = PreferenceConfiguration.clampPicture(
            XrShared.PICTURE_SATURATION, ui.pictureSaturation,
        )
        hostDepthAlign = depthAlign
        hostStatsOverlay = statsOverlay
        hostMultiScreenCount = ui.multiScreenCount.coerceIn(1, DreamaHostPaletteStore.MAX_STORED_SCREENS)
        hostExtraScreenFps = DreamaHostPaletteStore.sanitizeExtraScreenFps(ui.extraScreenFps)
        hostMultiScreenPlacedCount = ui.extraScreenPlacements.size
        hostMultiScreenConfirmRearrange = false
    }

    /** Updates live read-only depth-source and connection telemetry shown in Dreama Host tabs 0 & 3. */
    fun updateHostTelemetry(
        depthStatus: HostDepthSourceStatus,
        depthDetail: String,
        connectionSummary: String,
        quality: HostConnectionQuality,
    ) {
        hostDepthSourceStatus = depthStatus
        hostDepthSourceDetail = depthDetail
        hostConnectionSummary = connectionSummary
        hostConnectionQuality = quality
    }

    /** Snapshots current Dreama Host UI preferences for [DreamaHostPaletteStore.save]. */
    fun snapshotDreamaHostUiState(): DreamaHostUiState = DreamaHostUiState(
        environment = persistedEnvironment,
        roomEnvId = persistedHostRoomEnvId,
        screenFovDeg = global.screenFovDeg,
        screenDistM = global.screenDistM,
        screenCurvaturePct = global.screenCurvaturePct,
        screenNominalWidthM = screenNominalWidthM,
        screenGiant = global.screenGiant,
        giantPrevFovDeg = global.giantPrevFovDeg,
        giantPrevDistM = global.giantPrevDistM,
        giantPrevNominalWidthM = global.giantPrevNominalWidthM,
        depthStrength = effectiveStrength,
        depthLayer = global.depthLayer,
        convergencePct = hostConvergencePct,
        pictureBrightness = hostPictureBrightness,
        pictureContrast = hostPictureContrast,
        pictureGamma = hostPictureGamma,
        pictureSaturation = hostPictureSaturation,
        paletteOnRightHand = global.paletteOnRightHand,
        multiScreenCount = hostMultiScreenCount,
        extraScreenFps = hostExtraScreenFps,
    )

    /** Picture comfort grade array in `XrShared.PICTURE_*` order for `XrRenderer.setPicture`. */
    fun hostPictureArray(): IntArray = intArrayOf(
        hostPictureBrightness,
        hostPictureContrast,
        hostPictureGamma,
        hostPictureSaturation,
    )

    fun formatConvergenceValue(): String = "${hostConvergencePct}%"

    fun formatHostPictureValue(row: Int): String = when (row) {
        0 -> when {
            hostPictureBrightness == XrShared.PICTURE_BRIGHTNESS_DEFAULT -> hostStrings.pictureDefault
            hostPictureBrightness > 0 -> "+$hostPictureBrightness"
            else -> "$hostPictureBrightness"
        }
        1 -> if (hostPictureContrast == XrShared.PICTURE_CONTRAST_DEFAULT) {
            hostStrings.pictureDefault
        } else {
            "${hostPictureContrast}%"
        }
        2 -> if (hostPictureGamma == XrShared.PICTURE_GAMMA_DEFAULT) {
            hostStrings.pictureDefault
        } else {
            String.format(Locale.US, "%.2f", hostPictureGamma / 100f)
        }
        3 -> if (hostPictureSaturation == XrShared.PICTURE_SATURATION_DEFAULT) {
            hostStrings.pictureDefault
        } else {
            "${hostPictureSaturation}%"
        }
        else -> ""
    }

    fun formatHostDepthSourceLabel(): String {
        val base = when {
            effectiveStrength == DepthStrength.OFF -> hostStrings.depthSrcOff
            hostDepthSourceStatus == HostDepthSourceStatus.MAC -> hostStrings.depthSrcMac
            hostDepthSourceStatus == HostDepthSourceStatus.WAITING_MAC -> hostStrings.depthSrcWaitingMac
            hostDepthSourceStatus == HostDepthSourceStatus.CROSSFADE -> hostStrings.depthSrcCrossfade
            hostDepthSourceStatus == HostDepthSourceStatus.DEVICE -> hostStrings.depthSrcDevice
            hostDepthSourceStatus == HostDepthSourceStatus.DEVICE_LOADING -> hostStrings.depthSrcLoading
            else -> hostStrings.depthSrcOff
        }
        return if (effectiveStrength != DepthStrength.OFF && hostDepthSourceDetail.isNotBlank()) {
            "$base · $hostDepthSourceDetail"
        } else {
            base
        }
    }

    /** Computes native 3D warp separation (fraction of frame width), convergence (0..1), and depthLocal. */
    fun computeStereoParams(depthModel: String?): StereoRenderParams {
        val defaultSepUnits = com.limelight.preferences.PreferenceConfiguration.defaultSeparation(depthModel)
        val defaultConvPct = com.limelight.preferences.PreferenceConfiguration.defaultConvergence(depthModel)
        val convPct = if (isDreamaHost) hostConvergencePct else defaultConvPct
        val strength = effectiveStrength
        val srcFmt = effectiveSourceFormat
        val on = if (srcFmt.isImmersive) {
            // Round the viewer as the file has it: nothing for the screen's stereo pass to do
            false
        } else if (srcFmt != StereoSourceFormat.AUTO) {
            // Native SBS/OU never relies on the depth model; stays stereo even if depthGaveUp
            true
        } else {
            !depthModelUnavailable && strength != DepthStrength.OFF
        }
        val sepUnits = when (strength) {
            DepthStrength.OFF -> 0
            DepthStrength.SOFT -> DepthPresets.value(DepthPresets.COMFORT, defaultSepUnits)
            DepthStrength.STANDARD -> DepthPresets.value(DepthPresets.BALANCED, defaultSepUnits)
            DepthStrength.STRONG -> DepthPresets.value(DepthPresets.STRONG, defaultSepUnits)
        }
        return StereoRenderParams(
            on = on,
            separation = sepUnits / 1000f,
            convergence = convPct.coerceIn(10, 90) / 100f,
            depthLocal = global.depthLayer.depthScale / 100f,
            sourceFormat = effectiveSourceFormat,
        )
    }

    /** Formats the §6.13 percentage float readout (`贴屏` or `35%`, showing effective clamped value). */
    fun formatFloatValue(): String {
        val bands = computeCurrentDepthBands()
        val effPct = bands.midPct.roundToInt()
        if (effPct <= 0) return strings.floatFlat
        return "$effPct%"
    }

    /** Formats the §6.13 float readout toast (`漂浮感 35% · 中层 1.95 m · 画面 3.0 m`). */
    fun formatFloatToast(): String {
        val bands = computeCurrentDepthBands()
        val effPct = bands.midPct.roundToInt()
        if (effPct <= 0 && !bands.clampedByDist) {
            return strings.toastFloatFlat
        }
        val midStr = String.format(Locale.US, "%.2f", bands.midDistM)
        val scrStr = String.format(Locale.US, "%.1f", global.screenDistM)
        return when {
            bands.clampedByInside -> String.format(Locale.US, strings.toastFloatReadoutInside, effPct, midStr)
            bands.clampedByDist -> String.format(Locale.US, strings.toastFloatReadoutClose, effPct, midStr)
            else -> String.format(Locale.US, strings.toastFloatReadout, effPct, midStr, scrStr)
        }
    }

    /** Formats the §6.13 layer-spread readout toast (`层次 中 · 远 2.25 m · 中 1.95 m · 近 1.65 m`). */
    fun formatLayerToast(): String {
        val bands = computeCurrentDepthBands()
        val label = when (global.depthLayer) {
            DepthLayerLevel.OFF -> strings.layerOff
            DepthLayerLevel.SHALLOW -> strings.layerShallow
            DepthLayerLevel.MEDIUM -> strings.layerMedium
            DepthLayerLevel.DEEP -> strings.layerDeep
        }
        return String.format(
            Locale.US,
            strings.toastLayerReadout,
            label,
            String.format(Locale.US, "%.2f", bands.farDistM),
            String.format(Locale.US, "%.2f", bands.midDistM),
            String.format(Locale.US, "%.2f", bands.nearDistM),
        )
    }

    /** Formats §6.13 Danmaku Page 1 Row 0 width readout with optional clamp reason (`70°` or `60° · 不支持曲面`). */
    fun formatDanmakuWidthValue(): String {
        val lay = computeCurrentZoneLayout()
        val wStr = "${lay.widthDeg.roundToInt()}°"
        return when {
            (lay.clampMask and XrShared.DANMAKU_CLAMP_NO_CYL) != 0 -> "$wStr · ${strings.dmClampNoCyl}"
            (lay.clampMask and XrShared.DANMAKU_CLAMP_ROOM_WIDTH) != 0 -> "$wStr · ${strings.dmClampRoom}"
            else -> wStr
        }
    }

    /** Formats §6.13 Danmaku Page 1 Row 1 gap readout (`+1.0°`, `压住 2.0°`, + `· 屏幕太大`). */
    fun formatDanmakuGapValue(): String {
        val lay = computeCurrentZoneLayout()
        val g = lay.gapDeg
        val base = if (g < -0.05f) {
            String.format(Locale.US, strings.dmGapOverlapFmt, String.format(Locale.US, "%.1f", abs(g)))
        } else if (abs(g) < 0.05f) {
            "0.0°"
        } else {
            String.format(Locale.US, "+%.1f°", g)
        }
        val clamped = (lay.clampMask and (XrShared.DANMAKU_CLAMP_TOP_LIMIT or XrShared.DANMAKU_CLAMP_BOT_LIMIT)) != 0
        return if (clamped) "$base · ${strings.dmClampScreenBig}" else base
    }

    /** Formats §6.13 Danmaku Page 1 Row 2 rows readout (`3 行` or `2 行 · 屏幕太大`). */
    fun formatDanmakuRowsValue(): String {
        val lay = computeCurrentZoneLayout()
        val base = String.format(Locale.US, strings.dmRowsFmt, lay.rows)
        val clamped = (lay.clampMask and (XrShared.DANMAKU_CLAMP_TOP_LIMIT or XrShared.DANMAKU_CLAMP_BOT_LIMIT)) != 0
            && lay.rows < global.activeDanmakuRows()
        return if (clamped) "$base · ${strings.dmClampScreenBig}" else base
    }

    /** Slider tick positions for Danmaku Page 1 Row 0 width (`S+8 / S+20 / max` for CROSS; `S+8 / S+20 / S+40 / max` for strip). */
    fun danmakuWidthTicks(): FloatArray? {
        val pos = global.danmakuPosition
        if (pos == DanmakuPosition.INSIDE || pos == DanmakuPosition.SURROUND) return null
        val lay = computeCurrentZoneLayout()
        val span = lay.maxWidthDeg - lay.minWidthDeg
        if (span < 1.0f) return null
        if (pos == DanmakuPosition.CROSS) {
            val defW = global.screenFovDeg + 2.0f * DanmakuSettings.DEFAULT_CROSS_OVERHANG_DEG // S + 20 deg
            return if (defW > lay.minWidthDeg + 0.5f && defW < lay.maxWidthDeg - 0.5f) {
                val tDef = ((defW - lay.minWidthDeg) / span).coerceIn(0f, 1f)
                floatArrayOf(0f, tDef, 1f)
            } else {
                floatArrayOf(0f, 1f)
            }
        }
        // F3: ABOVE / BELOW default width is S+20 deg; keep S+8 (min), S+20 (default), S+40 (if inside range), max.
        val defW = global.screenFovDeg + 2.0f * DanmakuSettings.DEFAULT_STRIP_OVERHANG_DEG
        val wideW = global.screenFovDeg + 40.0f
        val ticks = ArrayList<Float>(4)
        ticks.add(0f)
        if (defW > lay.minWidthDeg + 0.5f && defW < lay.maxWidthDeg - 0.5f) {
            ticks.add(((defW - lay.minWidthDeg) / span).coerceIn(0f, 1f))
        }
        if (wideW > lay.minWidthDeg + 0.5f && wideW < lay.maxWidthDeg - 0.5f) {
            ticks.add(((wideW - lay.minWidthDeg) / span).coerceIn(0f, 1f))
        }
        ticks.add(1f)
        return ticks.toFloatArray()
    }

    /** Slider tick positions for Danmaku Page 1 Row 1 gap (A5: +1.0° min/default floor for ABOVE/BELOW). */
    fun danmakuGapTicks(): FloatArray? = when (global.danmakuPosition) {
        DanmakuPosition.ABOVE, DanmakuPosition.BELOW -> floatArrayOf(0.0f)
        else -> null
    }

    /** Formats the screen size readout (`62° 大` on detent, `56°` otherwise). */
    fun formatSizeValue(): String {
        val fovInt = global.screenFovDeg.roundToInt()
        val presetIdx = ScreenReadout.sizePresetIndex(global.screenFovDeg)
        val labels = arrayOf(strings.sizeSmall, strings.sizeMedium, strings.sizeLarge, strings.sizeGiant)
        val preset = if (presetIdx in labels.indices) labels[presetIdx] else null
        return if (preset != null) "${fovInt}° $preset" else "${fovInt}°"
    }

    /** Formats distance readout (`3.0 m`). */
    fun formatDistValue(): String = String.format(Locale.US, "%.1f m", global.screenDistM)

    /** Formats curvature readout (`平面` or `45%`). */
    fun formatCurveValue(): String =
        if (global.screenCurvaturePct <= 0) strings.curveFlat else "${global.screenCurvaturePct}%"

    /** Formats subtitle vertical position (`2°` or `2.5°`). */
    fun formatSubPosValue(): String {
        val tenths = (global.subtitlePosDeg * 10f).roundToInt()
        return if (tenths % 10 == 0) "${tenths / 10}°" else String.format(Locale.US, "%.1f°", tenths / 10f)
    }

    /** Formats per-video subtitle time offset (`0.0 s`, `+1.5 s`, `-2.0 s`). */
    fun formatSubOffsetValue(): String {
        val sec = video.subtitleOffsetMs / 1000.0f
        return if (video.subtitleOffsetMs == 0L) "0.0 s" else String.format(Locale.US, "%+.1f s", sec)
    }

    /** Bitmask of rows 0..3 on the active tab/page that accept stick-X / stick-click reset. */
    fun activeRowMask(): Int {
        var mask = 0
        val page = activePage
        for (r in 0 until XrShared.PALETTE_MAX_ROWS) {
            if (isRowAdjustable(activeTab, page, r)) {
                mask = mask or (1 shl r)
            }
        }
        return mask
    }

    /** Bitmask of rows 0..3 on the active tab/page whose control is a continuous slider track (§6.3). */
    fun sliderRowMask(): Int {
        var mask = 0
        val page = activePage
        for (r in 0 until XrShared.PALETTE_MAX_ROWS) {
            if (!isRowAdjustable(activeTab, page, r)) continue
            val kind = rowKind(activeTab, page, r)
            if (kind == RowControlKind.SLIDER || kind == RowControlKind.FLOAT_SLIDER) {
                mask = mask or (1 shl r)
            }
        }
        return mask
    }

    /** Of the slider rows, those that are a chip and a short track (FLOAT_SLIDER). */
    fun floatSliderRowMask(): Int {
        var mask = 0
        val page = activePage
        for (r in 0 until XrShared.PALETTE_MAX_ROWS) {
            if (isRowAdjustable(activeTab, page, r) && rowKind(activeTab, page, r) == RowControlKind.FLOAT_SLIDER) {
                mask = mask or (1 shl r)
            }
        }
        return mask
    }

    /**
     * Packed 12-bit row mask passed to native `nativeSetPaletteRowMask`:
     * bits 0..3 = adjustable rows (`activeRowMask`), bits 4..7 = continuous slider rows (`sliderRowMask`)
     * so native §6.3 near-ray distinguishes immediate slider drag from 32 px release-lock discrete clicks,
     * bits 8..11 = those of them whose track is the short one beside a chip (`floatSliderRowMask`), so
     * a press on the chip or the gap before the track is a click there rather than a drag.
     */
    fun nativeRowMask(): Int = (activeRowMask() and 0x0F) or ((sliderRowMask() and 0x0F) shl 4) or
        ((floatSliderRowMask() and 0x0F) shl 8)

    fun isRowAdjustable(tab: Int, page: Int, row: Int): Boolean {
        if (isDreamaHost) {
            return when (tab) {
                XrShared.PALETTE_TAB_3D -> when (row) {
                    0 -> strengthDisabledMessage == null
                    1, 2 -> true // 层次 chips, 会聚 slider; Row 3 = read-only 深度来源
                    else -> false
                }
                XrShared.PALETTE_TAB_SCREEN -> if (isHandModePage(page)) {
                    row == SCREEN_HAND_MODE_ROW || row == HOST_SCREEN_ROOM_ROW
                } else if (isPtWindowPage(page)) {
                    row == SCREEN_PT_WIN_TOGGLE_ROW
                } else if (isMultiScreenPage(page)) {
                    hostMultiScreenDisabledMessage == null &&
                        (row == SCREEN_MULTI_COUNT_ROW || row == SCREEN_MULTI_FPS_ROW)
                } else when (row) {
                    0 -> screenSizeDisabledMessage == null
                    1 -> screenDistDisabledMessage == null
                    2 -> curvatureDisabledMessage == null
                    3 -> environmentDisabledMessage == null
                    else -> false
                }
                XrShared.PALETTE_TAB_DANMAKU -> row in 0..3 // 舒适: 4 live picture comfort sliders
                XrShared.PALETTE_TAB_SUBTITLE -> row == 0 || row == 1 // 串流: 深度对齐, 统计信息
                else -> false
            }
        }
        return when (tab) {
        XrShared.PALETTE_TAB_3D -> when (row) {
            0 -> strengthDisabledMessage == null
            // 3: 层次 on the screen, 显示方式 round the viewer
            1, 2, 3 -> true
            else -> false
        }
        // Round the viewer the 舒适 tab: its three sliders a page, the fourth row the other page;
        // its 「手模式」 page is the 屏幕 tab's
        XrShared.PALETTE_TAB_SCREEN -> if (isHandModePage(page)) {
            row == SCREEN_HAND_MODE_ROW // Rows 1, 2 nothing to adjust; row 3 is "‹ 返回"
        } else if (isPtWindowPage(page)) {
            row == SCREEN_PT_WIN_TOGGLE_ROW
        } else if (immersiveActive) comfortRowAdjustable(page, row) else when (row) {
            0 -> screenSizeDisabledMessage == null
            1 -> screenDistDisabledMessage == null
            2 -> curvatureDisabledMessage == null
            3 -> environmentDisabledMessage == null
            else -> false
        }
        XrShared.PALETTE_TAB_DANMAKU -> when {
            danmakuGlUnavailable || danmakuLoadFailed -> false
            page == 0 -> when (row) {
                0 -> danmakuControlsEnabled // F3: Row 0 = 位置 (上方 / 下方 / 跨屏 / 屏内)
                1 -> danmakuSupported       // Row 1 = 弹幕开关 (开 / 关) or unsupported banner
                2 -> danmakuControlsEnabled // Row 2 = 不透明度
                else -> false               // Row 3 = "更多：弹幕区 · 字号 · 屏蔽 ›"
            }
            page == 1 -> if (!danmakuControlsEnabled) false else when (row) {
                0 -> global.danmakuPosition != DanmakuPosition.INSIDE && global.danmakuPosition != DanmakuPosition.SURROUND
                1 -> global.danmakuPosition != DanmakuPosition.SURROUND // 区域 (CROSS/INSIDE) or 离画面 (ABOVE/BELOW)
                2 -> global.danmakuPosition == DanmakuPosition.ABOVE || global.danmakuPosition == DanmakuPosition.BELOW || global.danmakuPosition == DanmakuPosition.SURROUND
                else -> false // Row 3 is split nav row (‹ 返回 | 字号 · 速度 ›)
            }
            else -> when (row) { // Page 2: 外观 (字号 / 速度 / 屏蔽 / ‹ 返回)
                0, 1, 2 -> danmakuControlsEnabled
                else -> false
            }
        }
        XrShared.PALETTE_TAB_SUBTITLE -> {
            val subStyleOk = subtitleTracks.isNotEmpty() && selectedSubtitleIndex > 0 &&
                !subtitleLoadFailed && !selectedSubtitleIsUnsupported && !subtitleGlUnavailable
            val slot = subSlot(page, row)
            val lp = slot / 4
            val lr = slot % 4
            if (slot >= SubtitleTabLayout.EXTRA_BASE) {
                slot == SubtitleTabLayout.QUALITY && quality.selectable
            } else if (lp == 0) {
                when (lr) {
                    0 -> subtitleTracks.isNotEmpty() && !subtitleGlUnavailable
                    1 -> audioTracks.size > 1
                    2, 3 -> subStyleOk
                    else -> false
                }
            } else {
                when (lr) {
                    0 -> subStyleOk && !selectedSubtitleIsBitmap
                    1 -> subStyleOk
                    // T4: Restore in-picture subtitle height slider, shown ONLY when 字幕位置=画面内.
                    2 -> subStyleOk && global.subtitlePosition == SubtitlePosition.INSIDE
                    else -> false // Row 3 is "返回" navigation link
                }
            }
        }
        else -> false
        }
    }

    /** Whether the reset button (.rs) should be visible on this row (§6.3 & §6.13 strict rule). */
    fun isRowResetVisible(tab: Int, page: Int, row: Int): Boolean {
        if (isDreamaHost) {
            return when (tab) {
                XrShared.PALETTE_TAB_3D -> when (row) {
                    0 -> strengthDisabledMessage == null && effectiveStrength != DepthStrength.STANDARD
                    1 -> global.depthLayer != DepthLayerLevel.OFF
                    2 -> hostConvergencePct != hostDefaultConvergencePct
                    else -> false
                }
                XrShared.PALETTE_TAB_SCREEN -> if (isHandModePage(page)) {
                    when (row) {
                        SCREEN_HAND_MODE_ROW -> !handModeOn
                        HOST_SCREEN_ROOM_ROW -> hostRoomEnvId != PreferenceConfiguration.VR_ENV_HOME_THEATER
                        else -> false
                    }
                } else if (isPtWindowPage(page)) {
                    row == SCREEN_PT_WIN_TOGGLE_ROW && ptWindowEnabled
                } else if (isMultiScreenPage(page)) {
                    when (row) {
                        SCREEN_MULTI_COUNT_ROW -> hostMultiScreenDisabledMessage == null &&
                            hostMultiScreenDisplayCount > 1
                        SCREEN_MULTI_FPS_ROW -> hostMultiScreenDisabledMessage == null &&
                            hostExtraScreenFps != DreamaHostPaletteStore.DEFAULT_EXTRA_SCREEN_FPS
                        else -> false
                    }
                } else when (row) {
                    0 -> screenSizeDisabledMessage == null && abs(global.screenFovDeg - DEFAULT_FOV_DEG) > SIZE_RESET_TOL_DEG
                    1 -> screenDistDisabledMessage == null && abs(global.screenDistM - DEFAULT_DIST_M) > 0.04f
                    2 -> curvatureDisabledMessage == null && global.screenCurvaturePct != 0
                    3 -> environmentDisabledMessage == null && global.environment != PaletteEnvironment.THEATER
                    else -> false
                }
                XrShared.PALETTE_TAB_DANMAKU -> when (row) { // 画面
                    0 -> hostPictureBrightness != XrShared.PICTURE_BRIGHTNESS_DEFAULT
                    1 -> hostPictureContrast != XrShared.PICTURE_CONTRAST_DEFAULT
                    2 -> hostPictureGamma != XrShared.PICTURE_GAMMA_DEFAULT
                    3 -> hostPictureSaturation != XrShared.PICTURE_SATURATION_DEFAULT
                    else -> false
                }
                XrShared.PALETTE_TAB_SUBTITLE -> false // 串流: no reset buttons on 深度对齐 / 统计信息 / 连接状态 / 断开连接
                else -> false
            }
        }
        return when (tab) {
        XrShared.PALETTE_TAB_3D -> when (row) {
            0 -> strengthDisabledMessage == null && effectiveStrength != global.defaultStrength
            1 -> effectiveSourceFormat != defaultSourceFormat
            2 -> if (immersiveActive) effectiveImmersiveLayout != defaultImmersiveLayout
                else !global.floatAuto || global.floatPct != DanmakuSettings.DEFAULT_FLOAT_PCT
            3 -> if (immersiveActive) global.immersiveOwnPass
                else global.depthLayer != DepthLayerLevel.OFF
            else -> false
        }
        XrShared.PALETTE_TAB_SCREEN -> if (isHandModePage(page)) {
            // Hands are where a new install starts
            row == SCREEN_HAND_MODE_ROW && !handModeOn
        } else if (isPtWindowPage(page)) {
            row == SCREEN_PT_WIN_TOGGLE_ROW && ptWindowEnabled
        } else if (immersiveActive) comfortResetVisible(page, row) else when (row) {
            0 -> screenSizeDisabledMessage == null && abs(global.screenFovDeg - DEFAULT_FOV_DEG) > SIZE_RESET_TOL_DEG
            1 -> screenDistDisabledMessage == null && abs(global.screenDistM - DEFAULT_DIST_M) > 0.04f
            2 -> curvatureDisabledMessage == null && global.screenCurvaturePct != 0
            3 -> environmentDisabledMessage == null && global.environment != PaletteEnvironment.PASSTHROUGH
            else -> false
        }
        XrShared.PALETTE_TAB_DANMAKU -> when {
            danmakuGlUnavailable || danmakuLoadFailed -> false
            page == 0 -> when (row) {
                0 -> danmakuControlsEnabled && global.danmakuPosition != DanmakuPosition.ABOVE
                1 -> danmakuSupported && !global.danmakuOn
                2 -> danmakuControlsEnabled && global.danmakuOpacityPct != DEFAULT_DANMAKU_OPACITY
                else -> false
            }
            page == 1 -> if (!danmakuControlsEnabled) false else when (row) {
                0 -> when (global.danmakuPosition) {
                    DanmakuPosition.CROSS -> abs(global.dmCrossOverhangDeg - DanmakuSettings.DEFAULT_CROSS_OVERHANG_DEG) > 0.2f
                    DanmakuPosition.ABOVE -> abs(global.dmAboveOverhangDeg - DanmakuSettings.DEFAULT_STRIP_OVERHANG_DEG) > 0.2f
                    DanmakuPosition.BELOW -> abs(global.dmBelowOverhangDeg - DanmakuSettings.DEFAULT_STRIP_OVERHANG_DEG) > 0.2f
                    DanmakuPosition.INSIDE, DanmakuPosition.SURROUND -> false
                }
                1 -> when (global.danmakuPosition) {
                    DanmakuPosition.CROSS, DanmakuPosition.INSIDE -> global.danmakuArea != DanmakuArea.HALF
                    DanmakuPosition.ABOVE -> abs(global.dmAboveGapDeg - DanmakuSettings.DEFAULT_STRIP_GAP_DEG) > 0.1f
                    DanmakuPosition.BELOW -> abs(global.dmBelowGapDeg - DanmakuSettings.DEFAULT_STRIP_GAP_DEG) > 0.1f
                    DanmakuPosition.SURROUND -> false
                }
                2 -> when (global.danmakuPosition) {
                    DanmakuPosition.ABOVE, DanmakuPosition.SURROUND -> global.dmAboveRows != DanmakuSettings.DEFAULT_STRIP_ROWS
                    DanmakuPosition.BELOW -> global.dmBelowRows != DanmakuSettings.DEFAULT_STRIP_ROWS
                    else -> false
                }
                else -> false
            }
            else -> if (!danmakuControlsEnabled) false else when (row) {
                0 -> global.danmakuSize != TextSizeTier.MEDIUM
                1 -> global.danmakuSpeed != DanmakuSpeed.NORMAL
                2 -> global.danmakuBlockMask != 0
                else -> false
            }
        }
        XrShared.PALETTE_TAB_SUBTITLE -> {
            val subStyleOk = subtitleTracks.isNotEmpty() && selectedSubtitleIndex > 0 &&
                !subtitleLoadFailed && !selectedSubtitleIsUnsupported && !subtitleGlUnavailable
            val slot = subSlot(page, row)
            val lp = slot / 4
            val lr = slot % 4
            if (slot >= SubtitleTabLayout.EXTRA_BASE) {
                slot == SubtitleTabLayout.QUALITY && quality.resetVisible
            } else if (lp == 0) {
                when (lr) {
                    0 -> subtitleTracks.isNotEmpty() && !subtitleGlUnavailable
                        && (selectedSubtitleTrack?.id ?: SUBTITLE_OFF_ID) != (defaultSubtitleId ?: SUBTITLE_OFF_ID)
                    1 -> audioTracks.size > 1 && selectedAudioTrack?.id != defaultAudioId
                    2 -> subStyleOk && (
                        if (selectedSubtitleIsBitmap) global.subtitleBitmapScalePct != DEFAULT_SUB_BITMAP_SCALE
                        else global.subtitleTextSize != TextSizeTier.MEDIUM
                    )
                    3 -> subStyleOk && global.subtitlePosition != SubtitlePosition.BELOW
                    else -> false
                }
            } else {
                when (lr) {
                    0 -> subStyleOk && !selectedSubtitleIsBitmap &&
                        global.subtitleBackground != SubtitleBackgroundMode.NONE
                    1 -> subStyleOk && video.subtitleOffsetMs != 0L
                    2 -> subStyleOk && global.subtitlePosition == SubtitlePosition.INSIDE &&
                        abs(global.subtitlePosDeg - DEFAULT_SUB_POS_DEG) > 0.05f
                    else -> false
                }
            }
        }
        else -> false
        }
    }

    /** Switches tab directly; leaving Danmaku or Subtitle tab resets its secondary page to 0 (§6.3). */
    fun selectTab(tabIndex: Int): PaletteActionResult {
        val clamped = tabIndex.coerceIn(0, XrShared.PALETTE_TAB_COUNT - 1)
        if (clamped == activeTab) return PaletteActionResult()
        if (activeTab == XrShared.PALETTE_TAB_DANMAKU && clamped != XrShared.PALETTE_TAB_DANMAKU) {
            danmakuPage = 0
        }
        if (activeTab == XrShared.PALETTE_TAB_SUBTITLE && clamped != XrShared.PALETTE_TAB_SUBTITLE) {
            subtitlePage = 0
        }
        if (activeTab == XrShared.PALETTE_TAB_SCREEN && clamped != XrShared.PALETTE_TAB_SCREEN) {
            comfortPage = 0
            screenPage = 0
            hostMultiScreenConfirmRearrange = false
        }
        quality.resetCursor()
        activeTab = clamped
        return PaletteActionResult(
            changed = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
        )
    }

    /** Left-stick X tab switch (clamped at ends, double-pulse limit haptic at ends). */
    fun stepTab(dir: Int): PaletteActionResult {
        if (dir == 0) return PaletteActionResult()
        val next = (activeTab + dir).coerceIn(0, XrShared.PALETTE_TAB_COUNT - 1)
        if (next == activeTab) {
            return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
        }
        return selectTab(next)
    }

    /**
     * Left-stick Y page switch on Danmaku (3 pages: 0 <-> 1 <-> 2), Subtitle (0 <-> 1, or three
     * pages with 清晰度), Screen (0 <-> 1, 「手模式」) or, round the viewer, 舒适 (0 <-> 1 <->
     * 2, 「手模式」).
     */
    fun stepPage(dir: Int): PaletteActionResult {
        if (dir == 0) return PaletteActionResult()
        if (activeTab == XrShared.PALETTE_TAB_SCREEN) {
            if (immersiveActive) {
                val cur = activePage
                val target = (cur + if (dir < 0) 1 else -1).coerceIn(0, COMFORT_PAGE_HAND_MODE)
                if (target == cur) {
                    return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                }
                return setScreenPage(target)
            }
            val pages = ArrayList<Int>(4)
            pages.add(0)
            pages.add(SCREEN_PAGE_HAND_MODE)
            if (canShowPtWindow) pages.add(SCREEN_PAGE_PT_WINDOW)
            if (canShowMultiScreen) pages.add(SCREEN_PAGE_MULTI_SCREEN)
            val idx = pages.indexOf(activePage).let { if (it >= 0) it else 0 }
            val nextIdx = (idx + if (dir < 0) 1 else -1).coerceIn(0, pages.lastIndex)
            if (nextIdx == idx) {
                return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
            }
            return setScreenPage(pages[nextIdx])
        }
        if (isDreamaHost) {
            // Only the 屏幕 tab has a second page (手模式 & 影院房间) in Dreama Host.
            return PaletteActionResult()
        }
        if (activeTab == XrShared.PALETTE_TAB_DANMAKU) {
            if (!danmakuControlsEnabled) {
                return PaletteActionResult()
            }
            val target = (danmakuPage + if (dir < 0) 1 else -1).coerceIn(0, 2)
            if (target == danmakuPage) {
                return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
            }
            danmakuPage = target
            return PaletteActionResult(
                changed = true,
                hapticKind = XrShared.PALETTE_HAPTIC_TICK,
                clickSound = true,
            )
        }
        if (activeTab == XrShared.PALETTE_TAB_SUBTITLE) {
            if (subtitleTracks.isEmpty() || selectedSubtitleIndex <= 0 ||
                subtitleLoadFailed || selectedSubtitleIsUnsupported || subtitleGlUnavailable
            ) {
                return PaletteActionResult()
            }
            val lastPage = SubtitleTabLayout.pageCount(qualityLayout) - 1
            val target = (subtitlePage + if (dir < 0) 1 else -1).coerceIn(0, lastPage)
            if (target == subtitlePage) {
                return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
            }
            setSubtitlePageResettingCursor(target)
            return PaletteActionResult(
                changed = true,
                hapticKind = XrShared.PALETTE_HAPTIC_TICK,
                clickSound = true,
            )
        }
        return PaletteActionResult()
    }

    /** Turns the 屏幕 tab to [page], or round the viewer the 舒适 tab. */
    private fun setScreenPage(page: Int): PaletteActionResult {
        if (immersiveActive) comfortPage = page else screenPage = page
        hostMultiScreenConfirmRearrange = false
        return PaletteActionResult(
            changed = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
        )
    }

    /**
     * Takes how the renderer draws the controllers right now: the 显示 panel can switch the model
     * off and on mid-session, and the settings set the look the session started with.
     */
    fun syncControllerLook(modelOn: Boolean, hands: Boolean) {
        controllerModelOn = modelOn
        controllerHands = hands
    }

    /**
     * 「手模式」 开 draws hands, 关 the controller; either way the model is switched on, so leaving
     * hand mode always shows the controller rather than nothing.
     */
    private fun setHandMode(on: Boolean): PaletteActionResult {
        if (controllerModelOn && controllerHands == on) return PaletteActionResult()
        controllerModelOn = true
        controllerHands = on
        return PaletteActionResult(
            changed = true,
            handModeChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
        )
    }

    /** Toggles the passthrough keyboard window. First enable with no region starts placement + toast. */
    fun setPassthroughWindowEnabled(on: Boolean): PaletteActionResult {
        if (!canShowPtWindow) return PaletteActionResult()
        if (ptWindowEnabled == on && (!on || ptWindowHasRegion || ptWindowEditing)) {
            return PaletteActionResult()
        }
        ptWindowEnabled = on
        if (on) {
            if (!ptWindowHasRegion) {
                ptWindowEditing = true
                return PaletteActionResult(
                    changed = true,
                    ptWindowToggleChanged = true,
                    ptWindowEditCommand = XrShared.PT_WIN_EDIT_CMD_BEGIN,
                    toastMessage = strings.ptWindowFirstToast,
                    hapticKind = XrShared.PALETTE_HAPTIC_CLICK,
                    clickSound = true,
                )
            }
            return PaletteActionResult(
                changed = true,
                ptWindowToggleChanged = true,
                hapticKind = XrShared.PALETTE_HAPTIC_TICK,
                clickSound = true,
            )
        }
        val wasEditing = ptWindowEditing
        ptWindowEditing = false
        return PaletteActionResult(
            changed = true,
            ptWindowToggleChanged = true,
            ptWindowEditCommand = if (wasEditing) XrShared.PT_WIN_EDIT_CMD_COMMIT else XrShared.PT_WIN_EDIT_CMD_NONE,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
        )
    }

    /** Clicks the 「重新划定」 / 「划定区域」 / 「完成划定」 action button on the passthrough window page. */
    fun triggerPassthroughWindowEditAction(): PaletteActionResult {
        if (!canShowPtWindow) return PaletteActionResult()
        if (ptWindowEditing) {
            ptWindowEditing = false
            return PaletteActionResult(
                changed = true,
                ptWindowEditCommand = XrShared.PT_WIN_EDIT_CMD_COMMIT,
                hapticKind = XrShared.PALETTE_HAPTIC_CLICK,
                clickSound = true,
            )
        }
        val toggled = !ptWindowEnabled
        ptWindowEnabled = true
        ptWindowEditing = true
        return PaletteActionResult(
            changed = true,
            ptWindowToggleChanged = toggled,
            ptWindowEditCommand = XrShared.PT_WIN_EDIT_CMD_BEGIN,
            toastMessage = if (!ptWindowHasRegion) strings.ptWindowFirstToast else strings.ptWindowEditToast,
            hapticKind = XrShared.PALETTE_HAPTIC_CLICK,
            clickSound = true,
        )
    }

    /** Toggles danmaku globally via Y button or TransportBar 「弹」 button. */
    fun toggleDanmakuQuick(): PaletteActionResult {
        if (!danmakuSupported) {
            return PaletteActionResult(
                toastMessage = strings.toastNoDanmaku,
                hapticKind = XrShared.PALETTE_HAPTIC_LIMIT,
            )
        }
        if (danmakuGlUnavailable) {
            return PaletteActionResult(
                toastMessage = strings.toastDanmakuUnavailable,
                hapticKind = XrShared.PALETTE_HAPTIC_LIMIT,
            )
        }
        val next = !global.danmakuOn
        global = global.copy(danmakuOn = next)
        if (!next) {
            danmakuPage = 0
        }
        return PaletteActionResult(
            changed = true,
            danmakuChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            toastMessage = when {
                next && immersiveActive -> immersiveStrings.toastDanmakuHidden
                next -> strings.toastDanmakuOn
                else -> strings.toastDanmakuOff
            },
            saveGlobalSettings = true,
        )
    }

    /** Maps a 1024x768 pixel point to a semantic [PaletteHover] matching [PaletteRenderer]. */
    fun hitTest(px: Float, py: Float): PaletteHover {
        if (px < 0f || py < 0f || px > XrShared.PALETTE_TEX_W || py > XrShared.PALETTE_TEX_H) {
            return PaletteHover.None
        }
        // Tabs
        if (py in XrShared.PALETTE_TAB_Y.toFloat()..(XrShared.PALETTE_TAB_Y + XrShared.PALETTE_TAB_H).toFloat()) {
            for (t in 0 until XrShared.PALETTE_TAB_COUNT) {
                val tx = TAB_X[t]
                val tw = TAB_W[t]
                if (px >= tx && px <= tx + tw) return PaletteHover.Tab(t)
            }
            if (px >= XrShared.PALETTE_PIN_X && px <= XrShared.PALETTE_PIN_X + XrShared.PALETTE_PIN_SIZE) {
                return PaletteHover.Pin
            }
            return PaletteHover.None
        }
        // Subtitle Tab Page 0 footer ("更多：背景 · 偏移 · 深度 ›") at y = 714..764
        if (canShowSubtitleMoreFooter && py >= SUB_MORE_FOOTER_Y0 && py <= SUB_MORE_FOOTER_Y1 &&
            px >= XrShared.PALETTE_ROW_X && px <= XrShared.PALETTE_ROW_X + XrShared.PALETTE_ROW_W
        ) {
            return PaletteHover.SubtitleMoreFooter
        }
        // T6: Android 11+ local sidecar All Files Access action button at y = 714..764 (ONLY when declared)
        if (canClickStoragePermAction && py >= SUB_MORE_FOOTER_Y0 && py <= SUB_MORE_FOOTER_Y1 &&
            px >= STORAGE_PERM_BTN_X0 && px <= STORAGE_PERM_BTN_X1
        ) {
            return PaletteHover.StoragePermAction
        }
        // 屏幕 tab page 0: 「多屏 ›」 (Dreama Host), 「透视键盘区 ›」 (ALPHA_BLEND), and 「手模式 ›」 links
        if (activeTab == XrShared.PALETTE_TAB_SCREEN && activePage == 0 &&
            py >= SUB_MORE_FOOTER_Y0 && py <= SUB_MORE_FOOTER_Y1
        ) {
            if (px >= SCREEN_MORE_BTN_X0 && px <= SCREEN_MORE_BTN_X1) {
                return PaletteHover.ScreenMoreFooter
            }
            if (canShowPtWindow && px >= SCREEN_PT_WIN_BTN_X0 && px <= SCREEN_PT_WIN_BTN_X1) {
                return PaletteHover.ScreenPtWinFooter
            }
            if (canShowMultiScreen && px >= screenMultiBtnX0() && px <= screenMultiBtnX1()) {
                return PaletteHover.ScreenMultiScreenFooter
            }
        }
        // Rows 0..3
        val rx = XrShared.PALETTE_ROW_X.toFloat()
        val rw = XrShared.PALETTE_ROW_W.toFloat()
        if (px < rx || px > rx + rw) return PaletteHover.None
        val relY = py - XrShared.PALETTE_ROW_Y0
        if (relY < 0f) return PaletteHover.None
        val row = (relY / XrShared.PALETTE_ROW_H).toInt()
        if (row !in 0 until XrShared.PALETTE_MAX_ROWS) return PaletteHover.None

        val page = activePage
        val localX = px - rx
        val resetVisible = isRowResetVisible(activeTab, page, row)
        if (resetVisible && localX >= XrShared.PALETTE_RESET_OFFSET_X
            && localX <= XrShared.PALETTE_RESET_OFFSET_X + XrShared.PALETTE_RESET_SIZE
        ) {
            return PaletteHover.Row(index = row, onReset = true)
        }

        // Dreama Host Tab 3 Row 3: full-width 「断开连接」 action pill
        if (isDreamaHost && activeTab == XrShared.PALETTE_TAB_SUBTITLE && row == HOST_DISCONNECT_ROW) {
            return PaletteHover.Row(index = row)
        }

        // Danmaku load-failed Retry button on Row 0 (never active when GPU init itself failed)
        if (!isDreamaHost && activeTab == XrShared.PALETTE_TAB_DANMAKU && danmakuSupported
            && !danmakuGlUnavailable && danmakuLoadFailed && row == 0
        ) {
            val onRetry = localX >= RETRY_BTN_LOCAL_X && localX <= RETRY_BTN_LOCAL_X + RETRY_BTN_W
            return PaletteHover.Row(index = row, onRetry = onRetry)
        }

        // External subtitle load-failed Retry button on Tab 3 Page 0 Row 2 (Row 3 in the plugin layout)
        if (!isDreamaHost && isSubtitleFailedRow(row)) {
            val onRetry = localX >= RETRY_BTN_LOCAL_X && localX <= RETRY_BTN_LOCAL_X + RETRY_BTN_W
            return PaletteHover.Row(index = row, onRetry = onRetry)
        }

        // Special nav rows (More / Split Back+Look / Back)
        if (!isDreamaHost && activeTab == XrShared.PALETTE_TAB_DANMAKU && !danmakuGlUnavailable && !danmakuLoadFailed && row == 3) {
            val side = if (danmakuPage == 1) {
                if (localX < rw * 0.5f) -1 else 1
            } else 0
            return PaletteHover.Row(index = row, splitSide = side)
        }
        if (isScreenBackRow(row)) {
            return PaletteHover.Row(index = row)
        }
        if (onMultiScreenPage && row == SCREEN_MULTI_REARRANGE_ROW && hostMultiScreenCanRearrange) {
            val side = if (hostMultiScreenConfirmRearrange) {
                if (localX < rw * 0.5f) -1 else 1
            } else {
                0
            }
            return PaletteHover.Row(index = row, splitSide = side)
        }
        if (!isDreamaHost && activeTab == XrShared.PALETTE_TAB_SUBTITLE) {
            when (subSlot(subtitlePage, row)) {
                SubtitleTabLayout.LEGACY_BACK, SubtitleTabLayout.NAV_BACK, SubtitleTabLayout.NAV_MORE ->
                    return PaletteHover.Row(index = row)
                SubtitleTabLayout.NAV_SPLIT ->
                    return PaletteHover.Row(index = row, splitSide = if (localX < rw * 0.5f) -1 else 1)
            }
        }

        if (!isRowAdjustable(activeTab, page, row)) {
            return PaletteHover.Row(index = row)
        }

        return when (rowKind(activeTab, page, row)) {
            RowControlKind.CHIPS -> {
                val count = chipCount(activeTab, page, row)
                val chipIdx = hitChipIndex(localX, count)
                PaletteHover.Row(index = row, chipIndex = chipIdx)
            }
            RowControlKind.SLIDER -> {
                val onSlider = localX >= XrShared.PALETTE_SLIDER_OFFSET_X - 12f
                    && localX <= XrShared.PALETTE_SLIDER_OFFSET_X + XrShared.PALETTE_SLIDER_W + 12f
                PaletteHover.Row(index = row, onSlider = onSlider)
            }
            RowControlKind.FLOAT_SLIDER -> {
                val onAuto = localX >= XrShared.PALETTE_CTRL_OFFSET_X
                    && localX <= XrShared.PALETTE_CTRL_OFFSET_X + XrShared.PALETTE_CHIP_W
                val onSlider = localX >= XrShared.PALETTE_FLOAT_SLIDER_OFFSET_X - 12f
                    && localX <= XrShared.PALETTE_FLOAT_SLIDER_OFFSET_X + XrShared.PALETTE_FLOAT_SLIDER_W + 12f
                PaletteHover.Row(index = row, onFloatAutoChip = onAuto, onSlider = onSlider)
            }
            RowControlKind.STEPPER -> {
                val ctrlL = XrShared.PALETTE_CTRL_OFFSET_X.toFloat()
                val ctrlR = ctrlL + XrShared.PALETTE_CTRL_W
                val dir = when {
                    localX in ctrlL..(ctrlL + STEPPER_BTN_W) -> -1
                    localX in (ctrlR - STEPPER_BTN_W)..ctrlR -> 1
                    else -> 0
                }
                PaletteHover.Row(index = row, stepperDir = dir)
            }
            RowControlKind.NONE -> PaletteHover.Row(index = row)
        }
    }

    /** Updates hover state and handles one frame of pointer/stick/button palette input. */
    fun processFrameInput(
        open: Boolean,
        pinned: Boolean,
        handTrackingMode: Boolean,
        dimFallback: Boolean,
        hoverX: Float,
        hoverY: Float,
        clickState: Int,
        rowStep: Int,
        rowReset: Boolean,
        tabStep: Int,
        pageStep: Int,
    ): PaletteActionResult {
        syncNativeVisualState(open, pinned, handTrackingMode, dimFallback)
        if (!open) {
            hover = PaletteHover.None
            quality.resetCursor()
            dmWidthCapLimitLatched = false
            screenDistEndLimitLatched = false
            sizeSliderDragActive = false
            sliderDragRow = -1
            return PaletteActionResult()
        }
        if (clickState != 2) {
            dmWidthCapLimitLatched = false
            screenDistEndLimitLatched = false
        }
        if (clickState == 0) {
            sizeSliderDragActive = false
            sliderDragRow = -1
        }

        hover = hitTest(hoverX, hoverY)
        var acc = PaletteActionResult()

        if (tabStep != 0) {
            acc = merge(acc, stepTab(tabStep))
        }
        if (pageStep != 0) {
            acc = merge(acc, stepPage(pageStep))
        }

        val curHover = hover
        if (clickState == 1) {
            // Taken before the click, which may change the page under it
            val pressedTrack = curHover is PaletteHover.Row && curHover.onSlider
            sliderDragTab = activeTab
            sliderDragPage = activePage
            sliderDragRow = if (pressedTrack) curHover.index else -1
            acc = merge(acc, handleClick(curHover, hoverX))
        } else if (clickState == 2 && curHover is PaletteHover.Row && isSliderDragOf(curHover.index)) {
            // Continuous slider drag while controller trigger is held, on the track it went down on
            acc = merge(acc, handleSliderDrag(curHover.index, hoverX))
        }

        val curPage = activePage
        if (rowStep != 0 && curHover is PaletteHover.Row && isRowAdjustable(activeTab, curPage, curHover.index)) {
            acc = merge(acc, stepRow(curHover.index, rowStep))
        }
        if (rowReset && curHover is PaletteHover.Row && isRowResetVisible(activeTab, curPage, curHover.index)) {
            acc = merge(acc, resetRow(curHover.index))
        }

        return acc
    }

    private fun isSliderDragOf(row: Int): Boolean =
        sliderDragRow >= 0 && row == sliderDragRow && activeTab == sliderDragTab && activePage == sliderDragPage

    private fun handleClick(target: PaletteHover, px: Float): PaletteActionResult = when (target) {
        is PaletteHover.Tab -> selectTab(target.index)
        PaletteHover.SubtitleMoreFooter -> {
            if (canShowSubtitleMoreFooter) {
                setSubtitlePageResettingCursor(1)
                PaletteActionResult(
                    changed = true,
                    hapticKind = XrShared.PALETTE_HAPTIC_TICK,
                    clickSound = true,
                )
            } else {
                PaletteActionResult()
            }
        }
        PaletteHover.StoragePermAction -> {
            if (canClickStoragePermAction) {
                PaletteActionResult(
                    changed = true,
                    openAllFilesSettingsRequested = true,
                    hapticKind = XrShared.PALETTE_HAPTIC_TICK,
                    clickSound = true,
                )
            } else {
                PaletteActionResult()
            }
        }
        PaletteHover.ScreenMoreFooter -> {
            if (activeTab == XrShared.PALETTE_TAB_SCREEN && activePage == 0) {
                setScreenPage(if (immersiveActive) COMFORT_PAGE_HAND_MODE else SCREEN_PAGE_HAND_MODE)
            } else {
                PaletteActionResult()
            }
        }
        PaletteHover.ScreenPtWinFooter -> {
            if (activeTab == XrShared.PALETTE_TAB_SCREEN && activePage == 0 && canShowPtWindow) {
                setScreenPage(SCREEN_PAGE_PT_WINDOW)
            } else {
                PaletteActionResult()
            }
        }
        PaletteHover.ScreenMultiScreenFooter -> {
            if (activeTab == XrShared.PALETTE_TAB_SCREEN && activePage == 0 && canShowMultiScreen) {
                setScreenPage(SCREEN_PAGE_MULTI_SCREEN)
            } else {
                PaletteActionResult()
            }
        }
        is PaletteHover.Row -> {
            val row = target.index
            val page = activePage
            if (target.onReset) {
                resetRow(row)
            } else if (isDreamaHost && activeTab == XrShared.PALETTE_TAB_SUBTITLE && row == HOST_DISCONNECT_ROW) {
                PaletteActionResult(
                    changed = true,
                    disconnectRequested = true,
                    hapticKind = XrShared.PALETTE_HAPTIC_CLICK,
                    clickSound = true,
                )
            } else if (target.onRetry) {
                if (activeTab == XrShared.PALETTE_TAB_SUBTITLE) {
                    subtitleLoadFailed = false
                    PaletteActionResult(
                        changed = true,
                        subtitleRetryRequested = true,
                        hapticKind = XrShared.PALETTE_HAPTIC_TICK,
                        clickSound = true,
                    )
                } else {
                    danmakuLoadFailed = false
                    PaletteActionResult(
                        changed = true,
                        danmakuRetryRequested = true,
                        hapticKind = XrShared.PALETTE_HAPTIC_TICK,
                        clickSound = true,
                    )
                }
            } else if (!isDreamaHost && activeTab == XrShared.PALETTE_TAB_DANMAKU && danmakuControlsEnabled && row == 3) {
                danmakuPage = when (danmakuPage) {
                    0 -> 1
                    1 -> if (target.splitSide > 0) 2 else 0
                    else -> 1
                }
                PaletteActionResult(
                    changed = true,
                    hapticKind = XrShared.PALETTE_HAPTIC_TICK,
                    clickSound = true,
                )
            } else if (isScreenBackRow(row)) {
                setScreenPage(0)
            } else if (onPtWindowPage && row == SCREEN_PT_WIN_ACTION_ROW) {
                triggerPassthroughWindowEditAction()
            } else if (onMultiScreenPage && row == SCREEN_MULTI_REARRANGE_ROW) {
                triggerHostMultiScreenRearrange(target.splitSide)
            } else if (!isDreamaHost && subtitleNavTarget(row, target.splitSide) >= 0) {
                setSubtitlePageResettingCursor(subtitleNavTarget(row, target.splitSide))
                PaletteActionResult(
                    changed = true,
                    hapticKind = XrShared.PALETTE_HAPTIC_TICK,
                    clickSound = true,
                )
            } else if (activeTab == XrShared.PALETTE_TAB_SCREEN && immersiveActive && !onHandModePage &&
                row == ImmersiveComfortRow.NAV_ROW
            ) {
                // 舒适: 更多 on the first page, 返回 on the second
                setScreenPage(if (comfortPage == 0) 1 else 0)
            } else if (!isRowAdjustable(activeTab, page, row)) {
                PaletteActionResult()
            } else {
                when (rowKind(activeTab, page, row)) {
                    RowControlKind.CHIPS -> {
                        if (target.chipIndex >= 0) selectChip(row, target.chipIndex)
                        else PaletteActionResult()
                    }
                    RowControlKind.FLOAT_SLIDER -> {
                        if (target.onFloatAutoChip) {
                            if (activeTab == XrShared.PALETTE_TAB_SCREEN) toggleScreenGiant() else toggleFloatAuto()
                        }
                        else if (target.onSlider) handleSliderDrag(row, px)
                        else PaletteActionResult()
                    }
                    RowControlKind.SLIDER -> {
                        if (target.onSlider) handleSliderDrag(row, px)
                        else PaletteActionResult()
                    }
                    RowControlKind.STEPPER -> {
                        val dir = if (target.stepperDir != 0) target.stepperDir else 1
                        stepRow(row, dir)
                    }
                    RowControlKind.NONE -> PaletteActionResult()
                }
            }
        }
        else -> PaletteActionResult()
    }

    fun selectChip(row: Int, chipIdx: Int): PaletteActionResult {
        if (!isRowAdjustable(activeTab, activePage, row)) return PaletteActionResult()
        if (isDreamaHost) {
            return when (activeTab) {
                XrShared.PALETTE_TAB_3D -> when (row) {
                    0 -> setStrength(DepthStrength.entries.getOrElse(chipIdx) { DepthStrength.STANDARD })
                    1 -> setDepthLayer(DepthLayerLevel.fromOrdinal(chipIdx))
                    else -> PaletteActionResult()
                }
                XrShared.PALETTE_TAB_SCREEN -> if (onHandModePage) {
                    when (row) {
                        SCREEN_HAND_MODE_ROW -> setHandMode(chipIdx == 0)
                        HOST_SCREEN_ROOM_ROW -> setHostRoomEnvId(DreamaHostPaletteStore.roomEnvIdForIndex(chipIdx))
                        else -> PaletteActionResult()
                    }
                } else if (onPtWindowPage) {
                    if (row == SCREEN_PT_WIN_TOGGLE_ROW) setPassthroughWindowEnabled(chipIdx == 0)
                    else PaletteActionResult()
                } else if (onMultiScreenPage) {
                    if (row == SCREEN_MULTI_FPS_ROW) {
                        setHostExtraScreenFps(
                            if (chipIdx == 1) DreamaHostPaletteStore.EXTRA_SCREEN_FPS_HIGH
                            else DreamaHostPaletteStore.DEFAULT_EXTRA_SCREEN_FPS,
                        )
                    } else PaletteActionResult()
                } else if (row == 3) {
                    setEnvironment(PaletteEnvironment.fromOrdinal(chipIdx))
                } else {
                    PaletteActionResult()
                }
                XrShared.PALETTE_TAB_SUBTITLE -> when (row) { // 串流
                    0 -> setHostDepthAlign(if (chipIdx == 0) DreamaDepthAlign.EXACT else DreamaDepthAlign.LOW_LATENCY)
                    1 -> setHostStatsOverlay(chipIdx == 0)
                    else -> PaletteActionResult()
                }
                else -> PaletteActionResult()
            }
        }
        return when (activeTab) {
            XrShared.PALETTE_TAB_3D -> when (row) {
                0 -> setStrength(DepthStrength.entries.getOrElse(chipIdx) { DepthStrength.STANDARD })
                1 -> setSourceFormat(StereoSourceFormat.entries.getOrElse(chipIdx) { StereoSourceFormat.AUTO })
                2 -> if (immersiveActive) {
                    setImmersiveLayout(ImmersiveLayout.entries.getOrElse(chipIdx) { ImmersiveLayout.MONO })
                } else {
                    PaletteActionResult()
                }
                3 -> if (immersiveActive) {
                    setImmersiveOwnPass(chipIdx == 1)
                } else {
                    setDepthLayer(DepthLayerLevel.fromOrdinal(chipIdx))
                }
                else -> PaletteActionResult()
            }
            XrShared.PALETTE_TAB_SCREEN -> if (onHandModePage) {
                // [开] then [关]
                if (row == SCREEN_HAND_MODE_ROW) setHandMode(chipIdx == 0) else PaletteActionResult()
            } else if (onPtWindowPage) {
                if (row == SCREEN_PT_WIN_TOGGLE_ROW) setPassthroughWindowEnabled(chipIdx == 0)
                else PaletteActionResult()
            } else if (row == 3) {
                setEnvironment(PaletteEnvironment.fromOrdinal(chipIdx))
            } else {
                PaletteActionResult()
            }
            XrShared.PALETTE_TAB_DANMAKU -> when (danmakuPage) {
                0 -> when (row) {
                    0 -> setDanmakuPosition(danmakuPositionFromChipIndex(chipIdx))
                    1 -> setDanmakuOn(chipIdx == 0)
                    else -> PaletteActionResult()
                }
                1 -> when (row) {
                    1 -> if (global.danmakuPosition == DanmakuPosition.CROSS || global.danmakuPosition == DanmakuPosition.INSIDE) {
                        setDanmakuArea(DanmakuArea.fromOrdinal(chipIdx))
                    } else PaletteActionResult()
                    else -> PaletteActionResult()
                }
                else -> when (row) {
                    0 -> setDanmakuSize(TextSizeTier.fromOrdinal(chipIdx))
                    1 -> setDanmakuSpeed(DanmakuSpeed.fromOrdinal(chipIdx))
                    2 -> toggleDanmakuBlock(chipIdx)
                    else -> PaletteActionResult()
                }
            }
            XrShared.PALETTE_TAB_SUBTITLE -> if (subSlot(subtitlePage, row) >= SubtitleTabLayout.EXTRA_BASE) {
                PaletteActionResult()
            } else if (subSlot(subtitlePage, row) / 4 == 0) {
                when (subSlot(subtitlePage, row) % 4) {
                    2 -> if (!selectedSubtitleIsBitmap) {
                        setSubtitleTextSize(TextSizeTier.fromOrdinal(chipIdx))
                    } else {
                        PaletteActionResult()
                    }
                    3 -> setSubtitlePosition(SubtitlePosition.fromOrdinal(chipIdx))
                    else -> PaletteActionResult()
                }
            } else {
                if (subSlot(subtitlePage, row) % 4 == 0 && !selectedSubtitleIsBitmap) {
                    setSubtitleBackground(SubtitleBackgroundMode.fromOrdinal(chipIdx))
                } else {
                    PaletteActionResult()
                }
            }
            else -> PaletteActionResult()
        }
    }

    /** Steps a row value by `steps` discrete increments (right stick X or 8 mm hand-tracking drag). */
    fun stepRow(row: Int, steps: Int): PaletteActionResult {
        if (steps == 0 || !isRowAdjustable(activeTab, activePage, row)) return PaletteActionResult()
        if (isDreamaHost) {
            return when (activeTab) {
                XrShared.PALETTE_TAB_3D -> when (row) {
                    0 -> {
                        val cur = effectiveStrength.ordinal
                        val next = (cur + steps).coerceIn(0, DepthStrength.entries.lastIndex)
                        if (next == cur) PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                        else setStrength(DepthStrength.entries[next])
                    }
                    1 -> {
                        val cur = global.depthLayer.ordinal
                        val next = (cur + steps).coerceIn(0, DepthLayerLevel.entries.lastIndex)
                        if (next == cur) PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                        else setDepthLayer(DepthLayerLevel.entries[next])
                    }
                    2 -> stepHostConvergence(steps)
                    else -> PaletteActionResult()
                }
                XrShared.PALETTE_TAB_SCREEN -> if (onHandModePage) {
                    when (row) {
                        SCREEN_HAND_MODE_ROW -> {
                            val wantOn = steps < 0
                            val res = setHandMode(wantOn)
                            if (res.changed) res else PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                        }
                        HOST_SCREEN_ROOM_ROW -> {
                            val cur = DreamaHostPaletteStore.roomIndexForEnvId(hostRoomEnvId)
                            val next = (cur + steps).coerceIn(0, DreamaHostPaletteStore.ROOM_ENV_IDS.lastIndex)
                            if (next == cur && global.environment == PaletteEnvironment.THEATER) {
                                PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                            } else {
                                setHostRoomEnvId(DreamaHostPaletteStore.roomEnvIdForIndex(next))
                            }
                        }
                        else -> PaletteActionResult()
                    }
                } else if (onPtWindowPage) {
                    if (row == SCREEN_PT_WIN_TOGGLE_ROW) {
                        val wantOn = steps < 0
                        val res = setPassthroughWindowEnabled(wantOn)
                        if (res.changed) res else PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                    } else PaletteActionResult()
                } else if (onMultiScreenPage) {
                    when (row) {
                        SCREEN_MULTI_COUNT_ROW -> stepHostMultiScreenCount(steps)
                        SCREEN_MULTI_FPS_ROW -> {
                            val want60 = steps > 0
                            val targetFps = if (want60) DreamaHostPaletteStore.EXTRA_SCREEN_FPS_HIGH
                                else DreamaHostPaletteStore.DEFAULT_EXTRA_SCREEN_FPS
                            if (targetFps == hostExtraScreenFps) {
                                PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                            } else {
                                setHostExtraScreenFps(targetFps)
                            }
                        }
                        else -> PaletteActionResult()
                    }
                } else when (row) {
                    0 -> stepScreenFov(steps)
                    1 -> stepScreenDist(steps)
                    2 -> stepScreenCurvature(steps)
                    3 -> {
                        val cur = global.environment.ordinal
                        val next = (cur + steps).coerceIn(0, PaletteEnvironment.entries.lastIndex)
                        if (next == cur) PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                        else setEnvironment(PaletteEnvironment.entries[next])
                    }
                    else -> PaletteActionResult()
                }
                XrShared.PALETTE_TAB_DANMAKU -> stepHostPicture(row, steps) // 舒适
                XrShared.PALETTE_TAB_SUBTITLE -> when (row) { // 串流
                    0 -> {
                        val wantExact = steps < 0
                        val target = if (wantExact) DreamaDepthAlign.EXACT else DreamaDepthAlign.LOW_LATENCY
                        if (target == hostDepthAlign) PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                        else setHostDepthAlign(target)
                    }
                    1 -> {
                        val wantOn = steps < 0
                        if (wantOn == hostStatsOverlay) PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                        else setHostStatsOverlay(wantOn)
                    }
                    else -> PaletteActionResult()
                }
                else -> PaletteActionResult()
            }
        }
        return when (activeTab) {
            XrShared.PALETTE_TAB_3D -> when (row) {
                0 -> {
                    val cur = effectiveStrength.ordinal
                    val next = (cur + steps).coerceIn(0, DepthStrength.entries.lastIndex)
                    if (next == cur) PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                    else setStrength(DepthStrength.entries[next])
                }
                1 -> {
                    val cur = effectiveSourceFormat.ordinal
                    val next = (cur + steps).coerceIn(0, StereoSourceFormat.entries.lastIndex)
                    if (next == cur) PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                    else setSourceFormat(StereoSourceFormat.entries[next])
                }
                2 -> if (immersiveActive) {
                    val cur = effectiveImmersiveLayout.ordinal
                    val next = (cur + steps).coerceIn(0, ImmersiveLayout.entries.lastIndex)
                    if (next == cur) PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                    else setImmersiveLayout(ImmersiveLayout.entries[next])
                } else {
                    stepFloatSlider(steps)
                }
                3 -> if (immersiveActive) {
                    // 标准 on the left, 兼容 on the right
                    val want = steps > 0
                    if (want == global.immersiveOwnPass) PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                    else setImmersiveOwnPass(want)
                } else {
                    val cur = global.depthLayer.ordinal
                    val next = (cur + steps).coerceIn(0, DepthLayerLevel.entries.lastIndex)
                    if (next == cur) PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                    else setDepthLayer(DepthLayerLevel.entries[next])
                }
                else -> PaletteActionResult()
            }
            XrShared.PALETTE_TAB_SCREEN -> if (onHandModePage) {
                if (row == SCREEN_HAND_MODE_ROW) {
                    val wantOn = steps < 0 // Left chip is 开 (0), right chip is 关 (1)
                    val res = setHandMode(wantOn)
                    if (res.changed) res else PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                } else {
                    PaletteActionResult()
                }
            } else if (onPtWindowPage) {
                if (row == SCREEN_PT_WIN_TOGGLE_ROW) {
                    val wantOn = steps < 0
                    val res = setPassthroughWindowEnabled(wantOn)
                    if (res.changed) res else PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                } else {
                    PaletteActionResult()
                }
            } else if (immersiveActive) stepComfort(activePage, row, steps) else when (row) {
                0 -> stepScreenFov(steps)
                1 -> stepScreenDist(steps)
                2 -> stepScreenCurvature(steps)
                3 -> {
                    val cur = global.environment.ordinal
                    val next = (cur + steps).coerceIn(0, PaletteEnvironment.entries.lastIndex)
                    if (next == cur) PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                    else setEnvironment(PaletteEnvironment.entries[next])
                }
                else -> PaletteActionResult()
            }
            XrShared.PALETTE_TAB_DANMAKU -> when (danmakuPage) {
                0 -> when (row) {
                    0 -> {
                        val cur = danmakuPositionToChipIndex(global.danmakuPosition)
                        val next = (cur + steps).coerceIn(0, DANMAKU_POS_CHIP_ORDER.lastIndex)
                        if (next == cur) PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                        else setDanmakuPosition(DANMAKU_POS_CHIP_ORDER[next])
                    }
                    1 -> {
                        val wantOn = steps < 0 // Left chip is 开 (0), Right chip is 关 (1)
                        if (wantOn == global.danmakuOn) PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                        else setDanmakuOn(wantOn)
                    }
                    2 -> stepDanmakuOpacity(steps)
                    else -> PaletteActionResult()
                }
                1 -> when (row) {
                    0 -> stepDanmakuWidth(steps)
                    1 -> if (global.danmakuPosition == DanmakuPosition.CROSS || global.danmakuPosition == DanmakuPosition.INSIDE) {
                        val cur = global.danmakuArea.ordinal
                        val next = (cur + steps).coerceIn(0, DanmakuArea.entries.lastIndex)
                        if (next == cur) PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                        else setDanmakuArea(DanmakuArea.entries[next])
                    } else {
                        stepDanmakuGap(steps)
                    }
                    2 -> stepDanmakuRows(steps)
                    else -> PaletteActionResult()
                }
                else -> when (row) {
                    0 -> {
                        val cur = global.danmakuSize.ordinal
                        val next = (cur + steps).coerceIn(0, TextSizeTier.entries.lastIndex)
                        if (next == cur) PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                        else setDanmakuSize(TextSizeTier.entries[next])
                    }
                    1 -> {
                        val cur = global.danmakuSpeed.ordinal
                        val next = (cur + steps).coerceIn(0, DanmakuSpeed.entries.lastIndex)
                        if (next == cur) PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                        else setDanmakuSpeed(DanmakuSpeed.entries[next])
                    }
                    else -> PaletteActionResult() // Multi-select block chips are toggled via click
                }
            }
            XrShared.PALETTE_TAB_SUBTITLE -> if (subSlot(subtitlePage, row) >= SubtitleTabLayout.EXTRA_BASE) {
                if (subSlot(subtitlePage, row) == SubtitleTabLayout.QUALITY) stepQuality(steps) else PaletteActionResult()
            } else if (subSlot(subtitlePage, row) / 4 == 0) {
                when (subSlot(subtitlePage, row) % 4) {
                    0 -> stepSubtitleTrack(steps)
                    1 -> stepAudioTrack(steps)
                    2 -> if (selectedSubtitleIsBitmap) stepSubtitleBitmapScale(steps) else {
                        val cur = global.subtitleTextSize.ordinal
                        val next = (cur + steps).coerceIn(0, TextSizeTier.entries.lastIndex)
                        if (next == cur) PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                        else setSubtitleTextSize(TextSizeTier.entries[next])
                    }
                    3 -> {
                        val cur = global.subtitlePosition.ordinal
                        val next = (cur + steps).coerceIn(0, SubtitlePosition.entries.lastIndex)
                        if (next == cur) PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                        else setSubtitlePosition(SubtitlePosition.entries[next])
                    }
                    else -> PaletteActionResult()
                }
            } else {
                when (subSlot(subtitlePage, row) % 4) {
                    0 -> if (!selectedSubtitleIsBitmap) {
                        val cur = global.subtitleBackground.ordinal
                        val next = (cur + steps).coerceIn(0, SubtitleBackgroundMode.entries.lastIndex)
                        if (next == cur) PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                        else setSubtitleBackground(SubtitleBackgroundMode.entries[next])
                    } else PaletteActionResult()
                    1 -> stepSubtitleOffset(steps)
                    2 -> if (global.subtitlePosition == SubtitlePosition.INSIDE) {
                        stepSubtitlePos(steps)
                    } else PaletteActionResult()
                    else -> PaletteActionResult()
                }
            }
            else -> PaletteActionResult()
        }
    }

    /** Handles direct pointer drag along a slider track (normalized 0..1 from texture X). */
    fun handleSliderDrag(row: Int, px: Float): PaletteActionResult {
        if (!isRowAdjustable(activeTab, activePage, row)) return PaletteActionResult()
        val localX = px - XrShared.PALETTE_ROW_X
        if (isDreamaHost) {
            return when (activeTab) {
                XrShared.PALETTE_TAB_3D -> if (row == 2) {
                    val frac = sliderFrac(localX)
                    val pct = (10 + (frac * 40f).roundToInt() * 2).coerceIn(10, 90)
                    setHostConvergence(pct)
                } else PaletteActionResult()
                XrShared.PALETTE_TAB_DANMAKU -> setHostPictureNormalized(row, sliderFrac(localX))
                XrShared.PALETTE_TAB_SCREEN -> if (onHandModePage || onPtWindowPage || onMultiScreenPage) PaletteActionResult() else {
                    val frac = if (row == 1) floatSliderFrac(localX) else sliderFrac(localX)
                    when (row) {
                        0 -> dragScreenSize(frac)
                        1 -> {
                            val raw = ScreenReadout.DIST_MIN_M * (ScreenReadout.DIST_MAX_M / ScreenReadout.DIST_MIN_M).toDouble().pow(frac.toDouble()).toFloat()
                            val snapped = snapDistDetent(raw)
                            setScreenDist(snapped, hitDetent = isDistDetent(snapped), fromDrag = true)
                        }
                        2 -> {
                            val pct = ScreenReadout.quantizeCurvature((frac * 100f).roundToInt())
                            setScreenCurvature(pct)
                        }
                        else -> PaletteActionResult()
                    }
                }
                else -> PaletteActionResult()
            }
        }
        return when (activeTab) {
            XrShared.PALETTE_TAB_3D -> if (row == 2 && !immersiveActive) {
                val frac = ((localX - XrShared.PALETTE_FLOAT_SLIDER_OFFSET_X) /
                    XrShared.PALETTE_FLOAT_SLIDER_W.toFloat()).coerceIn(0f, 1f)
                setFloatSliderNormalized(frac)
            } else PaletteActionResult()
            // The 「手模式」 page has no track
            XrShared.PALETTE_TAB_SCREEN -> if (onHandModePage) PaletteActionResult() else if (immersiveActive) {
                setComfortAt(activePage, row, sliderFrac(localX))
            } else {
                // The distance track sits after the 巨幕 chip, where the 3D page's float track does
                val frac = if (row == 1) floatSliderFrac(localX) else sliderFrac(localX)
                when (row) {
                    0 -> dragScreenSize(frac)
                    1 -> {
                        val raw = ScreenReadout.DIST_MIN_M * (ScreenReadout.DIST_MAX_M / ScreenReadout.DIST_MIN_M).toDouble().pow(frac.toDouble()).toFloat()
                        val snapped = snapDistDetent(raw)
                        setScreenDist(snapped, hitDetent = isDistDetent(snapped), fromDrag = true)
                    }
                    2 -> {
                        val pct = ScreenReadout.quantizeCurvature((frac * 100f).roundToInt())
                        setScreenCurvature(pct)
                    }
                    else -> PaletteActionResult()
                }
            }
            XrShared.PALETTE_TAB_DANMAKU -> when (danmakuPage) {
                0 -> if (row == 2) {
                    val frac = sliderFrac(localX)
                    val pct = (20 + (frac * 8f).roundToInt() * 10).coerceIn(20, 100)
                    setDanmakuOpacity(pct)
                } else PaletteActionResult()
                1 -> {
                    val frac = sliderFrac(localX)
                    when (row) {
                        0 -> setDanmakuWidthNormalized(frac)
                        1 -> if (global.danmakuPosition == DanmakuPosition.ABOVE || global.danmakuPosition == DanmakuPosition.BELOW) {
                            setDanmakuGapNormalized(frac)
                        } else PaletteActionResult()
                        2 -> if (global.danmakuPosition == DanmakuPosition.ABOVE || global.danmakuPosition == DanmakuPosition.BELOW || global.danmakuPosition == DanmakuPosition.SURROUND) {
                            setDanmakuRows((1 + (frac * 4f).roundToInt()).coerceIn(1, 5))
                        } else PaletteActionResult()
                        else -> PaletteActionResult()
                    }
                }
                else -> PaletteActionResult()
            }
            XrShared.PALETTE_TAB_SUBTITLE -> if (subSlot(subtitlePage, row) >= SubtitleTabLayout.EXTRA_BASE) {
                PaletteActionResult()
            } else if (subSlot(subtitlePage, row) / 4 == 0) {
                val frac = sliderFrac(localX)
                when (subSlot(subtitlePage, row) % 4) {
                    2 -> if (selectedSubtitleIsBitmap) {
                        val pct = (70 + (frac * 8f).roundToInt() * 10).coerceIn(70, 150)
                        setSubtitleBitmapScale(pct)
                    } else PaletteActionResult()
                    else -> PaletteActionResult()
                }
            } else {
                when (subSlot(subtitlePage, row) % 4) {
                    1 -> {
                        val frac = sliderFrac(localX)
                        val steps = (frac * 40f).roundToInt().coerceIn(0, 40) - 20
                        setSubtitleOffsetMs(steps * SubtitleSettings.OFFSET_STEP_MS)
                    }
                    2 -> if (global.subtitlePosition == SubtitlePosition.INSIDE) {
                        val frac = sliderFrac(localX)
                        val deg = 1.0f + (frac * 22f).roundToInt() * 0.5f
                        setSubtitlePos(deg)
                    } else PaletteActionResult()
                    else -> PaletteActionResult()
                }
            }
            else -> PaletteActionResult()
        }
    }

    /** Resets a single row per §6.3: per-video -> Settings default & clear override; global -> factory default. */
    fun resetRow(row: Int): PaletteActionResult {
        if (!isRowAdjustable(activeTab, activePage, row)) return PaletteActionResult()
        if (isDreamaHost) {
            return when (activeTab) {
                XrShared.PALETTE_TAB_3D -> when (row) {
                    0 -> setStrength(DepthStrength.STANDARD)
                    1 -> setDepthLayer(DepthLayerLevel.OFF)
                    2 -> setHostConvergence(hostDefaultConvergencePct, reset = true)
                    else -> PaletteActionResult()
                }
                XrShared.PALETTE_TAB_SCREEN -> if (onHandModePage) {
                    when (row) {
                        SCREEN_HAND_MODE_ROW -> setHandMode(true)
                        HOST_SCREEN_ROOM_ROW -> setHostRoomEnvId(PreferenceConfiguration.VR_ENV_HOME_THEATER)
                        else -> PaletteActionResult()
                    }
                } else if (onPtWindowPage) {
                    if (row == SCREEN_PT_WIN_TOGGLE_ROW) setPassthroughWindowEnabled(false)
                    else PaletteActionResult()
                } else if (onMultiScreenPage) {
                    when (row) {
                        SCREEN_MULTI_COUNT_ROW -> setHostMultiScreenCount(DreamaHostPaletteStore.DEFAULT_MULTI_SCREEN_COUNT)
                        SCREEN_MULTI_FPS_ROW -> setHostExtraScreenFps(DreamaHostPaletteStore.DEFAULT_EXTRA_SCREEN_FPS)
                        else -> PaletteActionResult()
                    }
                } else when (row) {
                    0 -> if (screenSizeDisabledMessage == null) setScreenFov(DEFAULT_FOV_DEG, hitDetent = true) else PaletteActionResult()
                    1 -> if (screenDistDisabledMessage == null) resetScreenDist() else PaletteActionResult()
                    2 -> if (curvatureDisabledMessage == null) setScreenCurvature(0) else PaletteActionResult()
                    3 -> if (environmentDisabledMessage == null) setEnvironment(PaletteEnvironment.THEATER) else PaletteActionResult()
                    else -> PaletteActionResult()
                }
                XrShared.PALETTE_TAB_DANMAKU -> resetHostPicture(row)
                XrShared.PALETTE_TAB_SUBTITLE -> when (row) {
                    0 -> setHostDepthAlign(DreamaDepthAlign.EXACT)
                    1 -> setHostStatsOverlay(false)
                    else -> PaletteActionResult()
                }
                else -> PaletteActionResult()
            }
        }
        return when (activeTab) {
            XrShared.PALETTE_TAB_3D -> when (row) {
                0 -> {
                    video = video.copy(strength = null)
                    PaletteActionResult(
                        changed = true,
                        stereoChanged = true,
                        hapticKind = XrShared.PALETTE_HAPTIC_TICK,
                        clickSound = true,
                        saveVideoOverrides = true,
                    )
                }
                1 -> {
                    video = video.copy(sourceFormat = null)
                    PaletteActionResult(
                        changed = true,
                        sourceFormatChanged = true,
                        hapticKind = XrShared.PALETTE_HAPTIC_TICK,
                        clickSound = true,
                        saveVideoOverrides = true,
                    )
                }
                2 -> if (immersiveActive) {
                    video = video.copy(immersiveLayout = null)
                    PaletteActionResult(
                        changed = true,
                        sourceFormatChanged = true,
                        hapticKind = XrShared.PALETTE_HAPTIC_TICK,
                        clickSound = true,
                        saveVideoOverrides = true,
                    )
                } else {
                    global = global.copy(
                        floatAuto = true,
                        floatPct = DanmakuSettings.DEFAULT_FLOAT_PCT,
                        floatAutoOffsetSteps = 0,
                        floatFixedSteps = 0,
                    )
                    PaletteActionResult(
                        changed = true,
                        danmakuChanged = true,
                        floatOrLayerChanged = true,
                        hapticKind = XrShared.PALETTE_HAPTIC_TICK,
                        clickSound = true,
                        toastMessage = formatFloatToast(),
                        saveGlobalSettings = true,
                    )
                }
                3 -> if (immersiveActive) setImmersiveOwnPass(false) else setDepthLayer(DepthLayerLevel.OFF)
                else -> PaletteActionResult()
            }
            XrShared.PALETTE_TAB_SCREEN -> if (onHandModePage) {
                if (row == SCREEN_HAND_MODE_ROW) setHandMode(true) else PaletteActionResult()
            } else if (onPtWindowPage) {
                if (row == SCREEN_PT_WIN_TOGGLE_ROW) setPassthroughWindowEnabled(false)
                else PaletteActionResult()
            } else if (immersiveActive) resetComfort(activePage, row) else when (row) {
                0 -> if (screenSizeDisabledMessage == null) setScreenFov(DEFAULT_FOV_DEG, hitDetent = true) else PaletteActionResult()
                1 -> if (screenDistDisabledMessage == null) resetScreenDist() else PaletteActionResult()
                2 -> if (curvatureDisabledMessage == null) setScreenCurvature(0) else PaletteActionResult()
                3 -> if (environmentDisabledMessage == null) setEnvironment(PaletteEnvironment.PASSTHROUGH) else PaletteActionResult()
                else -> PaletteActionResult()
            }
            XrShared.PALETTE_TAB_DANMAKU -> when (danmakuPage) {
                0 -> when (row) {
                    0 -> setDanmakuPosition(DanmakuPosition.ABOVE)
                    1 -> setDanmakuOn(true)
                    2 -> setDanmakuOpacity(DEFAULT_DANMAKU_OPACITY)
                    else -> PaletteActionResult()
                }
                1 -> when (row) {
                    0 -> setDanmakuOverhang(
                        if (global.danmakuPosition == DanmakuPosition.CROSS) DanmakuSettings.DEFAULT_CROSS_OVERHANG_DEG
                        else DanmakuSettings.DEFAULT_STRIP_OVERHANG_DEG,
                    )
                    1 -> if (global.danmakuPosition == DanmakuPosition.CROSS || global.danmakuPosition == DanmakuPosition.INSIDE) {
                        setDanmakuArea(DanmakuArea.HALF)
                    } else {
                        setDanmakuGap(DanmakuSettings.DEFAULT_STRIP_GAP_DEG)
                    }
                    2 -> if (global.danmakuPosition == DanmakuPosition.ABOVE || global.danmakuPosition == DanmakuPosition.BELOW || global.danmakuPosition == DanmakuPosition.SURROUND) {
                        setDanmakuRows(DanmakuSettings.DEFAULT_STRIP_ROWS)
                    } else PaletteActionResult()
                    else -> PaletteActionResult()
                }
                else -> when (row) {
                    0 -> setDanmakuSize(TextSizeTier.MEDIUM)
                    1 -> setDanmakuSpeed(DanmakuSpeed.NORMAL)
                    2 -> {
                        global = global.copy(danmakuBlockMask = 0)
                        PaletteActionResult(
                            changed = true,
                            danmakuChanged = true,
                            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
                            clickSound = true,
                            saveGlobalSettings = true,
                        )
                    }
                    else -> PaletteActionResult()
                }
            }
            XrShared.PALETTE_TAB_SUBTITLE -> if (subSlot(subtitlePage, row) >= SubtitleTabLayout.EXTRA_BASE) {
                if (subSlot(subtitlePage, row) == SubtitleTabLayout.QUALITY) resetQuality() else PaletteActionResult()
            } else if (subSlot(subtitlePage, row) / 4 == 0) {
                when (subSlot(subtitlePage, row) % 4) {
                    0 -> {
                        video = video.copy(subtitleId = null)
                        subtitleLoadFailed = false
                        if (selectedSubtitleIndex <= 0 || selectedSubtitleIsUnsupported) {
                            subtitlePage = 0
                        }
                        PaletteActionResult(
                            changed = true,
                            subtitleTrackChanged = true,
                            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
                            clickSound = true,
                            saveVideoOverrides = true,
                        )
                    }
                    1 -> {
                        video = video.copy(audioId = null)
                        PaletteActionResult(
                            changed = true,
                            audioTrackChanged = true,
                            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
                            clickSound = true,
                            saveVideoOverrides = true,
                        )
                    }
                    2 -> if (selectedSubtitleIsBitmap) setSubtitleBitmapScale(DEFAULT_SUB_BITMAP_SCALE)
                         else setSubtitleTextSize(TextSizeTier.MEDIUM)
                    3 -> setSubtitlePosition(SubtitlePosition.BELOW)
                    else -> PaletteActionResult()
                }
            } else {
                when (subSlot(subtitlePage, row) % 4) {
                    0 -> setSubtitleBackground(SubtitleBackgroundMode.NONE)
                    1 -> setSubtitleOffsetMs(0L)
                    2 -> if (global.subtitlePosition == SubtitlePosition.INSIDE) {
                        setSubtitlePos(DEFAULT_SUB_POS_DEG)
                    } else PaletteActionResult()
                    else -> PaletteActionResult()
                }
            }
            else -> PaletteActionResult()
        }
    }

    // ---- Individual setters ----

    private fun dragScreenSize(frac: Float): PaletteActionResult {
        if (!sizeSliderDragActive) {
            sizeSliderDragActive = true
            sizeSliderStartFov = global.screenFovDeg
            sizeSliderStartFrac = frac
        }
        val outOfRangeStart = sizeSliderStartFov < ScreenReadout.FOV_MIN_DEG - 0.05f ||
            sizeSliderStartFov > ScreenReadout.FOV_MAX_DEG + 0.05f
        if (outOfRangeStart && abs(frac - sizeSliderStartFrac) < 1e-4f) {
            // R4: Initial touch on clamped slider outside 30..90 deg must not jump!
            return PaletteActionResult()
        }
        val rawFov = ScreenReadout.sizeSliderTargetFov(
            sizeSliderStartFov,
            sizeSliderStartFrac,
            frac,
        )
        val rounded = rawFov.roundToInt().toFloat()
        val clamped = ScreenReadout.clampLocalSizeTarget(sizeSliderStartFov, rounded)
        val snapped = if (clamped in ScreenReadout.FOV_MIN_DEG..ScreenReadout.FOV_MAX_DEG) {
            snapFovDetent(clamped)
        } else {
            clamped
        }
        return setScreenFov(snapped, hitDetent = isFovDetent(snapped))
    }

    private fun stepHostConvergence(steps: Int): PaletteActionResult {
        val next = (hostConvergencePct + steps * 2).coerceIn(10, 90)
        if (next == hostConvergencePct) return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
        return setHostConvergence(next)
    }

    private fun setHostConvergence(pct: Int, reset: Boolean = false): PaletteActionResult {
        val clamped = ((pct / 2f).roundToInt() * 2).coerceIn(10, 90)
        if (clamped == hostConvergencePct) return PaletteActionResult()
        hostConvergencePct = clamped
        val hitDetent = clamped == hostDefaultConvergencePct
        return PaletteActionResult(
            changed = true,
            stereoChanged = true,
            hapticKind = if (!reset && hitDetent) XrShared.PALETTE_HAPTIC_DETENT else XrShared.PALETTE_HAPTIC_TICK,
            clickSound = reset,
            saveGlobalSettings = true,
        )
    }

    private fun setHostRoomEnvId(envId: Int): PaletteActionResult {
        val valid = if (PreferenceConfiguration.isRoomEnvironment(envId)) {
            envId
        } else {
            PreferenceConfiguration.VR_ENV_HOME_THEATER
        }
        if (valid == hostRoomEnvId && valid == persistedHostRoomEnvId
            && global.environment == PaletteEnvironment.THEATER
            && persistedEnvironment == PaletteEnvironment.THEATER) {
            return PaletteActionResult()
        }
        hostRoomEnvId = valid
        persistedHostRoomEnvId = valid
        global = global.copy(environment = PaletteEnvironment.THEATER)
        persistedEnvironment = PaletteEnvironment.THEATER
        return PaletteActionResult(
            changed = true,
            environmentChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
            saveGlobalSettings = true,
        )
    }

    private fun stepHostPicture(row: Int, steps: Int): PaletteActionResult {
        val (cur, stepSize) = when (row) {
            0 -> hostPictureBrightness to 5
            1 -> hostPictureContrast to 5
            2 -> hostPictureGamma to 5
            3 -> hostPictureSaturation to 10
            else -> return PaletteActionResult()
        }
        val next = PreferenceConfiguration.clampPicture(row, cur + steps * stepSize)
        if (next == cur) return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
        return setHostPicture(row, next, reset = false)
    }

    private fun setHostPictureNormalized(row: Int, frac: Float): PaletteActionResult {
        val f = frac.coerceIn(0f, 1f)
        val next = when (row) {
            0 -> XrShared.PICTURE_BRIGHTNESS_MIN + (f * 20f).roundToInt() * 5
            1 -> XrShared.PICTURE_CONTRAST_MIN + (f * 20f).roundToInt() * 5
            2 -> XrShared.PICTURE_GAMMA_MIN + (f * 30f).roundToInt() * 5
            3 -> XrShared.PICTURE_SATURATION_MIN + (f * 20f).roundToInt() * 10
            else -> return PaletteActionResult()
        }
        return setHostPicture(row, next, reset = false)
    }

    private fun resetHostPicture(row: Int): PaletteActionResult =
        setHostPicture(row, PreferenceConfiguration.pictureDefault(row), reset = true)

    private fun setHostPicture(row: Int, rawValue: Int, reset: Boolean): PaletteActionResult {
        val clamped = PreferenceConfiguration.clampPicture(row, rawValue)
        val changed = when (row) {
            0 -> if (clamped == hostPictureBrightness) false else { hostPictureBrightness = clamped; true }
            1 -> if (clamped == hostPictureContrast) false else { hostPictureContrast = clamped; true }
            2 -> if (clamped == hostPictureGamma) false else { hostPictureGamma = clamped; true }
            3 -> if (clamped == hostPictureSaturation) false else { hostPictureSaturation = clamped; true }
            else -> false
        }
        if (!changed) return PaletteActionResult()
        val atDefault = clamped == PreferenceConfiguration.pictureDefault(row)
        return PaletteActionResult(
            changed = true,
            pictureChanged = true,
            hapticKind = if (!reset && atDefault) XrShared.PALETTE_HAPTIC_DETENT else XrShared.PALETTE_HAPTIC_TICK,
            clickSound = reset,
            saveGlobalSettings = true,
        )
    }

    private fun setHostDepthAlign(align: DreamaDepthAlign): PaletteActionResult {
        if (align == hostDepthAlign) return PaletteActionResult()
        hostDepthAlign = align
        return PaletteActionResult(
            changed = true,
            depthAlignChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
            saveGlobalSettings = true,
        )
    }

    private fun setHostStatsOverlay(on: Boolean): PaletteActionResult {
        if (on == hostStatsOverlay) return PaletteActionResult()
        hostStatsOverlay = on
        return PaletteActionResult(
            changed = true,
            statsOverlayChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
            saveGlobalSettings = true,
        )
    }

    private fun setStrength(value: DepthStrength): PaletteActionResult {
        if (value == effectiveStrength) return PaletteActionResult()
        if (isDreamaHost) {
            global = global.copy(defaultStrength = value)
            video = video.copy(strength = null)
            return PaletteActionResult(
                changed = true,
                stereoChanged = true,
                hapticKind = XrShared.PALETTE_HAPTIC_TICK,
                clickSound = true,
                saveGlobalSettings = true,
            )
        }
        val firstChangeForVideo = !video.strengthNoticeShown
        val storedOverride = if (value == global.defaultStrength) null else value
        video = video.copy(
            strength = storedOverride,
            strengthNoticeShown = true,
        )
        return PaletteActionResult(
            changed = true,
            stereoChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
            toastMessage = if (firstChangeForVideo) strings.toastVideoOnly else null,
            saveVideoOverrides = true,
        )
    }

    private fun setSourceFormat(value: StereoSourceFormat): PaletteActionResult {
        if (value == effectiveSourceFormat) return PaletteActionResult()
        video = video.copy(sourceFormat = if (value == defaultSourceFormat) null else value)
        return PaletteActionResult(
            changed = true,
            sourceFormatChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
            saveVideoOverrides = true,
        )
    }

    // A round picture's packing, kept for this video; 自动's own packing clears the choice
    private fun setImmersiveLayout(value: ImmersiveLayout): PaletteActionResult {
        if (value == effectiveImmersiveLayout) return PaletteActionResult()
        video = video.copy(immersiveLayout = if (value == defaultImmersiveLayout) null else value)
        return PaletteActionResult(
            changed = true,
            sourceFormatChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
            saveVideoOverrides = true,
        )
    }

    private fun toggleFloatAuto(): PaletteActionResult {
        global = global.copy(floatAuto = !global.floatAuto)
        return PaletteActionResult(
            changed = true,
            danmakuChanged = true,
            floatOrLayerChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
            toastMessage = formatFloatToast(),
            saveGlobalSettings = true,
        )
    }

    private fun stepFloatSlider(steps: Int): PaletteActionResult {
        val cur = global.floatPct
        val next = (cur + steps * 5).coerceIn(0, 50)
        if (next == cur) return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
        return setFloatPct(next)
    }

    private fun setFloatSliderNormalized(frac: Float): PaletteActionResult {
        val next = ((frac.coerceIn(0f, 1f) * 10f).roundToInt() * 5).coerceIn(0, 50)
        return setFloatPct(next)
    }

    private fun setFloatPct(pct: Int): PaletteActionResult {
        val clamped = ((pct / 5f).roundToInt() * 5).coerceIn(0, 50)
        if (clamped == global.floatPct) return PaletteActionResult()
        global = global.copy(floatPct = clamped)
        val isDetent = clamped == 0 || clamped == 10 || clamped == DanmakuSettings.DEFAULT_FLOAT_PCT
        return PaletteActionResult(
            changed = true,
            danmakuChanged = true,
            floatOrLayerChanged = true,
            hapticKind = if (isDetent) XrShared.PALETTE_HAPTIC_DETENT else XrShared.PALETTE_HAPTIC_TICK,
            toastMessage = formatFloatToast(),
            saveGlobalSettings = true,
        )
    }

    // 显示方式 round the viewer: kept for the device; the session takes it with the stereo
    private fun setImmersiveOwnPass(value: Boolean): PaletteActionResult {
        if (value == global.immersiveOwnPass) return PaletteActionResult()
        global = global.copy(immersiveOwnPass = value)
        return PaletteActionResult(
            changed = true,
            stereoChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
            saveGlobalSettings = true,
        )
    }

    private fun setDepthLayer(value: DepthLayerLevel): PaletteActionResult {
        if (value == global.depthLayer) return PaletteActionResult()
        global = global.copy(depthLayer = value)
        if (isDreamaHost) {
            return PaletteActionResult(
                changed = true,
                stereoChanged = true,
                hapticKind = XrShared.PALETTE_HAPTIC_TICK,
                clickSound = true,
                saveGlobalSettings = true,
            )
        }
        return PaletteActionResult(
            changed = true,
            stereoChanged = true,
            danmakuChanged = true,
            floatOrLayerChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
            toastMessage = formatLayerToast(),
            saveGlobalSettings = true,
        )
    }

    private fun stepScreenFov(steps: Int): PaletteActionResult {
        val cur = global.screenFovDeg
        val minFov = ScreenReadout.FOV_MIN_DEG
        val maxFov = ScreenReadout.FOV_MAX_DEG
        if (steps < 0 && cur <= minFov + 0.05f) {
            return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
        }
        if (steps > 0 && cur >= maxFov - 0.05f) {
            return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
        }
        val rawNext = (cur.roundToInt() + steps).toFloat()
        val next = if (steps < 0) rawNext.coerceAtLeast(minFov) else rawNext.coerceAtMost(maxFov)
        if (abs(next - cur) < 0.05f) return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
        return setScreenFov(next, hitDetent = isFovDetent(next))
    }

    private fun setScreenFov(fovDeg: Float, hitDetent: Boolean): PaletteActionResult {
        val clamped = ScreenReadout.clampLocalSizeTarget(global.screenFovDeg, fovDeg)
        if (abs(clamped - global.screenFovDeg) < 0.05f) return PaletteActionResult()
        // A new size: the width it is shown at is the screen's (what the distance keeps)
        global = global.copy(
            screenFovDeg = clamped,
            screenNominalWidthM = ScreenReadout.nominalWidthFor(0f, clamped, global.screenDistM),
            screenGiant = false,
        )
        return PaletteActionResult(
            changed = true,
            screenChanged = true,
            hapticKind = if (hitDetent) XrShared.PALETTE_HAPTIC_DETENT else XrShared.PALETTE_HAPTIC_TICK,
            saveGlobalSettings = true,
        )
    }

    private fun stepScreenDist(steps: Int): PaletteActionResult {
        val factor = DIST_LOG_STEP_RATIO.pow(steps.toDouble()).toFloat()
        val raw = global.screenDistM * factor
        val snapped = if (raw in ScreenReadout.DIST_MIN_M..ScreenReadout.DIST_MAX_M) snapDistDetent(raw) else raw
        return setScreenDist(snapped, hitDetent = isDistDetent(snapped), fromDrag = false)
    }

    /**
     * F4: Distance slider keeps the screen's nominal width, deriving the new FOV; past 12° / 110°
     * the width shown gives way to hold the angle (the nominal width does not, so coming back
     * puts back the angle it had), and it stops (with the limit haptic) only at 0.5 / 40 m.
     */
    private fun setScreenDist(distM: Float, hitDetent: Boolean, fromDrag: Boolean = false): PaletteActionResult {
        val out = FloatArray(2)
        val nominalW = screenNominalWidthM
        val hitLimit = ScreenReadout.applyDistanceNominal(nominalW, global.screenDistM, distM, out)
        val nextFov = out[0]
        val nextDist = out[1]
        val moved = abs(nextDist - global.screenDistM) >= 0.005f || abs(nextFov - global.screenFovDeg) >= 0.05f
        if (!moved) {
            if (hitLimit) {
                if (!fromDrag || !screenDistEndLimitLatched) {
                    if (fromDrag) screenDistEndLimitLatched = true
                    return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
                }
            }
            return PaletteActionResult()
        }
        if (!hitLimit) {
            screenDistEndLimitLatched = false
        }
        global = global.copy(
            screenFovDeg = nextFov,
            screenDistM = nextDist,
            screenNominalWidthM = nominalW,
            screenGiant = false,
        )
        val haptic = when {
            hitLimit && (!fromDrag || !screenDistEndLimitLatched) -> {
                if (fromDrag) screenDistEndLimitLatched = true
                XrShared.PALETTE_HAPTIC_LIMIT
            }
            hitDetent && !hitLimit -> XrShared.PALETTE_HAPTIC_DETENT
            else -> XrShared.PALETTE_HAPTIC_TICK
        }
        return PaletteActionResult(
            changed = true,
            screenChanged = true,
            hapticKind = haptic,
            saveGlobalSettings = true,
        )
    }

    /**
     * The 距离 row's reset: back to [DEFAULT_DIST_M], the nominal width kept, so a screen only
     * pushed or pulled comes back to the size it had there (50 deg pushed out to 40 m: 50 deg).
     * Where that width would show outside the size row's own 30..90 deg at 3 m (the 巨幕
     * preset's 80 deg at 30 m would be 110 deg), the size is held to 30 / 90 deg there and the
     * width with it; and a size within the size row's reset tolerance of [DEFAULT_FOV_DEG] lands
     * on it exactly, so the size row has nothing left to reset.
     */
    private fun resetScreenDist(): PaletteActionResult {
        val dist = DEFAULT_DIST_M
        val shown = ScreenReadout.fovForNominalWidth(screenNominalWidthM, dist)
        var fov = shown.coerceIn(ScreenReadout.FOV_MIN_DEG, ScreenReadout.FOV_MAX_DEG)
        if (abs(fov - DEFAULT_FOV_DEG) <= SIZE_RESET_TOL_DEG) fov = DEFAULT_FOV_DEG
        val nominalW = if (fov == shown) screenNominalWidthM
            else ScreenReadout.nominalWidthFor(0f, fov, dist)
        val moved = abs(dist - global.screenDistM) >= 0.005f || abs(fov - global.screenFovDeg) >= 0.05f
        screenDistEndLimitLatched = false
        if (!moved) {
            global = global.copy(screenNominalWidthM = nominalW)
            return PaletteActionResult()
        }
        global = global.copy(
            screenFovDeg = fov,
            screenDistM = dist,
            screenNominalWidthM = nominalW,
            screenGiant = false,
        )
        return PaletteActionResult(
            changed = true,
            screenChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_DETENT,
            saveGlobalSettings = true,
        )
    }

    /**
     * The 巨幕 preset, A/B against what it replaced: on, the screen goes out to
     * [ScreenReadout.GIANT_DIST_M], [ScreenReadout.GIANT_FOV_DEG] wide, raised and facing the
     * viewer (native applyScreenGiant); off, back to the size and distance it had (and the pose,
     * when nothing moved it since). The curve is left as it is.
     */
    fun toggleScreenGiant(): PaletteActionResult {
        if (screenDistDisabledMessage != null) return PaletteActionResult()
        global = if (!global.screenGiant) {
            global.copy(
                screenGiant = true,
                giantPrevFovDeg = global.screenFovDeg,
                giantPrevDistM = global.screenDistM,
                giantPrevNominalWidthM = screenNominalWidthM,
                screenFovDeg = ScreenReadout.GIANT_FOV_DEG,
                screenDistM = ScreenReadout.GIANT_DIST_M,
                screenNominalWidthM = ScreenReadout.flatWidthMeters(
                    ScreenReadout.GIANT_FOV_DEG, ScreenReadout.GIANT_DIST_M,
                ),
            )
        } else {
            val prevFov = ScreenReadout.clampDistFov(global.giantPrevFovDeg)
            val prevDist = ScreenReadout.clampDist(global.giantPrevDistM)
            global.copy(
                screenGiant = false,
                screenFovDeg = prevFov,
                screenDistM = prevDist,
                screenNominalWidthM = ScreenReadout.keptNominalWidth(
                    global.giantPrevNominalWidthM, prevFov, prevDist,
                ),
            )
        }
        screenDistEndLimitLatched = false
        return PaletteActionResult(
            changed = true,
            screenChanged = true,
            screenGiantChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_DETENT,
            clickSound = true,
            saveGlobalSettings = true,
        )
    }

    private fun stepScreenCurvature(steps: Int): PaletteActionResult {
        val cur = global.screenCurvaturePct
        val next = ScreenReadout.quantizeCurvature(cur + steps * ScreenReadout.CURVATURE_STEP)
        if (next == cur) return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
        return setScreenCurvature(next)
    }

    private fun setScreenCurvature(percent: Int): PaletteActionResult {
        val q = ScreenReadout.quantizeCurvature(percent)
        if (q == global.screenCurvaturePct) return PaletteActionResult()
        global = global.copy(screenCurvaturePct = q)
        return PaletteActionResult(
            changed = true,
            screenChanged = true,
            hapticKind = if (q == 0) XrShared.PALETTE_HAPTIC_DETENT else XrShared.PALETTE_HAPTIC_TICK,
            saveGlobalSettings = true,
        )
    }

    /** Applies a runtime fallback environment (e.g., room atlas failed -> DIM) without changing [persistedEnvironment]. */
    fun applyFallbackEnvironment(env: PaletteEnvironment) {
        if (global.environment == env) return
        global = global.copy(environment = env)
    }

    /** Syncs the shown room to a resident fallback room without altering [persistedEnvironment] or [persistedHostRoomEnvId]. */
    fun applyFallbackRoom(roomEnvId: Int) {
        if (global.environment != PaletteEnvironment.THEATER) {
            global = global.copy(environment = PaletteEnvironment.THEATER)
        }
        if (PreferenceConfiguration.isRoomEnvironment(roomEnvId) && hostRoomEnvId != roomEnvId) {
            hostRoomEnvId = roomEnvId
        }
    }

    private fun setEnvironment(env: PaletteEnvironment): PaletteActionResult {
        val roomNeedsSync = isDreamaHost && env == PaletteEnvironment.THEATER
            && hostRoomEnvId != persistedHostRoomEnvId
        if (env == global.environment && env == persistedEnvironment && !roomNeedsSync) {
            return PaletteActionResult()
        }
        global = global.copy(environment = env)
        persistedEnvironment = env
        if (isDreamaHost && env == PaletteEnvironment.THEATER) {
            hostRoomEnvId = persistedHostRoomEnvId
        }
        return PaletteActionResult(
            changed = true,
            environmentChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
            saveGlobalSettings = true,
        )
    }

    private fun setDanmakuOn(on: Boolean): PaletteActionResult {
        if (on == global.danmakuOn) return PaletteActionResult()
        global = global.copy(danmakuOn = on)
        if (!on) danmakuPage = 0
        return PaletteActionResult(
            changed = true,
            danmakuChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
            saveGlobalSettings = true,
        )
    }

    private fun setDanmakuPosition(pos: DanmakuPosition): PaletteActionResult {
        if (pos == global.danmakuPosition) return PaletteActionResult()
        global = global.copy(danmakuPosition = pos)
        return PaletteActionResult(
            changed = true,
            danmakuChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
            saveGlobalSettings = true,
        )
    }

    private fun stepDanmakuWidth(steps: Int): PaletteActionResult {
        val pos = global.danmakuPosition
        if (pos == DanmakuPosition.INSIDE || pos == DanmakuPosition.SURROUND || steps == 0) return PaletteActionResult()
        val lay = computeCurrentZoneLayout()
        val cur = global.activeDanmakuOverhangDeg()
        val minE = if (pos == DanmakuPosition.CROSS) {
            DanmakuDepthMath.CROSS_MIN_OVERHANG_DEG
        } else {
            DanmakuDepthMath.STRIP_MIN_OVERHANG_DEG
        }
        val maxE = max(minE, (lay.maxWidthDeg - global.screenFovDeg) * 0.5f)
        // A4: When the saved overhang already exceeds the display cap, pushing wider emits LIMIT
        // and writes NOTHING (clamping only ever changes what is displayed, never the saved setting).
        if (cur > maxE + 0.05f) {
            if (steps > 0 || maxE <= minE + 0.05f) {
                return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
            }
            val next = (maxE.roundToInt() + steps).toFloat().coerceIn(minE, maxE)
            if (next >= maxE - 0.05f) {
                return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
            }
            return setDanmakuOverhang(next)
        }
        if (cur < minE - 0.05f && steps < 0) {
            return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
        }
        val next = (cur.roundToInt() + steps).toFloat().coerceIn(minE, maxE)
        if (abs(next - cur) < 0.05f) return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
        return setDanmakuOverhang(next)
    }

    private fun setDanmakuWidthNormalized(frac: Float): PaletteActionResult {
        val pos = global.danmakuPosition
        if (pos == DanmakuPosition.INSIDE || pos == DanmakuPosition.SURROUND) return PaletteActionResult()
        val lay = computeCurrentZoneLayout()
        val cur = global.activeDanmakuOverhangDeg()
        val minE = if (pos == DanmakuPosition.CROSS) {
            DanmakuDepthMath.CROSS_MIN_OVERHANG_DEG
        } else {
            DanmakuDepthMath.STRIP_MIN_OVERHANG_DEG
        }
        val maxE = max(minE, (lay.maxWidthDeg - global.screenFovDeg) * 0.5f)
        val rawE = minE + frac.coerceIn(0f, 1f) * (maxE - minE)
        val quantizedE = rawE.roundToInt().toFloat().coerceIn(minE, maxE)
        // A4/S4: If saved overhang already exceeds the display cap and the slider points to the cap,
        // emit LIMIT haptic ONCE on entering the cap (never every held frame) and preserve saved value!
        if (cur > maxE + 0.05f && quantizedE >= maxE - 0.05f) {
            if (!dmWidthCapLimitLatched) {
                dmWidthCapLimitLatched = true
                return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
            }
            return PaletteActionResult()
        }
        dmWidthCapLimitLatched = false
        return setDanmakuOverhang(quantizedE)
    }

    private fun setDanmakuOverhang(overhangDeg: Float): PaletteActionResult {
        val pos = global.danmakuPosition
        if (pos == DanmakuPosition.INSIDE || pos == DanmakuPosition.SURROUND) return PaletteActionResult()
        val minE = if (pos == DanmakuPosition.CROSS) {
            DanmakuDepthMath.CROSS_MIN_OVERHANG_DEG
        } else {
            DanmakuDepthMath.STRIP_MIN_OVERHANG_DEG
        }
        val clamped = overhangDeg.roundToInt().toFloat().coerceIn(minE, DanmakuDepthMath.CROSS_MAX_OVERHANG_DEG)
        if (abs(clamped - global.activeDanmakuOverhangDeg()) < 0.05f) return PaletteActionResult()
        global = global.withActiveDanmakuOverhang(clamped)
        // T4 (ux-spec L1459): CROSS detents are S+8 (e=4), S+20 (e=10), maxW only;
        // S+40 (e=20) applies to ABOVE / BELOW only.
        val lay = computeCurrentZoneLayout()
        val effW = global.screenFovDeg + 2f * clamped
        val hitDetent = abs(clamped - minE) < 0.1f
            || (pos == DanmakuPosition.CROSS && abs(clamped - DanmakuSettings.DEFAULT_CROSS_OVERHANG_DEG) < 0.1f)
            || (pos != DanmakuPosition.CROSS
                && (abs(clamped - DanmakuSettings.DEFAULT_STRIP_OVERHANG_DEG) < 0.1f
                    || abs(clamped - 20.0f) < 0.1f)
                && effW <= lay.maxWidthDeg + 0.5f)
            || abs(effW - lay.maxWidthDeg) < 0.5f
        return PaletteActionResult(
            changed = true,
            danmakuChanged = true,
            hapticKind = if (hitDetent) XrShared.PALETTE_HAPTIC_DETENT else XrShared.PALETTE_HAPTIC_TICK,
            saveGlobalSettings = true,
        )
    }

    private fun stepDanmakuGap(steps: Int): PaletteActionResult {
        val pos = global.danmakuPosition
        if (pos != DanmakuPosition.ABOVE && pos != DanmakuPosition.BELOW) return PaletteActionResult()
        val minHalf = 2 // A5: +1.0 deg minimum gap (never overlap picture)
        val curHalf = (global.activeDanmakuGapDeg() * 2f).roundToInt()
        val nextHalf = (curHalf + steps).coerceIn(minHalf, 12) // +1.0..+6.0 deg
        if (nextHalf == curHalf) return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
        return setDanmakuGap(nextHalf * 0.5f)
    }

    private fun setDanmakuGapNormalized(frac: Float): PaletteActionResult {
        val pos = global.danmakuPosition
        if (pos != DanmakuPosition.ABOVE && pos != DanmakuPosition.BELOW) return PaletteActionResult()
        val minG = if (pos == DanmakuPosition.ABOVE) DanmakuDepthMath.ABOVE_MIN_GAP_DEG else DanmakuDepthMath.BELOW_MIN_GAP_DEG
        val span = DanmakuDepthMath.STRIP_MAX_GAP_DEG - minG
        val raw = minG + frac.coerceIn(0f, 1f) * span
        val quantized = (raw * 2f).roundToInt() * 0.5f
        return setDanmakuGap(quantized)
    }

    private fun setDanmakuGap(gapDeg: Float): PaletteActionResult {
        val pos = global.danmakuPosition
        if (pos != DanmakuPosition.ABOVE && pos != DanmakuPosition.BELOW) return PaletteActionResult()
        val minG = if (pos == DanmakuPosition.ABOVE) DanmakuDepthMath.ABOVE_MIN_GAP_DEG else DanmakuDepthMath.BELOW_MIN_GAP_DEG
        val clamped = ((gapDeg * 2f).roundToInt() * 0.5f).coerceIn(minG, DanmakuDepthMath.STRIP_MAX_GAP_DEG)
        if (abs(clamped - global.activeDanmakuGapDeg()) < 0.05f) return PaletteActionResult()
        global = global.withActiveDanmakuGap(clamped)
        val detent = abs(clamped - DanmakuSettings.DEFAULT_STRIP_GAP_DEG) < 0.05f
        return PaletteActionResult(
            changed = true,
            danmakuChanged = true,
            hapticKind = if (detent) XrShared.PALETTE_HAPTIC_DETENT else XrShared.PALETTE_HAPTIC_TICK,
            saveGlobalSettings = true,
        )
    }

    private fun stepDanmakuRows(steps: Int): PaletteActionResult {
        val pos = global.danmakuPosition
        if (pos != DanmakuPosition.ABOVE && pos != DanmakuPosition.BELOW && pos != DanmakuPosition.SURROUND) return PaletteActionResult()
        val cur = global.activeDanmakuRows()
        val next = (cur + steps).coerceIn(1, 5)
        if (next == cur) return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
        return setDanmakuRows(next)
    }

    private fun setDanmakuRows(rows: Int): PaletteActionResult {
        val pos = global.danmakuPosition
        if (pos != DanmakuPosition.ABOVE && pos != DanmakuPosition.BELOW && pos != DanmakuPosition.SURROUND) return PaletteActionResult()
        val clamped = rows.coerceIn(1, 5)
        if (clamped == global.activeDanmakuRows()) return PaletteActionResult()
        global = global.withActiveDanmakuRows(clamped)
        return PaletteActionResult(
            changed = true,
            danmakuChanged = true,
            hapticKind = if (clamped == DanmakuSettings.DEFAULT_STRIP_ROWS) XrShared.PALETTE_HAPTIC_DETENT else XrShared.PALETTE_HAPTIC_TICK,
            saveGlobalSettings = true,
        )
    }

    private fun setDanmakuArea(area: DanmakuArea): PaletteActionResult {
        if (area == global.danmakuArea) return PaletteActionResult()
        global = global.copy(danmakuArea = area)
        return PaletteActionResult(
            changed = true,
            danmakuChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
            saveGlobalSettings = true,
        )
    }

    private fun stepDanmakuOpacity(steps: Int): PaletteActionResult {
        val cur = global.danmakuOpacityPct
        val next = (cur + steps * 10).coerceIn(20, 100)
        if (next == cur) return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
        return setDanmakuOpacity(next)
    }

    private fun setDanmakuOpacity(pct: Int): PaletteActionResult {
        val clamped = ((pct / 10f).roundToInt() * 10).coerceIn(20, 100)
        if (clamped == global.danmakuOpacityPct) return PaletteActionResult()
        global = global.copy(danmakuOpacityPct = clamped)
        return PaletteActionResult(
            changed = true,
            danmakuChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            saveGlobalSettings = true,
        )
    }

    private fun setDanmakuSize(size: TextSizeTier): PaletteActionResult {
        if (size == global.danmakuSize) return PaletteActionResult()
        global = global.copy(danmakuSize = size)
        return PaletteActionResult(
            changed = true,
            danmakuChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
            saveGlobalSettings = true,
        )
    }

    private fun setDanmakuSpeed(speed: DanmakuSpeed): PaletteActionResult {
        if (speed == global.danmakuSpeed) return PaletteActionResult()
        global = global.copy(danmakuSpeed = speed)
        return PaletteActionResult(
            changed = true,
            danmakuChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
            saveGlobalSettings = true,
        )
    }

    private fun toggleDanmakuBlock(chipIdx: Int): PaletteActionResult {
        if (chipIdx !in 0..3) return PaletteActionResult()
        val bit = 1 shl chipIdx
        global = global.copy(danmakuBlockMask = global.danmakuBlockMask xor bit)
        return PaletteActionResult(
            changed = true,
            danmakuChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
            saveGlobalSettings = true,
        )
    }

    private fun stepSubtitleTrack(steps: Int): PaletteActionResult {
        if (subtitleTracks.isEmpty()) return PaletteActionResult()
        val total = subtitleTracks.size + 1 // index 0 = OFF
        val cur = selectedSubtitleIndex
        val next = ((cur + steps) % total + total) % total
        if (next == cur) return PaletteActionResult()
        val id = if (next == 0) SUBTITLE_OFF_ID else subtitleTracks[next - 1].id
        val naturalDef = defaultSubtitleId ?: SUBTITLE_OFF_ID
        video = video.copy(subtitleId = if (id == naturalDef) null else id)
        subtitleLoadFailed = false
        if (next == 0 || selectedSubtitleIsUnsupported) {
            subtitlePage = 0
        }
        return PaletteActionResult(
            changed = true,
            subtitleTrackChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
            saveVideoOverrides = true,
        )
    }

    // Steps to the next track the player can play: the selection stays on the track that plays,
    // and an unsupported one is passed over, saying so
    private fun stepAudioTrack(steps: Int): PaletteActionResult {
        if (audioTracks.size <= 1) return PaletteActionResult()
        val total = audioTracks.size
        val cur = selectedAudioIndex.coerceAtLeast(0)
        val dir = if (steps < 0) -1 else 1
        var next = ((cur + steps) % total + total) % total
        if (next == cur) return PaletteActionResult()
        var skipped = 0
        while (next != cur && audioTracks[next].isUnsupported) {
            skipped++
            next = ((next + dir) % total + total) % total
        }
        if (next == cur) {
            return PaletteActionResult(
                hapticKind = XrShared.PALETTE_HAPTIC_LIMIT,
                toastMessage = strings.audioUnsupportedNotice,
            )
        }
        val id = audioTracks[next].id
        video = video.copy(audioId = if (id == defaultAudioId) null else id)
        return PaletteActionResult(
            changed = true,
            audioTrackChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
            saveVideoOverrides = true,
            toastMessage = if (skipped > 0) strings.audioUnsupportedSkipped else null,
        )
    }

    private fun setSubtitleTextSize(size: TextSizeTier): PaletteActionResult {
        if (size == global.subtitleTextSize) return PaletteActionResult()
        global = global.copy(subtitleTextSize = size)
        return PaletteActionResult(
            changed = true,
            subtitleStyleChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
            saveGlobalSettings = true,
        )
    }

    private fun stepSubtitleBitmapScale(steps: Int): PaletteActionResult {
        val cur = global.subtitleBitmapScalePct
        val next = (cur + steps * 10).coerceIn(70, 150)
        if (next == cur) return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
        return setSubtitleBitmapScale(next)
    }

    private fun setSubtitleBitmapScale(pct: Int): PaletteActionResult {
        val clamped = ((pct / 10f).roundToInt() * 10).coerceIn(70, 150)
        if (clamped == global.subtitleBitmapScalePct) return PaletteActionResult()
        global = global.copy(subtitleBitmapScalePct = clamped)
        return PaletteActionResult(
            changed = true,
            subtitleStyleChanged = true,
            hapticKind = if (clamped == DEFAULT_SUB_BITMAP_SCALE) XrShared.PALETTE_HAPTIC_DETENT else XrShared.PALETTE_HAPTIC_TICK,
            saveGlobalSettings = true,
        )
    }

    private fun stepSubtitlePos(steps: Int): PaletteActionResult {
        val curHalf = (global.subtitlePosDeg * 2f).roundToInt()
        val nextHalf = (curHalf + steps).coerceIn(2, 24) // 1.0°..12.0°
        if (nextHalf == curHalf) return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
        return setSubtitlePos(nextHalf * 0.5f)
    }

    private fun setSubtitlePos(deg: Float): PaletteActionResult {
        val clamped = ((deg * 2f).roundToInt().coerceIn(2, 24)) * 0.5f
        if (abs(clamped - global.subtitlePosDeg) < 0.05f) return PaletteActionResult()
        global = global.copy(subtitlePosDeg = clamped)
        return PaletteActionResult(
            changed = true,
            subtitleStyleChanged = true,
            hapticKind = if (abs(clamped - DEFAULT_SUB_POS_DEG) < 0.05f) XrShared.PALETTE_HAPTIC_DETENT else XrShared.PALETTE_HAPTIC_TICK,
            saveGlobalSettings = true,
        )
    }

    private fun setSubtitlePosition(pos: SubtitlePosition): PaletteActionResult {
        if (pos == global.subtitlePosition) return PaletteActionResult()
        global = global.copy(subtitlePosition = pos)
        return PaletteActionResult(
            changed = true,
            subtitleStyleChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
            saveGlobalSettings = true,
        )
    }

    private fun setSubtitleBackground(bg: SubtitleBackgroundMode): PaletteActionResult {
        if (bg == global.subtitleBackground) return PaletteActionResult()
        global = global.copy(subtitleBackground = bg)
        return PaletteActionResult(
            changed = true,
            subtitleStyleChanged = true,
            hapticKind = XrShared.PALETTE_HAPTIC_TICK,
            clickSound = true,
            saveGlobalSettings = true,
        )
    }

    private fun stepSubtitleOffset(steps: Int): PaletteActionResult {
        val cur = video.subtitleOffsetMs
        val next = SubtitleSettings.clampOffsetMs(cur + steps * SubtitleSettings.OFFSET_STEP_MS)
        if (next == cur) return PaletteActionResult(hapticKind = XrShared.PALETTE_HAPTIC_LIMIT)
        return setSubtitleOffsetMs(next)
    }

    private fun setSubtitleOffsetMs(ms: Long): PaletteActionResult {
        val clamped = SubtitleSettings.clampOffsetMs(ms)
        if (clamped == video.subtitleOffsetMs) return PaletteActionResult()
        video = video.copy(subtitleOffsetMs = clamped)
        return PaletteActionResult(
            changed = true,
            subtitleStyleChanged = true,
            hapticKind = if (clamped == 0L) XrShared.PALETTE_HAPTIC_DETENT else XrShared.PALETTE_HAPTIC_TICK,
            saveVideoOverrides = true,
        )
    }

    /** Normalized [0..1] progress for any slider row (shared with [PaletteRenderer]). */
    fun sliderNormalized(tab: Int, page: Int, row: Int): Float {
        if (isDreamaHost) {
            return when (tab) {
                XrShared.PALETTE_TAB_3D -> if (row == 2) {
                    ((hostConvergencePct - 10) / 80f).coerceIn(0f, 1f)
                } else 0f
                XrShared.PALETTE_TAB_SCREEN -> if (isHandModePage(page)) 0f else when (row) {
                    0 -> ScreenReadout.sizeNorm(global.screenFovDeg)
                    1 -> ScreenReadout.distNorm(global.screenDistM)
                    2 -> global.screenCurvaturePct / 100f
                    else -> 0f
                }
                XrShared.PALETTE_TAB_DANMAKU -> when (row) { // 舒适
                    0 -> ((hostPictureBrightness - XrShared.PICTURE_BRIGHTNESS_MIN) /
                        (XrShared.PICTURE_BRIGHTNESS_MAX - XrShared.PICTURE_BRIGHTNESS_MIN).toFloat()).coerceIn(0f, 1f)
                    1 -> ((hostPictureContrast - XrShared.PICTURE_CONTRAST_MIN) /
                        (XrShared.PICTURE_CONTRAST_MAX - XrShared.PICTURE_CONTRAST_MIN).toFloat()).coerceIn(0f, 1f)
                    2 -> ((hostPictureGamma - XrShared.PICTURE_GAMMA_MIN) /
                        (XrShared.PICTURE_GAMMA_MAX - XrShared.PICTURE_GAMMA_MIN).toFloat()).coerceIn(0f, 1f)
                    3 -> ((hostPictureSaturation - XrShared.PICTURE_SATURATION_MIN) /
                        (XrShared.PICTURE_SATURATION_MAX - XrShared.PICTURE_SATURATION_MIN).toFloat()).coerceIn(0f, 1f)
                    else -> 0f
                }
                else -> 0f
            }
        }
        return when (tab) {
        XrShared.PALETTE_TAB_3D -> if (row == 2) {
            (global.floatPct / 50f).coerceIn(0f, 1f)
        } else 0f
        XrShared.PALETTE_TAB_SCREEN -> if (isHandModePage(page)) 0f
            else if (immersiveActive) comfortNormalized(page, row) else when (row) {
            0 -> ScreenReadout.sizeNorm(global.screenFovDeg)
            1 -> ScreenReadout.distNorm(global.screenDistM)
            2 -> global.screenCurvaturePct / 100f
            else -> 0f
        }
        XrShared.PALETTE_TAB_DANMAKU -> when (page) {
            0 -> if (row == 2) (global.danmakuOpacityPct - 20) / 80f else 0f
            1 -> when (row) {
                0 -> if (global.danmakuPosition == DanmakuPosition.INSIDE || global.danmakuPosition == DanmakuPosition.SURROUND) 0f else {
                    val lay = computeCurrentZoneLayout()
                    val span = lay.maxWidthDeg - lay.minWidthDeg
                    if (span > 0.5f) ((lay.widthDeg - lay.minWidthDeg) / span).coerceIn(0f, 1f) else 0f
                }
                1 -> when (global.danmakuPosition) {
                    DanmakuPosition.ABOVE -> ((global.dmAboveGapDeg - DanmakuDepthMath.ABOVE_MIN_GAP_DEG) /
                        (DanmakuDepthMath.STRIP_MAX_GAP_DEG - DanmakuDepthMath.ABOVE_MIN_GAP_DEG)).coerceIn(0f, 1f)
                    DanmakuPosition.BELOW -> ((global.dmBelowGapDeg - DanmakuDepthMath.BELOW_MIN_GAP_DEG) /
                        (DanmakuDepthMath.STRIP_MAX_GAP_DEG - DanmakuDepthMath.BELOW_MIN_GAP_DEG)).coerceIn(0f, 1f)
                    else -> 0f
                }
                2 -> ((global.activeDanmakuRows() - 1) / 4f).coerceIn(0f, 1f)
                else -> 0f
            }
            else -> 0f
        }
        XrShared.PALETTE_TAB_SUBTITLE -> if (subSlot(page, row) >= SubtitleTabLayout.EXTRA_BASE) {
            0f
        } else if (subSlot(page, row) / 4 == 0) {
            when (subSlot(page, row) % 4) {
                2 -> (global.subtitleBitmapScalePct - 70) / 80f
                else -> 0f
            }
        } else {
            when (subSlot(page, row) % 4) {
                1 -> (video.subtitleOffsetMs - SubtitleSettings.MIN_OFFSET_MS).toFloat() /
                    (SubtitleSettings.MAX_OFFSET_MS - SubtitleSettings.MIN_OFFSET_MS).toFloat()
                2 -> if (global.subtitlePosition == SubtitlePosition.INSIDE) {
                    ((global.subtitlePosDeg - 1.0f) / 11.0f).coerceIn(0f, 1f)
                } else 0f
                else -> 0f
            }
        }
        else -> 0f
        }
    }

    /**
     * Zero-allocation 128-bit visual state hash written into a 2-element [LongArray].
     * Replaces per-frame String building so idle/unchanged frames allocate zero heap objects.
     */
    fun computeRenderHash(out: LongArray) {
        var h1 = -3750763034362895579L // FNV-1a 64-bit offset basis
        var h2 = 0x9E3779B97F4A7C15uL.toLong()
        fun mix(v: Long) {
            h1 = (h1 xor v) * 1099511628211L
            var z = h2 + v + 0x9E3779B97F4A7C15uL.toLong()
            z = (z xor (z ushr 30)) * -4658895280553007687L
            z = (z xor (z ushr 27)) * -7723592293110705685L
            h2 = z xor (z ushr 31)
        }
        fun mixInt(v: Int) = mix(v.toLong())
        fun mixBool(v: Boolean) = mix(if (v) 1L else 0L)

        mixInt(sessionKind.ordinal)
        mixInt(activeTab)
        mixInt(danmakuPage)
        mixInt(subtitlePage)
        mixInt(comfortPage)
        mixInt(screenPage)
        mixBool(isPinned)
        mixBool(isHandTrackingMode)
        mixBool(isDimFallback)
        mixBool(cylinderSupported)
        mixBool(danmakuSupported)
        mixBool(danmakuLoadFailed)
        mixBool(danmakuWindowEmpty)
        mixBool(localSidecarPermissionNeeded)
        mixBool(canOpenAllFilesSettings)
        mixBool(depthModelUnavailable)
        mixBool(danmakuGlUnavailable)
        mixBool(subtitleLoadFailed)
        mixBool(subtitleGlUnavailable)
        mixBool(alphaBlendSupported)
        mixBool(ptWindowEnabled)
        mixBool(ptWindowHasRegion)
        mixBool(ptWindowEditing)

        when (val hv = hover) {
            PaletteHover.None -> mixInt(0)
            is PaletteHover.Tab -> {
                mixInt(1)
                mixInt(hv.index)
            }
            PaletteHover.Pin -> mixInt(2)
            is PaletteHover.Row -> {
                mixInt(3)
                mixInt(hv.index)
                mixInt(hv.chipIndex)
                mixBool(hv.onReset)
                mixBool(hv.onSlider)
                mixBool(hv.onFloatAutoChip)
                mixInt(hv.stepperDir)
                mixBool(hv.onRetry)
                mixInt(hv.splitSide)
            }
            PaletteHover.SubtitleMoreFooter -> mixInt(4)
            PaletteHover.StoragePermAction -> mixInt(5)
            PaletteHover.ScreenMoreFooter -> mixInt(6)
            PaletteHover.ScreenPtWinFooter -> mixInt(7)
            PaletteHover.ScreenMultiScreenFooter -> mixInt(8)
        }

        if (isDreamaHost) {
            when (activeTab) {
                XrShared.PALETTE_TAB_3D -> {
                    mixInt(effectiveStrength.ordinal)
                    mixInt(global.depthLayer.ordinal)
                    mixInt(hostConvergencePct)
                    mixInt(hostDefaultConvergencePct)
                    mixInt(hostDepthSourceStatus.ordinal)
                    mixInt(hostDepthSourceDetail.hashCode())
                }
                XrShared.PALETTE_TAB_SCREEN -> {
                    mixBool(controllerModelOn)
                    mixBool(controllerHands)
                    mixInt(hostRoomEnvId)
                    mixInt(global.screenFovDeg.roundToInt())
                    mixInt((global.screenDistM * 100f).roundToInt())
                    mixInt(global.screenCurvaturePct)
                    mixBool(global.screenGiant)
                    mixInt(global.environment.ordinal)
                    mixInt(hostMultiScreenCount)
                    mixInt(hostExtraScreenFps)
                    mixBool(hostMultiScreenSupportedByMac)
                    mixInt(hostMacMaxExtraScreens)
                    mixInt(hostHeadsetMaxExtraScreens)
                    mixBool(hostMultiScreenApplying)
                    mixBool(hostMultiScreenAdding)
                    mixInt(hostMultiScreenPlacedCount)
                    mixBool(hostMultiScreenConfirmRearrange)
                    mixInt(hostMultiScreenDisabledReasonOverride?.hashCode() ?: 0)
                }
                XrShared.PALETTE_TAB_DANMAKU -> { // 舒适
                    mixInt(hostPictureBrightness)
                    mixInt(hostPictureContrast)
                    mixInt(hostPictureGamma)
                    mixInt(hostPictureSaturation)
                }
                XrShared.PALETTE_TAB_SUBTITLE -> { // 串流
                    mixInt(hostDepthAlign.ordinal)
                    mixBool(hostStatsOverlay)
                    mixInt(hostConnectionQuality.ordinal)
                    mixInt(hostConnectionSummary.hashCode())
                }
            }
            out[0] = h1
            out[1] = h2
            return
        }

        when (activeTab) {
            XrShared.PALETTE_TAB_3D -> {
                mixInt(effectiveStrength.ordinal)
                mixInt(effectiveSourceFormat.ordinal)
                mixInt(defaultSourceFormat.ordinal)
                mixInt(effectiveImmersiveLayout.ordinal)
                mixInt(defaultImmersiveLayout.ordinal)
                mixBool(immersiveActive)
                mixBool(global.immersiveOwnPass)
                mixInt(global.defaultStrength.ordinal)
                mixBool(global.floatAuto)
                mixInt(global.floatPct)
                mixInt(global.danmakuPosition.ordinal)
                mixBool(global.debugLiftInsideCap)
                mixInt((global.screenDistM * 100f).roundToInt())
                // B9: Hash only the displayed integer float % (not raw 10 Hz contentPhiDeg)
                // so Tab 0 never redraws at 10 Hz when the rendered text/slider is unchanged.
                mixInt(computeCurrentDepthBands().midPct.roundToInt())
                mixInt(global.depthLayer.ordinal)
            }
            XrShared.PALETTE_TAB_SCREEN -> {
                mixBool(immersiveActive)
                mixInt(effectiveImmersiveLayout.ordinal)
                for (r in ImmersiveComfortRow.entries) mixInt(global.immersiveComfort.steps(r))
                mixBool(controllerModelOn)
                mixBool(controllerHands)
                mixInt(global.screenFovDeg.roundToInt())
                mixInt((global.screenDistM * 100f).roundToInt())
                mixInt(global.screenCurvaturePct)
                mixBool(global.screenGiant)
                mixInt(global.environment.ordinal)
            }
            XrShared.PALETTE_TAB_DANMAKU -> {
                mixBool(global.danmakuOn)
                mixInt(global.danmakuPosition.ordinal)
                mixInt(global.danmakuArea.ordinal)
                mixInt(global.danmakuOpacityPct)
                mixInt((global.dmCrossOverhangDeg * 10f).roundToInt())
                mixInt((global.dmAboveOverhangDeg * 10f).roundToInt())
                mixInt((global.dmAboveGapDeg * 10f).roundToInt())
                mixInt(global.dmAboveRows)
                mixInt((global.dmBelowOverhangDeg * 10f).roundToInt())
                mixInt((global.dmBelowGapDeg * 10f).roundToInt())
                mixInt(global.dmBelowRows)
                mixInt(global.danmakuSize.ordinal)
                mixInt(global.danmakuSpeed.ordinal)
                mixInt(global.danmakuBlockMask)
                mixInt(global.screenFovDeg.roundToInt())
                // A9: Hash ONLY displayed zone layout values (effective position, clamp/fallback flags,
                // displayed width/gap/rows) — NOT raw screenCenterElevDeg — so dragging the screen
                // does not redraw the palette every frame unless displayed values actually change.
                val lay = computeCurrentZoneLayout()
                mixInt(lay.effectivePos.ordinal)
                mixInt(lay.clampMask)
                mixInt(lay.widthDeg.roundToInt())
                mixInt((lay.gapDeg * 10f).roundToInt())
                mixInt(lay.rows)
                mixInt(lay.minWidthDeg.roundToInt())
                mixInt(lay.maxWidthDeg.roundToInt())
                mixInt(global.environment.ordinal)
                mixInt((videoAspect * 100f).roundToInt())
                mixInt(dmZoneDragAxis)
            }
            XrShared.PALETTE_TAB_SUBTITLE -> {
                mixInt(subtitleTracks.size)
                mixInt(selectedSubtitleIndex)
                mixInt(selectedSubtitleTrack?.label?.hashCode() ?: 0)
                mixBool(selectedSubtitleIsBitmap)
                mixBool(selectedSubtitleIsUnsupported)
                mixInt(audioTracks.size)
                mixInt(selectedAudioIndex)
                mixInt(selectedAudioTrack?.label?.hashCode() ?: 0)
                mixInt(global.subtitleTextSize.ordinal)
                mixInt(global.subtitleBitmapScalePct)
                mixInt((global.subtitlePosDeg * 10f).roundToInt())
                mixInt(global.subtitlePosition.ordinal)
                mixInt(global.subtitleBackground.ordinal)
                mix(video.subtitleOffsetMs)
                mixBool(global.floatAuto)
                mixInt(global.floatAutoOffsetSteps)
                mixInt(global.floatFixedSteps)
                mixInt((global.screenDistM * 10f).roundToInt())
                mixInt(defaultSubtitleId?.hashCode() ?: 0)
                mixInt(defaultAudioId?.hashCode() ?: 0)
                mixBool(qualityLayout)
                if (qualityLayout) {
                    mixInt(quality.revision)
                }
            }
        }
        out[0] = h1
        out[1] = h2
    }

    /** Convenience 64-bit visual hash for tests. */
    fun renderHash(): Long {
        val buf = LongArray(2)
        computeRenderHash(buf)
        return buf[0] xor buf[1]
    }

    internal enum class RowControlKind { CHIPS, SLIDER, FLOAT_SLIDER, STEPPER, NONE }

    internal fun rowKind(tab: Int, page: Int, row: Int): RowControlKind {
        if (isDreamaHost) {
            return when (tab) {
                XrShared.PALETTE_TAB_3D -> when (row) {
                    0, 1 -> RowControlKind.CHIPS
                    2 -> RowControlKind.SLIDER
                    else -> RowControlKind.NONE
                }
                XrShared.PALETTE_TAB_SCREEN -> if (isHandModePage(page)) {
                    if (row == SCREEN_HAND_MODE_ROW || row == HOST_SCREEN_ROOM_ROW) RowControlKind.CHIPS
                    else RowControlKind.NONE
                } else if (isPtWindowPage(page)) {
                    if (row == SCREEN_PT_WIN_TOGGLE_ROW) RowControlKind.CHIPS else RowControlKind.NONE
                } else if (isMultiScreenPage(page)) {
                    when (row) {
                        SCREEN_MULTI_COUNT_ROW -> if (hostMultiScreenDisabledMessage == null) RowControlKind.STEPPER else RowControlKind.NONE
                        SCREEN_MULTI_FPS_ROW -> if (hostMultiScreenDisabledMessage == null) RowControlKind.CHIPS else RowControlKind.NONE
                        else -> RowControlKind.NONE
                    }
                } else when (row) {
                    0, 2 -> RowControlKind.SLIDER
                    1 -> RowControlKind.FLOAT_SLIDER
                    3 -> RowControlKind.CHIPS
                    else -> RowControlKind.NONE
                }
                XrShared.PALETTE_TAB_DANMAKU -> if (row in 0..3) RowControlKind.SLIDER else RowControlKind.NONE
                XrShared.PALETTE_TAB_SUBTITLE -> if (row == 0 || row == 1) RowControlKind.CHIPS else RowControlKind.NONE
                else -> RowControlKind.NONE
            }
        }
        return when (tab) {
        XrShared.PALETTE_TAB_3D -> when (row) {
            0, 1, 3 -> RowControlKind.CHIPS
            2 -> if (immersiveActive) RowControlKind.CHIPS else RowControlKind.FLOAT_SLIDER
            else -> RowControlKind.NONE
        }
        XrShared.PALETTE_TAB_SCREEN -> if (isHandModePage(page)) {
            if (row == SCREEN_HAND_MODE_ROW) RowControlKind.CHIPS else RowControlKind.NONE // [开] [关]
        } else if (isPtWindowPage(page)) {
            if (row == SCREEN_PT_WIN_TOGGLE_ROW) RowControlKind.CHIPS else RowControlKind.NONE
        } else if (immersiveActive) {
            if (ImmersiveComfortRow.at(page, row) != null) RowControlKind.SLIDER else RowControlKind.NONE
        } else when (row) {
            0, 2 -> RowControlKind.SLIDER
            1 -> RowControlKind.FLOAT_SLIDER // [巨幕] chip, then the distance track
            3 -> RowControlKind.CHIPS
            else -> RowControlKind.NONE
        }
        XrShared.PALETTE_TAB_DANMAKU -> if (danmakuGlUnavailable || danmakuLoadFailed) {
            RowControlKind.NONE
        } else when (page) {
            0 -> when (row) {
                0 -> RowControlKind.CHIPS
                1 -> if (danmakuSupported) RowControlKind.CHIPS else RowControlKind.NONE
                2 -> RowControlKind.SLIDER
                else -> RowControlKind.NONE
            }
            1 -> when (row) {
                0 -> if (global.danmakuPosition == DanmakuPosition.INSIDE || global.danmakuPosition == DanmakuPosition.SURROUND) RowControlKind.NONE else RowControlKind.SLIDER
                1 -> when (global.danmakuPosition) {
                    DanmakuPosition.CROSS, DanmakuPosition.INSIDE -> RowControlKind.CHIPS
                    DanmakuPosition.SURROUND -> RowControlKind.NONE
                    else -> RowControlKind.SLIDER
                }
                2 -> if (global.danmakuPosition == DanmakuPosition.ABOVE || global.danmakuPosition == DanmakuPosition.BELOW || global.danmakuPosition == DanmakuPosition.SURROUND) {
                    RowControlKind.SLIDER
                } else RowControlKind.NONE
                else -> RowControlKind.NONE
            }
            else -> when (row) {
                0, 1, 2 -> RowControlKind.CHIPS
                else -> RowControlKind.NONE
            }
        }
        XrShared.PALETTE_TAB_SUBTITLE -> if (subSlot(page, row) >= SubtitleTabLayout.EXTRA_BASE) {
            if (subSlot(page, row) == SubtitleTabLayout.QUALITY) RowControlKind.STEPPER else RowControlKind.NONE
        } else if (subSlot(page, row) / 4 == 0) {
            when (subSlot(page, row) % 4) {
                0 -> if (subtitleGlUnavailable) RowControlKind.NONE else RowControlKind.STEPPER
                1 -> RowControlKind.STEPPER
                2 -> if (subtitleGlUnavailable || subtitleLoadFailed || selectedSubtitleIsUnsupported) RowControlKind.NONE
                     else if (selectedSubtitleIsBitmap) RowControlKind.SLIDER
                     else RowControlKind.CHIPS
                3 -> RowControlKind.CHIPS
                else -> RowControlKind.NONE
            }
        } else {
            when (subSlot(page, row) % 4) {
                0 -> if (selectedSubtitleIsBitmap) RowControlKind.NONE else RowControlKind.CHIPS
                1 -> RowControlKind.SLIDER
                2 -> if (global.subtitlePosition == SubtitlePosition.INSIDE) {
                    RowControlKind.SLIDER
                } else RowControlKind.NONE
                else -> RowControlKind.NONE
            }
        }
        else -> RowControlKind.NONE
        }
    }

    internal fun chipCount(tab: Int, page: Int, row: Int): Int {
        if (isDreamaHost) {
            return when (tab) {
                XrShared.PALETTE_TAB_3D -> if (row == 0 || row == 1) 4 else 0
                XrShared.PALETTE_TAB_SCREEN -> if (isHandModePage(page)) {
                    when (row) {
                        SCREEN_HAND_MODE_ROW -> 2
                        HOST_SCREEN_ROOM_ROW -> DreamaHostPaletteStore.ROOM_ENV_IDS.size
                        else -> 0
                    }
                } else if (isPtWindowPage(page)) {
                    if (row == SCREEN_PT_WIN_TOGGLE_ROW) 2 else 0
                } else if (isMultiScreenPage(page)) {
                    if (row == SCREEN_MULTI_FPS_ROW && hostMultiScreenDisabledMessage == null) 2 else 0
                } else if (row == 3) 4 else 0
                XrShared.PALETTE_TAB_SUBTITLE -> if (row == 0 || row == 1) 2 else 0
                else -> 0
            }
        }
        return when (tab) {
        XrShared.PALETTE_TAB_3D -> when (row) {
            0 -> 4
            1 -> StereoSourceFormat.entries.size // 自动 / 左右 / 上下 / 180° / 360°
            3 -> if (immersiveActive) 2 else 4 // 标准 / 兼容, or the four 层次
            2 -> if (immersiveActive) ImmersiveLayout.entries.size else 0 // 单眼 / 左右 / 上下
            else -> 0
        }
        XrShared.PALETTE_TAB_SCREEN -> if (isHandModePage(page)) {
            if (row == SCREEN_HAND_MODE_ROW) 2 else 0
        } else if (isPtWindowPage(page)) {
            if (row == SCREEN_PT_WIN_TOGGLE_ROW) 2 else 0
        } else if (row == 3 && !immersiveActive) 4 else 0
        XrShared.PALETTE_TAB_DANMAKU -> when (page) {
            0 -> when (row) {
                0 -> DANMAKU_POS_CHIP_ORDER.size // 上方 / 下方 / 环绕 / 跨屏 / 屏内
                1 -> if (danmakuSupported) 2 else 0
                else -> 0
            }
            1 -> if (row == 1 && (global.danmakuPosition == DanmakuPosition.CROSS || global.danmakuPosition == DanmakuPosition.INSIDE)) 3 else 0
            else -> when (row) {
                0, 1 -> 3
                2 -> 4
                else -> 0
            }
        }
        XrShared.PALETTE_TAB_SUBTITLE -> if (subSlot(page, row) >= SubtitleTabLayout.EXTRA_BASE) {
            0
        } else if (subSlot(page, row) / 4 == 0) {
            when (subSlot(page, row) % 4) {
                2 -> if (!selectedSubtitleIsBitmap && !subtitleLoadFailed &&
                    !selectedSubtitleIsUnsupported && !subtitleGlUnavailable
                ) 3 else 0
                3 -> 2
                else -> 0
            }
        } else {
            if (subSlot(page, row) % 4 == 0 && !selectedSubtitleIsBitmap) 2 else 0
        }
        else -> 0
        }
    }

    companion object {
        const val SUBTITLE_OFF_ID = "__off__"
        const val FLOAT_STEP_DEG = 0.05f
        const val FLOAT_AUTO_MIN_STEPS = -2
        const val FLOAT_AUTO_MAX_STEPS = 6
        const val FLOAT_FIXED_MAX_STEPS = 12
        const val DEFAULT_FOV_DEG = 50f
        // How far off DEFAULT_FOV_DEG the size row shows its reset
        const val SIZE_RESET_TOL_DEG = 0.4f
        const val DEFAULT_DIST_M = 3.0f
        const val FULL_SBS_MIN_RATIO = 2.60f
        const val FULL_OU_MAX_RATIO = 1.25f

        /** F3 + Part B: Danmaku tab Row 0 chip order: 上方 / 下方 / 环绕 / 跨屏 / 屏内. */
        @JvmField
        val DANMAKU_POS_CHIP_ORDER: Array<DanmakuPosition> = arrayOf(
            DanmakuPosition.ABOVE,
            DanmakuPosition.BELOW,
            DanmakuPosition.SURROUND,
            DanmakuPosition.CROSS,
            DanmakuPosition.INSIDE,
        )

        /** Labels matching [DANMAKU_POS_CHIP_ORDER] in display order. */
        @JvmStatic
        fun danmakuPosChipLabels(s: PaletteStrings = PaletteStrings()): Array<String> = arrayOf(
            s.dmPosAbove,
            s.dmPosBelow,
            s.dmPosSurround,
            s.dmPosCross,
            s.dmPosInside,
        )

        @JvmStatic
        fun danmakuPositionFromChipIndex(chipIdx: Int): DanmakuPosition =
            DANMAKU_POS_CHIP_ORDER.getOrElse(chipIdx) { DanmakuPosition.ABOVE }

        @JvmStatic
        fun danmakuPositionToChipIndex(pos: DanmakuPosition): Int =
            DANMAKU_POS_CHIP_ORDER.indexOf(pos).takeIf { it >= 0 } ?: 0

        /** Effective per-eye display aspect (width / height), matching native paletteVideoHeightOverWidth. */
        @JvmStatic
        fun effectiveVideoAspect(videoW: Int, videoH: Int, format: StereoSourceFormat): Float {
            // A round picture has no screen: the subtitles and the bar go by a 16:9 panel nobody
            // sees, the one the renderer places them against (screenHOverW)
            if (videoW <= 0 || videoH <= 0 || format.isImmersive) return 16f / 9f
            val raw = videoW.toFloat() / videoH.toFloat()
            return when {
                format == StereoSourceFormat.SBS && raw >= FULL_SBS_MIN_RATIO -> raw * 0.5f
                format == StereoSourceFormat.OU && raw <= FULL_OU_MAX_RATIO -> raw * 2.0f
                else -> raw
            }
        }
        const val DEFAULT_DANMAKU_OPACITY = 80
        const val DEFAULT_SUB_BITMAP_SCALE = 100
        const val DEFAULT_SUB_POS_DEG = 2.0f
        const val DIST_LOG_STEP_RATIO = 1.05
        const val CHIP_GAP = XrShared.PALETTE_SEG_GAP.toFloat()
        const val CHIP_GAP_COMPACT = 6f

        /** Segment gap for a chip row; tightens from 8 px to 6 px on 5-chip rows so labels never truncate. */
        @JvmStatic
        fun chipGapForCount(count: Int): Float = if (count >= 5) CHIP_GAP_COMPACT else CHIP_GAP

        /** Computed chip width in palette texture pixels for `count` chips inside PALETTE_CTRL_W (592 px). */
        @JvmStatic
        fun chipWidthForCount(count: Int): Float {
            if (count <= 0) return 0f
            val gap = chipGapForCount(count)
            return (XrShared.PALETTE_CTRL_W.toFloat() - gap * (count - 1)) / count
        }
        const val STEPPER_BTN_W = 84f
        const val RETRY_BTN_LOCAL_X = 636f
        const val RETRY_BTN_W = 180f
        const val SUB_MORE_FOOTER_Y0 = 714f
        const val SUB_MORE_FOOTER_Y1 = 764f
        const val STORAGE_PERM_BTN_X0 = 804f
        const val STORAGE_PERM_BTN_X1 = 984f
        // 屏幕 tab page 0: 「多屏 ›」 (Dreama Host), 「透视键盘区 ›」, and 「手模式 ›」 footer links
        const val SCREEN_MULTI_BTN_X0 = 408f
        const val SCREEN_MULTI_BTN_X1 = 552f
        const val SCREEN_MULTI_BTN_NO_PT_X0 = 648f
        const val SCREEN_MULTI_BTN_NO_PT_X1 = 792f
        const val SCREEN_PT_WIN_BTN_X0 = 564f
        const val SCREEN_PT_WIN_BTN_X1 = 792f
        const val SCREEN_MORE_BTN_X0 = 804f
        const val SCREEN_MORE_BTN_X1 = 984f
        /** The 屏幕 tab's second page and its one row: 「手模式」 [开] [关]. */
        const val SCREEN_PAGE_HAND_MODE = 1
        const val SCREEN_HAND_MODE_ROW = 0
        /** The 屏幕 tab's passthrough keyboard window page (hidden when ALPHA_BLEND is unavailable). */
        const val SCREEN_PAGE_PT_WINDOW = 2
        const val SCREEN_PT_WIN_TOGGLE_ROW = 0
        const val SCREEN_PT_WIN_ACTION_ROW = 1
        /** Dreama Host 屏幕 tab's multi-screen virtual displays page (「多屏」). */
        const val SCREEN_PAGE_MULTI_SCREEN = 3
        const val SCREEN_MULTI_COUNT_ROW = 0
        const val SCREEN_MULTI_FPS_ROW = 1
        const val SCREEN_MULTI_REARRANGE_ROW = 2
        const val SCREEN_MULTI_INFO_ROW = 2
        /** Dreama Host 屏幕 page 1 row 2: 「影院房间」 (家庭影院 / 巨幕影厅 / 霓虹空间). */
        const val HOST_SCREEN_ROOM_ROW = 2
        /** Dreama Host 串流 tab row 3: full-width 「断开连接」 action button. */
        const val HOST_DISCONNECT_ROW = 3
        /** Round the viewer, the 舒适 tab's 「手模式」 page: after its two pages of sliders. */
        const val COMFORT_PAGE_HAND_MODE = ImmersiveComfortRow.PAGE_COUNT

        val TAB_X = floatArrayOf(
            XrShared.PALETTE_TAB0_X.toFloat(),
            XrShared.PALETTE_TAB1_X.toFloat(),
            XrShared.PALETTE_TAB2_X.toFloat(),
            XrShared.PALETTE_TAB3_X.toFloat(),
        )
        val TAB_W = floatArrayOf(
            XrShared.PALETTE_TAB0_W.toFloat(),
            XrShared.PALETTE_TAB1_W.toFloat(),
            XrShared.PALETTE_TAB2_W.toFloat(),
            XrShared.PALETTE_TAB3_W.toFloat(),
        )

        private val FOV_DETENTS = floatArrayOf(40f, 50f, 62f, 80f)
        // 1.2 (the comfort line), 2, 3, 5 m: the native stick detents
        private val DIST_DETENTS = ScreenReadout.DIST_DETENTS

        fun isFovDetent(fov: Float): Boolean = FOV_DETENTS.any { abs(fov - it) <= 0.5f }
        fun isDistDetent(dist: Float): Boolean = DIST_DETENTS.any { abs(dist - it) <= 0.05f }

        fun snapFovDetent(fov: Float): Float =
            FOV_DETENTS.firstOrNull { abs(fov - it) <= 1.2f } ?: fov

        fun snapDistDetent(dist: Float): Float =
            DIST_DETENTS.firstOrNull { abs(dist - it) / it <= 0.03f } ?: dist

        /** Stereoscopic pop-out distance in cm in front of screen for horizontal disparity angle deg (IPD = 6.3 cm). */
        fun popOutCm(deg: Float, distM: Float): Int {
            if (deg <= 0.001f || distM <= 0.1f) return 0
            val rad = Math.toRadians(deg.toDouble())
            val sepM = 2.0 * distM * tan(rad * 0.5)
            val ipdM = 0.063
            val deltaZ = distM * sepM / (ipdM + sepM)
            return (deltaZ * 100.0).roundToInt().coerceAtLeast(1)
        }

        fun sliderFrac(localX: Float): Float =
            ((localX - XrShared.PALETTE_SLIDER_OFFSET_X) / XrShared.PALETTE_SLIDER_W.toFloat())
                .coerceIn(0f, 1f)

        fun floatSliderFrac(localX: Float): Float =
            ((localX - XrShared.PALETTE_FLOAT_SLIDER_OFFSET_X) / XrShared.PALETTE_FLOAT_SLIDER_W.toFloat())
                .coerceIn(0f, 1f)

        fun hitChipIndex(localX: Float, count: Int): Int {
            if (count <= 0) return -1
            val start = XrShared.PALETTE_CTRL_OFFSET_X.toFloat()
            val gap = chipGapForCount(count)
            val chipW = chipWidthForCount(count)
            for (i in 0 until count) {
                val x0 = start + i * (chipW + gap)
                if (localX >= x0 && localX <= x0 + chipW) return i
            }
            return -1
        }

        fun logDistFraction(distM: Float): Float = ScreenReadout.distNorm(distM)

        private fun merge(a: PaletteActionResult, b: PaletteActionResult): PaletteActionResult =
            PaletteActionResult(
                changed = a.changed || b.changed,
                stereoChanged = a.stereoChanged || b.stereoChanged,
                sourceFormatChanged = a.sourceFormatChanged || b.sourceFormatChanged,
                screenChanged = a.screenChanged || b.screenChanged,
                screenGiantChanged = a.screenGiantChanged || b.screenGiantChanged,
                immersiveComfortChanged = a.immersiveComfortChanged || b.immersiveComfortChanged,
                environmentChanged = a.environmentChanged || b.environmentChanged,
                danmakuChanged = a.danmakuChanged || b.danmakuChanged,
                danmakuRetryRequested = a.danmakuRetryRequested || b.danmakuRetryRequested,
                floatOrLayerChanged = a.floatOrLayerChanged || b.floatOrLayerChanged,
                subtitleTrackChanged = a.subtitleTrackChanged || b.subtitleTrackChanged,
                audioTrackChanged = a.audioTrackChanged || b.audioTrackChanged,
                subtitleStyleChanged = a.subtitleStyleChanged || b.subtitleStyleChanged,
                subtitleRetryRequested = a.subtitleRetryRequested || b.subtitleRetryRequested,
                openAllFilesSettingsRequested = a.openAllFilesSettingsRequested || b.openAllFilesSettingsRequested,
                hapticKind = if (b.hapticKind != XrShared.PALETTE_HAPTIC_NONE) b.hapticKind else a.hapticKind,
                clickSound = a.clickSound || b.clickSound,
                toastMessage = b.toastMessage ?: a.toastMessage,
                saveVideoOverrides = a.saveVideoOverrides || b.saveVideoOverrides,
                saveGlobalSettings = a.saveGlobalSettings || b.saveGlobalSettings,
                qualityRequestId = b.qualityRequestId ?: a.qualityRequestId,
                handModeChanged = a.handModeChanged || b.handModeChanged,
                pictureChanged = a.pictureChanged || b.pictureChanged,
                depthAlignChanged = a.depthAlignChanged || b.depthAlignChanged,
                statsOverlayChanged = a.statsOverlayChanged || b.statsOverlayChanged,
                disconnectRequested = a.disconnectRequested || b.disconnectRequested,
                ptWindowToggleChanged = a.ptWindowToggleChanged || b.ptWindowToggleChanged,
                ptWindowEditCommand = if (b.ptWindowEditCommand != XrShared.PT_WIN_EDIT_CMD_NONE) {
                    b.ptWindowEditCommand
                } else {
                    a.ptWindowEditCommand
                },
                multiScreenChanged = a.multiScreenChanged || b.multiScreenChanged,
                extraScreenFpsChanged = a.extraScreenFpsChanged || b.extraScreenFpsChanged,
                multiScreenRearrangeRequested = a.multiScreenRearrangeRequested || b.multiScreenRearrangeRequested,
            )
    }
}

/** Native stereo uniforms computed from [PaletteController]. */
data class StereoRenderParams(
    val on: Boolean,
    val separation: Float,
    val convergence: Float,
    val depthLocal: Float,
    val sourceFormat: StereoSourceFormat,
)
