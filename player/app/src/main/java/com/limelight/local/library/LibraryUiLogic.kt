package com.limelight.local.library

import com.limelight.local.media.ContainerSupport
import com.limelight.local.media.WatchProgress
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.channels.Channel
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import org.json.JSONArray
import java.util.Locale
import kotlin.math.abs

/**
 * Pure-Kotlin presentation & selection rules for the merged P4 Library and Movie/Series Detail
 * screens (`docs/specs/09-infuse-home.md` P4, `design-opus/ux-spec.md` §3.2–§3.4, §5.1).
 *
 * Kept completely free of Compose/Android UI dependencies so every priority rule, boundary case,
 * and deduplication contract is verified directly on JVM.
 */

enum class LibraryTab(val prefValue: String) {
    MOVIES("movies"),
    SERIES("series"),
    OTHER("other"),
    SOURCES("sources");

    companion object {
        fun fromPref(raw: String?): LibraryTab =
            entries.firstOrNull { it.prefValue == raw } ?: MOVIES
    }
}

enum class LibrarySortOrder(val prefValue: String) {
    RECENT_ADDED("recent"),
    NAME("name"),
    YEAR("year"),
    RATING("rating");

    companion object {
        fun fromPref(raw: String?): LibrarySortOrder =
            entries.firstOrNull { it.prefValue == raw } ?: RECENT_ADDED

        fun supportedFor(tab: LibraryTab): List<LibrarySortOrder> = when (tab) {
            LibraryTab.OTHER -> listOf(RECENT_ADDED, NAME, YEAR)
            LibraryTab.MOVIES, LibraryTab.SERIES, LibraryTab.SOURCES -> entries
        }
    }
}

/**
 * Deterministic generated-poster palette (`09-infuse-home.md` §5.1, `ux-spec.md` §3.10.4):
 * 8 dark tints picked from `titleKey` (or file key for other videos) hash so the same item always
 * keeps the same calm dark color across sessions and never flashes between colors.
 */
object GeneratedPosterSpec {
    val TINT_HEXES: List<Long> = listOf(
        0xFF2A3038L,
        0xFF33292FL,
        0xFF2A332EL,
        0xFF363028L,
        0xFF2B2F3BL,
        0xFF352A2AL,
        0xFF2E3328L,
        0xFF28323AL,
    )

    fun tintColorHex(seedKey: String): Long =
        TINT_HEXES[Math.floorMod(seedKey.hashCode(), TINT_HEXES.size)]

    /** Extracts the single background watermark glyph (first letter/digit/CJK code point). */
    fun monogram(title: String): String {
        val trimmed = title.trim()
        if (trimmed.isEmpty()) return ""
        var i = 0
        while (i < trimmed.length) {
            val cp = trimmed.codePointAt(i)
            if (Character.isLetterOrDigit(cp)) {
                val s = String(Character.toChars(cp))
                return if (cp in 'a'.code..'z'.code) s.uppercase(Locale.ROOT) else s
            }
            i += Character.charCount(cp)
        }
        val firstCp = trimmed.codePointAt(0)
        return String(Character.toChars(firstCp))
    }
}

/**
 * Lossless serialization of `(sourceId, itemId)` for `title_prefs.preferredFile`.
 * Uses length-prefixed `"<len>:<sourceId>:<itemId>"` so WebDAV paths starting with `/` and
 * plugin IDs containing `:` never collide; also reads legacy `"<sourceId>/<itemId>"`.
 */
object FileKeyCodec {
    fun encode(sourceId: String, itemId: String): String =
        "${sourceId.length}:$sourceId:$itemId"

    fun decode(raw: String?): Pair<String, String>? {
        if (raw.isNullOrEmpty()) return null
        val firstColon = raw.indexOf(':')
        if (firstColon > 0) {
            val len = raw.substring(0, firstColon).toIntOrNull()
            if (len != null && len > 0) {
                val sepIdx = firstColon + 1 + len
                if (sepIdx < raw.length && raw[sepIdx] == ':') {
                    val src = raw.substring(firstColon + 1, sepIdx)
                    val item = raw.substring(sepIdx + 1)
                    if (src.isNotEmpty() && item.isNotEmpty()) {
                        return src to item
                    }
                }
            }
        }
        val slash = raw.indexOf('/')
        if (slash > 0 && slash < raw.length - 1) {
            return raw.substring(0, slash) to raw.substring(slash + 1)
        }
        return null
    }
}

/** Shared watched / resumable rules matching `WatchProgress` (30s start, max(60s, 5%) tail). */
object LibraryWatchState {
    const val SWITCH_DURATION_TOLERANCE = 0.02

    fun isResumable(progress: WatchProgress?): Boolean = progress != null && progress.resumable

    /**
     * Exact spec watched rule (`docs/specs/09-infuse-home.md` §3.11.2 & line 80):
     * watched iff `positionMs >= durationMs` (100% / marked watched), OR
     * `positionMs >= 30 s` AND `remaining < max(60 s, 5%)` (strictly `<`, mutually exclusive with `resumable`).
     */
    fun isWatched(progress: WatchProgress?): Boolean {
        if (progress == null || progress.durationMs <= 0L || progress.positionMs <= 0L) return false
        if (progress.positionMs >= progress.durationMs) return true
        if (progress.positionMs < WatchProgress.MIN_RESUME_MS) return false
        val remaining = (progress.durationMs - progress.positionMs).coerceAtLeast(0L)
        val tailThreshold = maxOf(WatchProgress.MIN_LEFT_MS, progress.durationMs / 20L)
        return remaining < tailThreshold
    }

    fun progressFraction(progress: WatchProgress?): Float {
        if (progress == null || progress.durationMs <= 0L) return 0f
        return (progress.positionMs.toFloat() / progress.durationMs.toFloat()).coerceIn(0f, 1f)
    }

    fun fallbackDurationMsForMarkWatched(file: LibraryFileEntity, titleRuntimeMin: Int? = null): Long =
        file.durationMs?.takeIf { it > 0L }
            ?: titleRuntimeMin?.takeIf { it > 0 }?.let { it * 60_000L }
            ?: DEFAULT_MARK_WATCHED_DURATION_MS

    private const val DEFAULT_MARK_WATCHED_DURATION_MS = 3_600_000L
}

/**
 * Movie multi-version ordering, default version selection, offline fallback selection, and the
 * `< 2%` duration carry-over rule when switching versions (`09-infuse-home.md` §3.3).
 */
object LibraryVersionSelector {

    fun sortVersions(
        files: List<LibraryFileEntity>,
        sourceOrder: List<String>,
        unavailableSourceIds: Set<String> = emptySet(),
    ): List<LibraryFileEntity> {
        val rankBySource = sourceOrder.withIndex().associate { it.value to it.index }
        return files.sortedWith(
            compareBy<LibraryFileEntity>(
                // A format the player cannot open goes last, even behind an offline copy
                { if (isUnsupported(it)) 1 else 0 },
                { if (it.sourceId in unavailableSourceIds) 1 else 0 },
                { rankBySource[it.sourceId] ?: Int.MAX_VALUE },
                { it.part ?: Int.MAX_VALUE },
                { -(it.height ?: 0) },
                { -it.sizeBytes },
                { it.fileName.lowercase(Locale.ROOT) },
                { it.itemId },
            ),
        )
    }

    /**
     * Picks the default movie version in strict spec priority, excluding offline sources whenever
     * at least one reachable version exists (falling back to all versions only when every source
     * is offline so the user still sees the preferred version and gets an inline error on play):
     * 1. User's last explicitly chosen version (`prefs.preferredFile`) if active (and reachable when online copies exist).
     * 2. Most recently watched file (`WatchProgress.updatedAt DESC`).
     * 3. Source order (`sourceOrder`).
     * 4. Highest resolution (`height DESC`, then `sizeBytes DESC`, `part ASC`).
     */
    fun pickDefaultVersion(
        files: List<LibraryFileEntity>,
        prefs: TitlePrefsEntity?,
        progressByFile: Map<Pair<String, String>, WatchProgress>,
        sourceOrder: List<String>,
        unavailableSourceIds: Set<String> = emptySet(),
    ): LibraryFileEntity? {
        if (files.isEmpty()) return null
        val reachable = files.filter { it.sourceId !in unavailableSourceIds }
        // Never a version whose format cannot play while one that can exists
        val pool = reachable.ifEmpty { files }.let { p -> p.filter { !isUnsupported(it) }.ifEmpty { p } }
        val preferredPair = FileKeyCodec.decode(prefs?.preferredFile)
        if (preferredPair != null) {
            pool.firstOrNull { it.sourceId == preferredPair.first && it.itemId == preferredPair.second }
                ?.let { return it }
        }
        val mostRecentPlayed = pool
            .mapNotNull { f -> progressByFile[f.sourceId to f.itemId]?.let { f to it } }
            .maxWithOrNull(
                compareBy<Pair<LibraryFileEntity, WatchProgress>>(
                    { it.second.updatedAt },
                    { it.first.height ?: 0 },
                    { it.first.sizeBytes },
                ),
            )
            ?.first
        if (mostRecentPlayed != null) return mostRecentPlayed
        return sortVersions(pool, sourceOrder, unavailableSourceIds).first()
    }

    /**
     * Finds the best reachable alternate version when [current] fails to play (§3.3 "这个版本不能播").
     */
    fun pickFallbackVersion(
        current: LibraryFileEntity,
        files: List<LibraryFileEntity>,
        sourceOrder: List<String>,
        unavailableSourceIds: Set<String>,
    ): LibraryFileEntity? = sortVersions(files, sourceOrder)
        .firstOrNull { f ->
            (f.sourceId != current.sourceId || f.itemId != current.itemId) &&
                f.sourceId !in unavailableSourceIds &&
                !isUnsupported(f)
        }

    /** The file's container is one the player lists but cannot open (RMVB, WMV, ISO…). */
    fun isUnsupported(file: LibraryFileEntity): Boolean = ContainerSupport.unsupportedFormat(file.fileName) != null

    /**
     * True iff both versions have known positive durations and their relative duration difference
     * is strictly less than 2% (`abs(d1 - d2) / max(d1, d2) < 0.02`).
     */
    fun areDurationsWithinTwoPercent(
        fromFile: LibraryFileEntity,
        fromProgress: WatchProgress?,
        toFile: LibraryFileEntity,
        toProgress: WatchProgress?,
    ): Boolean {
        val d1 = effectiveDurationMs(fromFile, fromProgress) ?: return false
        val d2 = effectiveDurationMs(toFile, toProgress) ?: return false
        val maxDur = maxOf(d1, d2)
        if (maxDur <= 0L) return false
        return abs(d1 - d2).toDouble() / maxDur.toDouble() < LibraryWatchState.SWITCH_DURATION_TOLERANCE
    }

    /**
     * Computes the playback start position when switching from [fromFile] to [toFile]:
     * - If [fromProgress] is resumable AND durations differ by strictly `< 2%`, carries over
     *   `fromProgress.positionMs` (clamped inside `[0, toDuration - 1s]`).
     * - Otherwise uses [toProgress]'s own resumable position, or `0L` to start from the beginning.
     */
    fun computeSwitchResumePositionMs(
        fromFile: LibraryFileEntity,
        fromProgress: WatchProgress?,
        toFile: LibraryFileEntity,
        toProgress: WatchProgress?,
    ): Long {
        if (fromProgress != null && fromProgress.resumable &&
            areDurationsWithinTwoPercent(fromFile, fromProgress, toFile, toProgress)
        ) {
            val targetDur = effectiveDurationMs(toFile, toProgress)
            if (targetDur != null && targetDur > 0L) {
                return fromProgress.positionMs.coerceIn(0L, (targetDur - 1_000L).coerceAtLeast(0L))
            }
            return fromProgress.positionMs.coerceAtLeast(0L)
        }
        return if (toProgress != null && toProgress.resumable) toProgress.positionMs else 0L
    }

    private fun effectiveDurationMs(file: LibraryFileEntity, progress: WatchProgress?): Long? =
        file.durationMs?.takeIf { it > 0L } ?: progress?.durationMs?.takeIf { it > 0L }
}

/** One source participating in a merged series (`series.html#source`). */
data class SeriesSourceSummary(
    val sourceId: String,
    val seasonNumbers: List<Int>,
    val uniqueEpisodeCount: Int,
    val maxHeight: Int?,
    val isReachable: Boolean,
)

/** One owned episode inside a merged series season. */
data class ResolvedEpisode(
    val seasonNumber: Int,
    val episodeNumber: Int,
    val episodeEnd: Int?,
    val file: LibraryFileEntity,
    val meta: TitleEpisodeEntity?,
    val progress: WatchProgress?,
    val isWatched: Boolean,
    val isResumable: Boolean,
    val alternateFiles: List<LibraryFileEntity>,
    val unnumberedIndex: Int? = null,
) {
    val stableKey: String
        get() = if (unnumberedIndex != null) {
            "s${seasonNumber}u$unnumberedIndex:${file.sourceId}:${file.itemId}"
        } else {
            "s${seasonNumber}e$episodeNumber:${file.sourceId}:${file.itemId}"
        }
}

/** One season that has at least one owned episode. */
data class ResolvedSeason(
    val seasonNumber: Int,
    val name: String?,
    val episodes: List<ResolvedEpisode>,
    val tmdbEpisodeCount: Int?,
) {
    val ownedCount: Int get() = episodes.size
}

enum class SeriesTargetAction { RESUME, PLAY_NEXT, PLAY_FIRST }

data class ResolvedSeriesTarget(
    val action: SeriesTargetAction,
    val seasonNumber: Int,
    val episode: ResolvedEpisode,
    val resumePositionMs: Long,
)

data class ResolvedSeriesState(
    val availableSources: List<SeriesSourceSummary>,
    val effectivePreferredSourceId: String?,
    val seasons: List<ResolvedSeason>,
    val initialSeasonNumber: Int?,
    val primaryTarget: ResolvedSeriesTarget?,
) {
    val hasMultipleSources: Boolean get() = availableSources.size > 1

    fun season(seasonNumber: Int): ResolvedSeason? =
        seasons.firstOrNull { it.seasonNumber == seasonNumber }

    /**
     * One-shot horizontal auto-scroll index for [seasonNumber]: positions the next/resumable
     * episode at index 1 so 1 watched episode peeks in from the left (`series.html`).
     */
    fun initialScrollIndexFor(seasonNumber: Int): Int {
        val s = season(seasonNumber) ?: return 0
        if (s.episodes.isEmpty()) return 0
        val targetIdx = if (primaryTarget != null && primaryTarget.seasonNumber == seasonNumber) {
            s.episodes.indexOfFirst { it.stableKey == primaryTarget.episode.stableKey }
        } else {
            val resumableIdx = s.episodes.indexOfFirst { it.isResumable }
            if (resumableIdx >= 0) {
                resumableIdx
            } else {
                val lastWatchedIdx = s.episodes.indexOfLast { it.isWatched }
                when {
                    lastWatchedIdx in 0 until s.episodes.lastIndex -> lastWatchedIdx + 1
                    else -> 0
                }
            }
        }
        return if (targetIdx > 0) targetIdx - 1 else 0
    }
}

/**
 * Resolves a multi-source series from Room rows ONLY (`09-infuse-home.md` §3.4 & `series.html`):
 * - Regular seasons ascending (`1, 2, ...`), Specials (`season == 0`) last.
 * - Only owned episodes appear; missing episodes are filled from other sources automatically.
 * - Preferred source wins when it owns the episode; within one source, highest resolution wins.
 * - Primary CTA resumes the latest in-progress episode, or advances to the next owned regular
 *   episode after the latest watched regular episode (never rolling automatically into Specials).
 */
object LibrarySeriesResolver {

    fun resolve(
        files: List<LibraryFileEntity>,
        seasonsMeta: List<TitleSeasonEntity>,
        episodesMeta: List<TitleEpisodeEntity>,
        prefs: TitlePrefsEntity?,
        progressByFile: Map<Pair<String, String>, WatchProgress>,
        sourceOrder: List<String>,
        unavailableSourceIds: Set<String> = emptySet(),
    ): ResolvedSeriesState {
        if (files.isEmpty()) {
            return ResolvedSeriesState(
                availableSources = emptyList(),
                effectivePreferredSourceId = null,
                seasons = emptyList(),
                initialSeasonNumber = null,
                primaryTarget = null,
            )
        }

        val rankBySource = sourceOrder.withIndex().associate { it.value to it.index }
        val seasonComparator = Comparator<Int> { a, b ->
            when {
                a == b -> 0
                a == 0 -> 1
                b == 0 -> -1
                else -> a.compareTo(b)
            }
        }

        val bySource = files.groupBy { it.sourceId }
        val sortedSourceIds = bySource.keys.sortedWith(
            compareBy<String>({ rankBySource[it] ?: Int.MAX_VALUE }, { it }),
        )
        val availableSources = sortedSourceIds.map { sid ->
            val srcFiles = bySource[sid].orEmpty()
            val seasonNums = srcFiles.map { it.season ?: 1 }.distinct().sortedWith(seasonComparator)
            val numberedSlots = srcFiles.filter { (it.episode ?: 0) > 0 }
                .map { (it.season ?: 1) to it.episode!! }
                .distinct()
                .size
            val unnumberedCount = srcFiles.count { (it.episode ?: 0) <= 0 }
            val maxHeight = srcFiles.mapNotNull { it.height?.takeIf { h -> h > 0 } }.maxOrNull()
            SeriesSourceSummary(
                sourceId = sid,
                seasonNumbers = seasonNums,
                uniqueEpisodeCount = numberedSlots + unnumberedCount,
                maxHeight = maxHeight,
                isReachable = sid !in unavailableSourceIds,
            )
        }

        // Prefer reachable preferred source -> any reachable source -> preferred offline -> first offline
        val prefSourceId = prefs?.preferredSourceId
        val effectivePreferredSourceId = availableSources
            .firstOrNull { it.sourceId == prefSourceId && it.isReachable }?.sourceId
            ?: availableSources.firstOrNull { it.isReachable }?.sourceId
            ?: availableSources.firstOrNull { it.sourceId == prefSourceId }?.sourceId
            ?: availableSources.firstOrNull()?.sourceId

        val seasonMetaByNum = seasonsMeta.associateBy { it.season }
        val epMetaByKey = episodesMeta.associateBy { it.season to it.episode }

        val groupedBySeason = files.groupBy { it.season ?: 1 }
        val sortedSeasonNumbers = groupedBySeason.keys.sortedWith(seasonComparator)

        val resolvedSeasons = sortedSeasonNumbers.map { seasonNum ->
            val seasonFiles = groupedBySeason[seasonNum].orEmpty()
            val numberedFiles = seasonFiles.filter { (it.episode ?: 0) > 0 }
            val unnumberedFiles = seasonFiles.filter { (it.episode ?: 0) <= 0 }
                .sortedWith(
                    compareBy<LibraryFileEntity>(
                        { if (it.sourceId in unavailableSourceIds) 1 else 0 },
                        { it.fileName.lowercase(Locale.ROOT) },
                        { it.itemId },
                    ),
                )

            val byEp = numberedFiles.groupBy { it.episode!! }
            val sortedEpNums = byEp.keys.sorted()
            val episodes = ArrayList<ResolvedEpisode>(sortedEpNums.size + unnumberedFiles.size)
            for (epNum in sortedEpNums) {
                val candidates = byEp[epNum].orEmpty()
                val chosen = chooseEpisodeFile(candidates, effectivePreferredSourceId, rankBySource, unavailableSourceIds)
                val alternates = candidates.filter { it !== chosen }
                // Judge watched/resumable state by the single latest WatchProgress across ALL versions
                // of this episode slot (matching Home SQL & UpNextResolver; tie on updatedAt favors watched).
                val latestEntry = candidates
                    .mapNotNull { f -> progressByFile[f.sourceId to f.itemId]?.let { f to it } }
                    .maxWithOrNull(
                        compareBy<Pair<LibraryFileEntity, WatchProgress>>(
                            { it.second.updatedAt },
                            { if (LibraryWatchState.isWatched(it.second)) 1 else 0 },
                            { if (it.first === chosen) 1 else 0 },
                        ),
                    )
                val effectiveProgress = latestEntry?.let { (progFile, prog) ->
                    when {
                        progFile === chosen -> prog
                        LibraryWatchState.isWatched(prog) -> prog
                        LibraryWatchState.isResumable(prog) &&
                            LibraryVersionSelector.areDurationsWithinTwoPercent(progFile, prog, chosen, null) -> prog
                        else -> null
                    }
                }
                episodes += ResolvedEpisode(
                    seasonNumber = seasonNum,
                    episodeNumber = epNum,
                    episodeEnd = chosen.episodeEnd,
                    file = chosen,
                    meta = epMetaByKey[seasonNum to epNum],
                    progress = effectiveProgress,
                    isWatched = LibraryWatchState.isWatched(effectiveProgress),
                    isResumable = LibraryWatchState.isResumable(effectiveProgress),
                    alternateFiles = alternates,
                    unnumberedIndex = null,
                )
            }
            // Keep unnumbered files as distinct cards sorted by filename instead of collapsing them into ep 0.
            unnumberedFiles.forEachIndexed { idx, file ->
                val prog = progressByFile[file.sourceId to file.itemId]
                episodes += ResolvedEpisode(
                    seasonNumber = seasonNum,
                    episodeNumber = 0,
                    episodeEnd = null,
                    file = file,
                    meta = null,
                    progress = prog,
                    isWatched = LibraryWatchState.isWatched(prog),
                    isResumable = LibraryWatchState.isResumable(prog),
                    alternateFiles = emptyList(),
                    unnumberedIndex = idx,
                )
            }
            val meta = seasonMetaByNum[seasonNum]
            val tmdbTotal = meta?.episodeCount?.takeIf { it > 0 && it >= episodes.size }
            ResolvedSeason(
                seasonNumber = seasonNum,
                name = meta?.name?.takeIf { it.isNotBlank() },
                episodes = episodes,
                tmdbEpisodeCount = tmdbTotal,
            )
        }

        val regularSeasons = resolvedSeasons.filter { it.seasonNumber > 0 }
        val targetPool = regularSeasons.ifEmpty { resolvedSeasons }
        val primaryTarget = pickPrimaryTarget(targetPool)
        val initialSeason = primaryTarget?.seasonNumber
            ?: targetPool.firstOrNull()?.seasonNumber

        return ResolvedSeriesState(
            availableSources = availableSources,
            effectivePreferredSourceId = effectivePreferredSourceId,
            seasons = resolvedSeasons,
            initialSeasonNumber = initialSeason,
            primaryTarget = primaryTarget,
        )
    }

    private fun chooseEpisodeFile(
        candidates: List<LibraryFileEntity>,
        preferredSourceId: String?,
        rankBySource: Map<String, Int>,
        unavailableSourceIds: Set<String>,
    ): LibraryFileEntity {
        return candidates.sortedWith(
            compareBy<LibraryFileEntity>(
                { if (it.sourceId in unavailableSourceIds) 1 else 0 },
                { if (it.sourceId == preferredSourceId) 0 else 1 },
                { rankBySource[it.sourceId] ?: Int.MAX_VALUE },
                { -(it.height ?: 0) },
                { -it.sizeBytes },
                { it.fileName.lowercase(Locale.ROOT) },
                { it.itemId },
            ),
        ).first()
    }

    private fun pickPrimaryTarget(seasons: List<ResolvedSeason>): ResolvedSeriesTarget? {
        val flat = seasons.flatMap { s -> s.episodes.map { s.seasonNumber to it } }
        if (flat.isEmpty()) return null

        // Most recently interacted episode across regular seasons (resume or advance to next)
        val latestWithProgress = flat
            .filter { (_, ep) -> ep.progress != null }
            .maxByOrNull { (_, ep) -> ep.progress!!.updatedAt }

        if (latestWithProgress != null) {
            val (sNum, ep) = latestWithProgress
            val prog = ep.progress!!
            if (ep.isResumable) {
                return ResolvedSeriesTarget(
                    action = SeriesTargetAction.RESUME,
                    seasonNumber = sNum,
                    episode = ep,
                    resumePositionMs = prog.positionMs,
                )
            }
            if (ep.isWatched) {
                val idx = flat.indexOfFirst { (sn, e) ->
                    sn == sNum && e.stableKey == ep.stableKey
                }
                if (idx >= 0 && idx < flat.lastIndex) {
                    val (nextSeason, nextEp) = flat[idx + 1]
                    return ResolvedSeriesTarget(
                        action = if (nextEp.isResumable) SeriesTargetAction.RESUME else SeriesTargetAction.PLAY_NEXT,
                        seasonNumber = nextSeason,
                        episode = nextEp,
                        resumePositionMs = if (nextEp.isResumable) nextEp.progress!!.positionMs else 0L,
                    )
                }
            }
        }

        // Fall back to first resumable episode if any, else first episode of first season
        flat.firstOrNull { (_, ep) -> ep.isResumable }?.let { (sNum, ep) ->
            return ResolvedSeriesTarget(
                action = SeriesTargetAction.RESUME,
                seasonNumber = sNum,
                episode = ep,
                resumePositionMs = ep.progress!!.positionMs,
            )
        }
        val (firstSeason, firstEp) = flat.first()
        return ResolvedSeriesTarget(
            action = SeriesTargetAction.PLAY_FIRST,
            seasonNumber = firstSeason,
            episode = firstEp,
            resumePositionMs = 0L,
        )
    }
}

/** Confidence badge threshold (`09-infuse-home.md` §3.10.2: `0.60 <= confidence < 0.85` & unlocked & not USER). */
object LibraryConfidence {
    const val MIN_MATCH_CONFIDENCE = 0.60f
    const val HIGH_CONFIDENCE = 0.85f

    fun isLowConfidence(file: LibraryFileEntity): Boolean =
        !file.locked &&
            file.matchSource != MatchSource.USER.name &&
            file.matchState == MatchState.MATCHED.name &&
            file.confidence >= MIN_MATCH_CONFIDENCE &&
            file.confidence < HIGH_CONFIDENCE

    fun anyLowConfidence(files: List<LibraryFileEntity>): Boolean =
        files.any(::isLowConfidence)
}

/** Rating visibility rule (`09-infuse-home.md`: hide rating when `< 20` votes). */
object LibraryRating {
    const val MIN_VOTE_COUNT = 20

    fun displayRating(title: TitleEntity): Float? =
        displayRating(title.rating, title.voteCount, title.provider)

    fun displayRating(card: LibraryTitleCardRow): Float? =
        displayRating(card.rating, card.voteCount, card.provider)

    fun displayRating(rating: Float?, voteCount: Int?, provider: String? = null): Float? {
        val r = rating?.takeIf { it > 0f } ?: return null
        if (voteCount != null && voteCount < MIN_VOTE_COUNT) return null
        if (provider.equals(TmdbProvider.PROVIDER_TMDB, ignoreCase = true) && voteCount == null) return null
        return r
    }
}

/** Deduplication helpers guaranteeing unique LazyGrid/LazyRow keys. */
object LibraryGridDeduplicator {
    fun deduplicateTitles(rows: List<LibraryTitleCardRow>): List<LibraryTitleCardRow> =
        rows.distinctBy { it.titleKey }

    fun deduplicateOtherVideos(rows: List<LibraryFileEntity>): List<LibraryFileEntity> =
        rows.distinctBy { "${it.sourceId}\u0000${it.itemId}" }
}

/** Formatting helpers shared across LibraryScreen and LibraryDetailScreen. */
object LibraryFormatting {

    fun parseGenres(genresJson: String?): List<String> {
        if (genresJson.isNullOrBlank()) return emptyList()
        return runCatching {
            val arr = JSONArray(genresJson)
            buildList {
                for (i in 0 until arr.length()) {
                    val g = arr.optString(i).trim()
                    if (g.isNotEmpty()) add(g)
                }
            }
        }.getOrDefault(emptyList())
    }

    fun resolutionLabel(height: Int?): String? = when {
        height == null || height <= 0 -> null
        height >= 2000 -> "4K"
        height >= 1400 -> "1440p"
        height >= 1000 -> "1080p"
        height >= 700 -> "720p"
        height >= 450 -> "480p"
        else -> "${height}p"
    }

    fun fileSizeLabel(sizeBytes: Long): String? {
        if (sizeBytes <= 0L) return null
        val gb = sizeBytes / 1_000_000_000.0
        if (gb >= 1.0) {
            return String.format(Locale.ROOT, "%.1f GB", gb)
        }
        val mb = sizeBytes / 1_000_000.0
        if (mb >= 1.0) {
            return String.format(Locale.ROOT, "%.0f MB", mb)
        }
        val kb = sizeBytes / 1_000.0
        return String.format(Locale.ROOT, "%.0f KB", kb.coerceAtLeast(1.0))
    }

    fun formatTimestampHms(positionMs: Long): String {
        val totalSec = (positionMs / 1000L).coerceAtLeast(0L)
        val hours = totalSec / 3600L
        val mins = (totalSec % 3600L) / 60L
        val secs = totalSec % 60L
        return if (hours > 0L) {
            String.format(Locale.ROOT, "%d:%02d:%02d", hours, mins, secs)
        } else {
            String.format(Locale.ROOT, "%d:%02d", mins, secs)
        }
    }

    /** Formats a human-readable season range like `"第 1–3 季"` / `"第 1 季"`. */
    fun seasonRangeCompact(seasonNumbers: List<Int>): Pair<Int, Int>? {
        val regular = seasonNumbers.filter { it > 0 }.sorted()
        if (regular.isEmpty()) return null
        return regular.first() to regular.last()
    }
}

/**
 * Bounded live-refresh windowing & non-shuffling merge (`ux-spec.md` §3.11.4):
 * - Limits live scan refreshes to at most `HEAD_REFRESH_LIMIT + VISIBLE_WINDOW_SIZE` (<= 120) rows
 *   even when a 20,000-row library is scrolled deep into the grid.
 * - Updates existing keys IN PLACE (poster/metadata changes never move cards).
 * - Prepends newly discovered keys strictly at index 0 (never inserts mid-row or shuffles).
 */
data class LiveMergeResult<T>(
    val inPlaceUpdated: List<T>,
    val nonShiftingUpdated: List<T>,
    val withHeadPrepended: List<T>,
    val removedKeys: Set<String> = emptySet(),
    val newHeadItems: List<T> = emptyList(),
    val slotReplacements: Map<String, T> = emptyMap(),
    val hasStructuralChange: Boolean,
)

object LibraryGridWindowMerger {
    const val PAGE_SIZE = 120
    const val OTHER_PAGE_SIZE = 80
    const val HEAD_REFRESH_LIMIT = 60
    const val VISIBLE_WINDOW_SIZE = 60
    const val VISIBLE_BUFFER = 12
    const val LIVE_REFRESH_THROTTLE_MS = 1_000L
    const val RAY_LEAVE_COMMIT_DELAY_MS = 300L
    const val MAX_DUPLICATE_SKIP_PAGES = 5

    fun computeRefreshWindows(
        firstVisibleIndex: Int,
        loadedCount: Int,
        includeHead: Boolean,
    ): List<IntRange> {
        if (loadedCount <= 0) {
            return listOf(0 until HEAD_REFRESH_LIMIT)
        }
        val visStart = (firstVisibleIndex - VISIBLE_BUFFER).coerceAtLeast(0)
        val visEnd = visStart + VISIBLE_WINDOW_SIZE
        if (!includeHead || visStart < HEAD_REFRESH_LIMIT) {
            val start = if (includeHead) 0 else visStart
            val end = maxOf(if (includeHead) HEAD_REFRESH_LIMIT else 0, visEnd)
                .coerceAtMost(start + HEAD_REFRESH_LIMIT + VISIBLE_WINDOW_SIZE)
            return listOf(start until end)
        }
        return listOf(0 until HEAD_REFRESH_LIMIT, visStart until visEnd)
    }

    /**
     * Merges fresh bounded DB slices into [current] WITHOUT inferring deletions from slice margins:
     * - Deletions are ONLY accepted from [confirmedRemovedKeys] (confirmed absent by a batch DB
     *   existence query); any loaded key outside the fetched slices is retained by default.
     * - Confirmed-deleted keys that sit inside a fetched window with an unclaimed new key in the
     *   same window are paired as non-shifting 1-for-1 [slotReplacements] (e.g. `file:...` ->
     *   `tmdb:movie:N`), producing [nonShiftingUpdated] (zero index shift for visible cards).
     * - Remaining pure removals and new [headRows] (when [includeHead] is true) form
     *   [withHeadPrepended] for structural commits at the top of the grid.
     */
    fun <T> mergeLiveRefresh(
        current: List<T>,
        headRows: List<T>,
        visibleRows: List<T>,
        keyOf: (T) -> String,
        windowSlices: List<Pair<IntRange, List<T>>> = emptyList(),
        confirmedRemovedKeys: Set<String> = emptySet(),
        includeHead: Boolean = true,
    ): LiveMergeResult<T> {
        if (current.isEmpty()) {
            val initial = (headRows + visibleRows).distinctBy(keyOf)
            return LiveMergeResult(
                inPlaceUpdated = initial,
                nonShiftingUpdated = initial,
                withHeadPrepended = initial,
                newHeadItems = initial,
                hasStructuralChange = initial.isNotEmpty(),
            )
        }
        val updatesByKey = HashMap<String, T>(headRows.size + visibleRows.size)
        for (row in visibleRows) updatesByKey[keyOf(row)] = row
        for (row in headRows) updatesByKey[keyOf(row)] = row
        for ((_, slice) in windowSlices) {
            for (row in slice) updatesByKey.putIfAbsent(keyOf(row), row)
        }

        val existingKeys = HashSet<String>(current.size * 2)
        val inPlace = ArrayList<T>(current.size)
        for (item in current) {
            val k = keyOf(item)
            existingKeys.add(k)
            inPlace.add(updatesByKey[k] ?: item)
        }

        // Only keys explicitly confirmed absent by the DB (and not present in any fresh slice) are removed.
        val confirmedPresentRemoved = LinkedHashSet<String>()
        for (k in confirmedRemovedKeys) {
            if (k in existingKeys && k !in updatesByKey) {
                confirmedPresentRemoved.add(k)
            }
        }

        // Pair confirmed-deleted keys inside each queried window with unclaimed new keys in the SAME
        // slice as 1-for-1 in-place replacements (zero index shift, e.g. `file:...` -> `tmdb:movie:N`).
        val slotReplacements = LinkedHashMap<String, T>()
        val claimedReplacementKeys = HashSet<String>()
        for ((win, slice) in windowSlices) {
            val endIdx = minOf(win.last, current.lastIndex)
            if (win.first > endIdx) continue
            val removedInWin = ArrayList<Pair<Int, String>>()
            for (idx in win.first..endIdx) {
                val oldKey = keyOf(current[idx])
                if (oldKey in confirmedPresentRemoved && oldKey !in slotReplacements) {
                    removedInWin += idx to oldKey
                }
            }
            if (removedInWin.isEmpty()) continue

            // Pass 1: exact index match (`slice[idx - win.first]`)
            val unmatchedRemoved = ArrayList<Pair<Int, String>>()
            for ((idx, oldKey) in removedInWin) {
                val rel = idx - win.first
                val exactCandidate = if (rel in slice.indices) slice[rel] else null
                val exactKey = exactCandidate?.let(keyOf)
                if (exactCandidate != null && exactKey != null &&
                    exactKey !in existingKeys && claimedReplacementKeys.add(exactKey)
                ) {
                    slotReplacements[oldKey] = exactCandidate
                } else {
                    unmatchedRemoved += idx to oldKey
                }
            }

            // Pass 2: match remaining confirmed-deleted keys in this window against unclaimed new keys
            // inside the SAME slice (handles slight ±shift or re-sort within the window without pulling
            // in unrelated tail items because pairing is strictly bounded by `unmatchedRemoved.size`).
            if (unmatchedRemoved.isNotEmpty()) {
                val unclaimedInSlice = ArrayList<T>()
                for (row in slice) {
                    val rk = keyOf(row)
                    if (rk !in existingKeys && rk !in claimedReplacementKeys) {
                        unclaimedInSlice += row
                    }
                }
                val pairCount = minOf(unmatchedRemoved.size, unclaimedInSlice.size)
                for (p in 0 until pairCount) {
                    val (_, oldKey) = unmatchedRemoved[p]
                    val candidate = unclaimedInSlice[p]
                    if (claimedReplacementKeys.add(keyOf(candidate))) {
                        slotReplacements[oldKey] = candidate
                    }
                }
            }
        }

        // Pure removals = confirmed-deleted keys that were NOT replaced 1-for-1 in place.
        val pureRemovedKeys = LinkedHashSet<String>()
        for (k in confirmedPresentRemoved) {
            if (k !in slotReplacements) pureRemovedKeys.add(k)
        }

        // Non-shifting list: same length & indices as `current`, with both metadata updates AND
        // 1-for-1 key migrations applied in place.
        val nonShiftingPlaced = HashSet<String>(inPlace.size * 2)
        val nonShifting = ArrayList<T>(inPlace.size)
        for (item in inPlace) {
            val k = keyOf(item)
            val repl = slotReplacements[k]
            if (repl != null) {
                val rk = keyOf(repl)
                if (nonShiftingPlaced.add(rk)) nonShifting.add(repl)
            } else {
                if (nonShiftingPlaced.add(k)) nonShifting.add(item)
            }
        }

        // Full structural list: drops pure removals and prepends newly added head rows (for RECENT_ADDED).
        val placedKeys = HashSet<String>(nonShifting.size * 2)
        val body = ArrayList<T>(nonShifting.size)
        for (item in nonShifting) {
            val k = keyOf(item)
            if (k !in pureRemovedKeys && placedKeys.add(k)) {
                body.add(item)
            }
        }

        val prepended = ArrayList<T>()
        if (includeHead) {
            for (row in headRows) {
                val k = keyOf(row)
                if (k !in existingKeys && placedKeys.add(k)) {
                    prepended.add(row)
                }
            }
        }

        val combined = if (prepended.isEmpty()) body else prepended + body
        val hasStructuralChange = prepended.isNotEmpty() || pureRemovedKeys.isNotEmpty() || slotReplacements.isNotEmpty()
        return LiveMergeResult(
            inPlaceUpdated = inPlace,
            nonShiftingUpdated = nonShifting,
            withHeadPrepended = combined,
            removedKeys = pureRemovedKeys,
            newHeadItems = prepended,
            slotReplacements = slotReplacements,
            hasStructuralChange = hasStructuralChange,
        )
    }
}

/**
 * Ray-hover and scroll-position stability controller for merged library grids (`ux-spec.md` §3.11.4):
 * - While the controller ray hovers over the grid (`isHovered == true`), only same-key metadata/poster
 *   refreshes apply; key migrations (`slotReplacements`), removals, and head prepends are deferred.
 * - When NOT hovering but scrolled away from the top (`!isHovered && !isAtTop`), non-shifting 1-for-1
 *   key migrations (`file:...` -> `tmdb:movie:N`) apply IMMEDIATELY so cards never become dead links,
 *   while index-shifting pure removals and head prepends stay buffered until scrolled back to the top.
 * - When NOT hovering and at the top (`!isHovered && isAtTop`), all updates commit atomically.
 */
class RayBufferedGridController<T>(
    private val keyOf: (T) -> String,
) {
    var displayed: List<T> = emptyList()
        private set
    private var bufferedHeadItems: List<T> = emptyList()
    private val pendingRemovedKeys = LinkedHashSet<String>()
    private val pendingSlotReplacements = LinkedHashMap<String, T>()
    var isHovered: Boolean = false
        private set
    var isAtTop: Boolean = true
        private set

    val bufferedCount: Int
        get() = bufferedHeadItems.size

    private fun canCommitShiftingChanges(): Boolean = !isHovered && isAtTop

    fun reset(items: List<T>): List<T> {
        displayed = items.distinctBy(keyOf)
        bufferedHeadItems = emptyList()
        pendingRemovedKeys.clear()
        pendingSlotReplacements.clear()
        return displayed
    }

    fun appendPage(nextPage: List<T>): List<T> {
        val existing = displayed.mapTo(HashSet(displayed.size * 2), keyOf)
        val extra = nextPage.filter { existing.add(keyOf(it)) }
        if (extra.isNotEmpty()) {
            displayed = displayed + extra
        }
        return displayed
    }

    fun onHoverChanged(hovered: Boolean) {
        isHovered = hovered
    }

    fun onScrollTopChanged(atTop: Boolean) {
        isAtTop = atTop
    }

    fun applyLiveRefresh(
        headRows: List<T>,
        visibleRows: List<T>,
        windowSlices: List<Pair<IntRange, List<T>>> = emptyList(),
        confirmedRemovedKeys: Set<String> = emptySet(),
        includeHead: Boolean = true,
    ): List<T> {
        val merged = LibraryGridWindowMerger.mergeLiveRefresh(
            current = displayed,
            headRows = headRows,
            visibleRows = visibleRows,
            keyOf = keyOf,
            windowSlices = windowSlices,
            confirmedRemovedKeys = confirmedRemovedKeys,
            includeHead = includeHead,
        )
        val presentNow = HashSet<String>(headRows.size + visibleRows.size)
        for (r in headRows) presentNow.add(keyOf(r))
        for (r in visibleRows) presentNow.add(keyOf(r))

        if (displayed.isEmpty() || canCommitShiftingChanges()) {
            // Apply everything (in-place updates, slot replacements, pure removals, head prepends)
            val existingKeys = merged.withHeadPrepended.mapTo(HashSet(merged.withHeadPrepended.size * 2), keyOf)
            val carryBuffered = bufferedHeadItems.filter {
                val k = keyOf(it)
                k !in existingKeys && k !in confirmedRemovedKeys
            }
            displayed = if (carryBuffered.isEmpty()) {
                merged.withHeadPrepended
            } else {
                val bodyKeys = merged.nonShiftingUpdated.mapTo(HashSet(merged.nonShiftingUpdated.size * 2), keyOf)
                val freshHead = merged.withHeadPrepended.filter { keyOf(it) !in bodyKeys }
                val body = merged.withHeadPrepended.filter { keyOf(it) in bodyKeys }
                freshHead + carryBuffered + body
            }
            bufferedHeadItems = emptyList()
            pendingRemovedKeys.clear()
            pendingSlotReplacements.clear()
            return displayed
        }

        if (isHovered) {
            // Hovering (§3.11.4): freeze ALL key changes, removals, and head prepends; same-key art updates only
            displayed = merged.inPlaceUpdated
            if (merged.hasStructuralChange || confirmedRemovedKeys.isNotEmpty()) {
                pendingRemovedKeys.removeAll(presentNow)
                pendingRemovedKeys.addAll(merged.removedKeys)
                for ((oldKey, repl) in merged.slotReplacements) {
                    pendingRemovedKeys.remove(oldKey)
                    pendingSlotReplacements[oldKey] = repl
                }
                val existingKeys = displayed.mapTo(HashSet(displayed.size * 2), keyOf)
                val replacementKeys = pendingSlotReplacements.values.mapTo(HashSet(), keyOf)
                val nextBuffered = ArrayList<T>()
                val seen = HashSet<String>()
                for (r in merged.newHeadItems) {
                    val k = keyOf(r)
                    if (k !in existingKeys && k !in replacementKeys && seen.add(k)) nextBuffered.add(r)
                }
                for (r in bufferedHeadItems) {
                    val k = keyOf(r)
                    if (k !in existingKeys && k !in replacementKeys && k !in confirmedRemovedKeys && seen.add(k)) {
                        nextBuffered.add(r)
                    }
                }
                bufferedHeadItems = nextBuffered
            }
            return displayed
        }

        // Not hovering, scrolled away from top (!isHovered && !isAtTop):
        // Apply non-shifting in-place key migrations immediately (zero card jump, no dead links),
        // while buffering index-shifting pure removals and head prepends until scrolled back to top.
        displayed = merged.nonShiftingUpdated
        pendingSlotReplacements.clear()
        pendingRemovedKeys.removeAll(presentNow)
        pendingRemovedKeys.removeAll(merged.slotReplacements.keys)
        pendingRemovedKeys.addAll(merged.removedKeys)

        val existingKeys = displayed.mapTo(HashSet(displayed.size * 2), keyOf)
        val nextBuffered = ArrayList<T>()
        val seen = HashSet<String>()
        for (r in merged.newHeadItems) {
            val k = keyOf(r)
            if (k !in existingKeys && seen.add(k)) nextBuffered.add(r)
        }
        for (r in bufferedHeadItems) {
            val k = keyOf(r)
            if (k !in existingKeys && k !in confirmedRemovedKeys && seen.add(k)) nextBuffered.add(r)
        }
        bufferedHeadItems = nextBuffered
        return displayed
    }

    fun hasPendingBuffer(): Boolean =
        bufferedHeadItems.isNotEmpty() || pendingRemovedKeys.isNotEmpty() || pendingSlotReplacements.isNotEmpty()

    /** True when the current hover/scroll state allows flushing at least part of the pending buffer. */
    fun hasFlushablePending(): Boolean = when {
        isHovered -> false
        isAtTop -> hasPendingBuffer()
        else -> pendingSlotReplacements.isNotEmpty()
    }

    fun flushPending(): List<T> {
        if (isHovered || !hasPendingBuffer()) return displayed
        if (!isAtTop) {
            // Only flush non-shifting 1-for-1 key replacements while still scrolled mid-page
            if (pendingSlotReplacements.isEmpty()) return displayed
            val placedKeys = HashSet<String>(displayed.size * 2)
            val updated = ArrayList<T>(displayed.size)
            for (item in displayed) {
                val k = keyOf(item)
                val repl = pendingSlotReplacements[k]
                if (repl != null) {
                    val rk = keyOf(repl)
                    if (placedKeys.add(rk)) updated.add(repl)
                } else if (placedKeys.add(k)) {
                    updated.add(item)
                }
            }
            pendingSlotReplacements.clear()
            displayed = updated
            return displayed
        }

        // At top and not hovering: commit slot replacements, pure removals, and buffered head prepends
        val placedKeys = HashSet<String>(displayed.size * 2)
        val body = ArrayList<T>(displayed.size)
        for (item in displayed) {
            val k = keyOf(item)
            val repl = pendingSlotReplacements[k]
            if (repl != null) {
                val rk = keyOf(repl)
                if (placedKeys.add(rk)) body.add(repl)
            } else if (k !in pendingRemovedKeys) {
                if (placedKeys.add(k)) body.add(item)
            }
        }
        val toPrepend = ArrayList<T>()
        for (r in bufferedHeadItems) {
            if (placedKeys.add(keyOf(r))) toPrepend.add(r)
        }
        bufferedHeadItems = emptyList()
        pendingRemovedKeys.clear()
        pendingSlotReplacements.clear()
        displayed = if (toPrepend.isEmpty()) body else toPrepend + body
        return displayed
    }
}

/** Immutable UI snapshot produced by [LibraryPaginatedFeed]. */
data class PaginatedFeedSnapshot<T>(
    val items: List<T> = emptyList(),
    val loadedOnce: Boolean = false,
    val loadError: Throwable? = null,
    val loadMoreError: Throwable? = null,
    val loadingMore: Boolean = false,
    val hasMore: Boolean = true,
    val latestTotalCount: Int? = null,
)

/**
 * State machine backing `PaginatedTitlesTab` and `PaginatedOtherVideosTab`:
 * - Initial page load runs to completion and is NEVER cancelled by incoming Room count emissions
 *   (preventing stuck skeletons); failures transition `loadedOnce = true` with retryable `loadError`.
 * - Marks a throttled refresh dirty on EVERY Room invalidation (including same-count key migrations
 *   like `file:...` -> `tmdb:movie:N` and poster/title updates), while deduplicating count changes
 *   strictly for `hasMore` recalculation.
 * - Confirms deletions strictly via [findExistingKeys] (`WHERE key IN (...)`) instead of guessing
 *   from window slice offsets, eliminating false removals when rows above the viewport merge/delete.
 * - Applies non-shifting in-place key migrations immediately when not hovered (even while scrolled),
 *   buffers index-shifting removals/prepends until back at top, and caps duplicate-page skips.
 */
class LibraryPaginatedFeed<T>(
    private val pageSize: Int,
    private val includeHeadOnRefresh: Boolean,
    private val keyOf: (T) -> String,
    private val loadPage: suspend (limit: Int, offset: Int) -> List<T>,
    private val findExistingKeys: (suspend (Collection<String>) -> Set<String>)? = null,
    private val firstVisibleIndexProvider: () -> Int = { 0 },
    private val throttleMs: Long = LibraryGridWindowMerger.LIVE_REFRESH_THROTTLE_MS,
    private val clockMs: () -> Long = { System.nanoTime() / 1_000_000L },
    private val maxDuplicateSkipPages: Int = LibraryGridWindowMerger.MAX_DUPLICATE_SKIP_PAGES,
) {
    private val controller = RayBufferedGridController(keyOf)
    private val loadMutex = Mutex()
    private val _state = MutableStateFlow(PaginatedFeedSnapshot<T>())
    val state: StateFlow<PaginatedFeedSnapshot<T>> = _state.asStateFlow()

    private var lastRefreshAtMs: Long = Long.MIN_VALUE / 4
    private var nextQueryOffset: Int = 0

    /**
     * Runs the initial page load and the throttled live-refresh loop for the lifetime of the
     * caller's coroutine scope (e.g., `LaunchedEffect(kind, sourceFilterId, sortOrder, retryToken)`).
     */
    suspend fun run(countFlow: Flow<Int>) = coroutineScope {
        val dirtyChannel = Channel<Unit>(Channel.CONFLATED)

        val countObserver = launch {
            var seenFirst = false
            countFlow.collect { newCount ->
                val prevCount = _state.value.latestTotalCount
                if (prevCount != newCount) {
                    _state.update { s ->
                        val more = if (!s.loadedOnce) {
                            s.hasMore
                        } else {
                            (s.items.size + controller.bufferedCount) < newCount
                        }
                        s.copy(latestTotalCount = newCount, hasMore = more)
                    }
                }
                if (!seenFirst) {
                    seenFirst = true
                    val snap = _state.value
                    if (snap.loadedOnce && snap.loadError == null &&
                        (snap.items.size + controller.bufferedCount) < minOf(pageSize, newCount)
                    ) {
                        dirtyChannel.trySend(Unit)
                    }
                } else {
                    // Every subsequent Room invalidation triggers a throttled refresh, even when totalCount
                    // is unchanged (e.g. TMDB backfill migrated `file:...` -> `tmdb:movie:N` or updated art).
                    dirtyChannel.trySend(Unit)
                }
            }
        }

        try {
            performInitialLoad()
            val afterInit = _state.value
            val latestCount = afterInit.latestTotalCount
            if (afterInit.loadError == null && latestCount != null &&
                (afterInit.items.size + controller.bufferedCount) < minOf(pageSize, latestCount)
            ) {
                dirtyChannel.trySend(Unit)
            }

            for (ignored in dirtyChannel) {
                val elapsed = clockMs() - lastRefreshAtMs
                if (elapsed < throttleMs) {
                    delay(throttleMs - elapsed)
                }
                // Coalesce any invalidations that arrived during the throttle sleep into this refresh
                dirtyChannel.tryReceive()
                performBoundedLiveRefresh()
            }
        } finally {
            countObserver.cancel()
            dirtyChannel.close()
        }
    }

    private suspend fun performInitialLoad() {
        loadMutex.withLock {
            _state.update { it.copy(loadError = null, loadMoreError = null) }
            try {
                val page = loadPage(pageSize, 0)
                val displayed = controller.reset(page)
                nextQueryOffset = page.size
                lastRefreshAtMs = clockMs()
                _state.update { s ->
                    val total = s.latestTotalCount
                    val more = if (total != null) {
                        displayed.size < total
                    } else {
                        page.size >= pageSize
                    }
                    s.copy(
                        items = displayed,
                        loadedOnce = true,
                        loadError = null,
                        loadMoreError = null,
                        hasMore = more,
                    )
                }
            } catch (ce: CancellationException) {
                throw ce
            } catch (e: Exception) {
                _state.update { it.copy(loadError = e, loadedOnce = true) }
            }
        }
    }

    private suspend fun performBoundedLiveRefresh() {
        loadMutex.withLock {
            val windows = LibraryGridWindowMerger.computeRefreshWindows(
                firstVisibleIndex = firstVisibleIndexProvider(),
                loadedCount = controller.displayed.size,
                includeHead = includeHeadOnRefresh,
            )
            try {
                var headRows: List<T> = emptyList()
                val visibleRows = ArrayList<T>()
                val windowSlices = ArrayList<Pair<IntRange, List<T>>>(windows.size)
                val presentInSlices = HashSet<String>(LibraryGridWindowMerger.HEAD_REFRESH_LIMIT * 2)
                for (win in windows) {
                    val slice = loadPage(win.last - win.first + 1, win.first)
                    windowSlices += win to slice
                    for (r in slice) presentInSlices.add(keyOf(r))
                    if (win.first == 0 && includeHeadOnRefresh) {
                        headRows = slice
                    } else {
                        visibleRows += slice
                    }
                }
                // Authoritative DB existence check for loaded keys not seen in the fetched slices.
                // Never guess deletions from slice offset margins.
                val confirmedRemovedKeys = if (findExistingKeys != null && controller.displayed.isNotEmpty()) {
                    val candidates = ArrayList<String>()
                    for (item in controller.displayed) {
                        val k = keyOf(item)
                        if (k !in presentInSlices) candidates += k
                    }
                    if (candidates.isEmpty()) {
                        emptySet()
                    } else {
                        val existingInDb = findExistingKeys.invoke(candidates)
                        candidates.filterTo(LinkedHashSet()) { it !in existingInDb }
                    }
                } else {
                    emptySet()
                }
                val displayed = controller.applyLiveRefresh(
                    headRows = headRows,
                    visibleRows = visibleRows,
                    windowSlices = windowSlices,
                    confirmedRemovedKeys = confirmedRemovedKeys,
                    includeHead = includeHeadOnRefresh,
                )
                nextQueryOffset = maxOf(nextQueryOffset, displayed.size + controller.bufferedCount)
                lastRefreshAtMs = clockMs()
                _state.update { s ->
                    val total = s.latestTotalCount
                    val effectiveLoaded = displayed.size + controller.bufferedCount
                    val more = if (total != null) {
                        effectiveLoaded < total
                    } else {
                        s.hasMore
                    }
                    s.copy(
                        items = displayed,
                        loadedOnce = true,
                        loadError = if (displayed.isNotEmpty()) null else s.loadError,
                        hasMore = more,
                    )
                }
            } catch (ce: CancellationException) {
                throw ce
            } catch (e: Exception) {
                lastRefreshAtMs = clockMs()
                _state.update { s ->
                    if (s.items.isEmpty()) s.copy(loadError = e, loadedOnce = true) else s
                }
            }
        }
    }

    suspend fun loadMore() {
        loadMutex.withLock {
            val s = _state.value
            if (!s.hasMore || s.loadingMore || s.loadMoreError != null || s.items.isEmpty()) return
            val effectiveLoaded = s.items.size + controller.bufferedCount
            val total = s.latestTotalCount
            if (total != null && effectiveLoaded >= total && nextQueryOffset >= total) {
                _state.update { it.copy(hasMore = false) }
                return
            }
            _state.update { it.copy(loadingMore = true) }
            try {
                var offset = maxOf(nextQueryOffset, effectiveLoaded)
                var attempts = 0
                var addedNew = false
                var reachedEnd = false
                var updated = controller.displayed
                val maxAttempts = maxDuplicateSkipPages.coerceAtLeast(1)
                while (attempts < maxAttempts) {
                    attempts++
                    val next = loadPage(pageSize, offset)
                    offset += next.size
                    if (next.isEmpty()) {
                        reachedEnd = true
                        break
                    }
                    val beforeSize = controller.displayed.size
                    updated = controller.appendPage(next)
                    if (updated.size > beforeSize) {
                        addedNew = true
                        if (next.size < pageSize) reachedEnd = true
                        break
                    }
                    if (next.size < pageSize) {
                        reachedEnd = true
                        break
                    }
                }
                nextQueryOffset = offset
                _state.update { cur ->
                    val latestTotal = cur.latestTotalCount
                    val loadedNow = updated.size + controller.bufferedCount
                    val more = when {
                        reachedEnd -> false
                        !addedNew -> false // Hit maxDuplicateSkipPages without finding unseen rows: stop spinning
                        latestTotal != null -> loadedNow < latestTotal && nextQueryOffset < latestTotal
                        else -> true
                    }
                    cur.copy(
                        items = updated,
                        loadingMore = false,
                        loadMoreError = null,
                        hasMore = more,
                    )
                }
            } catch (ce: CancellationException) {
                _state.update { it.copy(loadingMore = false) }
                throw ce
            } catch (e: Exception) {
                _state.update { it.copy(loadingMore = false, loadMoreError = e) }
            }
        }
    }

    fun clearLoadMoreError() {
        _state.update { it.copy(loadMoreError = null) }
    }

    suspend fun updateHoverAndScroll(hovered: Boolean, atTop: Boolean) {
        loadMutex.withLock {
            controller.onHoverChanged(hovered)
            controller.onScrollTopChanged(atTop)
        }
    }

    suspend fun hasPendingBuffer(): Boolean = loadMutex.withLock { controller.hasPendingBuffer() }

    suspend fun hasFlushablePending(): Boolean = loadMutex.withLock { controller.hasFlushablePending() }

    suspend fun flushPendingIfEligible() {
        loadMutex.withLock {
            if (!controller.hasFlushablePending()) return
            val flushed = controller.flushPending()
            nextQueryOffset = maxOf(nextQueryOffset, flushed.size + controller.bufferedCount)
            _state.update { s ->
                val total = s.latestTotalCount
                val more = if (total != null) {
                    (flushed.size + controller.bufferedCount) < total
                } else {
                    s.hasMore
                }
                s.copy(items = flushed, hasMore = more)
            }
        }
    }
}
